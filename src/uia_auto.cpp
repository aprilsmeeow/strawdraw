#include "uia_auto.h"

#include <windows.h>
#include <uiautomation.h>
#include <algorithm>
#include <chrono>
#include <utility>
#include <thread>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace cda {
namespace {

template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { if (p) p->Release(); }
    T** out() { if (p) { p->Release(); p = nullptr; } return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    T* detach() { T* t = p; p = nullptr; return t; }
};

struct ComInit {
    bool uninit = false;
    ComInit() { uninit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE)); }
    ~ComInit() { if (uninit) CoUninitialize(); }
};

std::string utf8(BSTR b) {
    if (!b) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, b, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, b, -1, s.data(), n, nullptr, nullptr);
    return s;
}

Kind kindOf(CONTROLTYPEID t) {
    switch (t) {
        case UIA_SliderControlTypeId: return Kind::Slider;
        case UIA_ButtonControlTypeId: return Kind::Button;
        case UIA_ImageControlTypeId: return Kind::Image;
        case UIA_CustomControlTypeId: return Kind::Custom;
        case UIA_GroupControlTypeId: return Kind::Group;
        case UIA_EditControlTypeId: return Kind::Edit;
        case UIA_SpinnerControlTypeId: return Kind::Spinner;
        case UIA_TextControlTypeId: return Kind::Text;
        case UIA_DocumentControlTypeId: return Kind::Document;
        case UIA_PaneControlTypeId: return Kind::Pane;
        default: return Kind::Other;
    }
}

Box toBox(const RECT& r) { return {int(r.left), int(r.top), int(r.right), int(r.bottom)}; }

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// A snapshot of the UIA subtree. live[i] is the element for elems[i].
struct Snapshot {
    std::vector<Elem> elems;
    std::vector<IUIAutomationElement*> live;
    Box client;
    bool raw = false;
    bool depthLimited = false;
    bool sizeLimited = false;
    void clear() {
        for (auto* e : live) if (e) e->Release();
        live.clear();
        elems.clear();
        depthLimited = false;
        sizeLimited = false;
    }
    void swap(Snapshot& o) {
        elems.swap(o.elems);
        live.swap(o.live);
        std::swap(client, o.client);
        std::swap(raw, o.raw);
        std::swap(depthLimited, o.depthLimited);
        std::swap(sizeLimited, o.sizeLimited);
    }
    ~Snapshot() { for (auto* e : live) if (e) e->Release(); }
    Snapshot() = default;
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
};

void addCacheProps(IUIAutomationCacheRequest* c) {
    c->put_TreeScope(TreeScope_Element);
    for (PROPERTYID id : {UIA_ControlTypePropertyId, UIA_NamePropertyId, UIA_AutomationIdPropertyId, UIA_ClassNamePropertyId,
                          UIA_BoundingRectanglePropertyId, UIA_IsEnabledPropertyId, UIA_IsOffscreenPropertyId,
                          UIA_AriaRolePropertyId})
        c->AddProperty(id);
    c->AddPattern(UIA_RangeValuePatternId);
}

void readElem(IUIAutomationElement* e, Elem& out) {
    CONTROLTYPEID ct = 0;
    e->get_CachedControlType(&ct);
    out.kind = kindOf(ct);
    out.controlType = int(ct);
    BSTR s = nullptr;
    if (SUCCEEDED(e->get_CachedName(&s)) && s) { out.name = utf8(s); SysFreeString(s); s = nullptr; }
    if (SUCCEEDED(e->get_CachedAutomationId(&s)) && s) { out.automationId = utf8(s); SysFreeString(s); s = nullptr; }
    if (SUCCEEDED(e->get_CachedClassName(&s)) && s) { out.className = utf8(s); SysFreeString(s); s = nullptr; }
    if (SUCCEEDED(e->get_CachedAriaRole(&s)) && s) { out.tag = utf8(s); SysFreeString(s); s = nullptr; }
    if (out.kind != Kind::Slider && lower(out.tag) == "slider") out.kind = Kind::Slider;
    RECT r{};
    if (SUCCEEDED(e->get_CachedBoundingRectangle(&r))) out.box = toBox(r);
    BOOL b = FALSE;
    if (SUCCEEDED(e->get_CachedIsEnabled(&b))) out.enabled = b;
    b = FALSE;
    if (SUCCEEDED(e->get_CachedIsOffscreen(&b))) out.offscreen = b;
}

// Walks the accessibility tree from root, recording parents. Depth/size limited.
void walk(IUIAutomationTreeWalker* w, IUIAutomationCacheRequest* cache, IUIAutomationElement* node, int parent,
          int depth, Snapshot& snap) {
    if (int(snap.elems.size()) >= kMaxWalkElements) { snap.sizeLimited = true; return; }
    Com<IUIAutomationElement> child;
    if (FAILED(w->GetFirstChildElementBuildCache(node, cache, child.out())) || !child) return;
    if (depth >= kMaxWalkDepth) { snap.depthLimited = true; return; }
    while (child) {
        if (int(snap.elems.size()) >= kMaxWalkElements) { snap.sizeLimited = true; return; }
        Elem e;
        e.index = int(snap.elems.size());
        e.parent = parent;
        e.depth = depth + 1;
        readElem(child.p, e);
        child->AddRef();
        snap.live.push_back(child.p);
        snap.elems.push_back(e);
        walk(w, cache, child.p, e.index, depth + 1, snap);
        if (int(snap.elems.size()) >= kMaxWalkElements) { snap.sizeLimited = true; return; }
        Com<IUIAutomationElement> next;
        if (FAILED(w->GetNextSiblingElementBuildCache(child.p, cache, next.out()))) break;
        if (child.p) child.p->Release();
        child.p = next.detach();
    }
}

bool snapshotWindow(IUIAutomation* uia, HWND hwnd, Snapshot& snap, bool raw = false) {
    snap.raw = raw;
    RECT cr{};
    POINT origin{0, 0};
    if (GetClientRect(hwnd, &cr) && ClientToScreen(hwnd, &origin))
        snap.client = {int(origin.x), int(origin.y), int(origin.x + cr.right - cr.left), int(origin.y + cr.bottom - cr.top)};
    Com<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(hwnd, root.out())) || !root) return false;
    Com<IUIAutomationCacheRequest> cache;
    if (FAILED(uia->CreateCacheRequest(cache.out())) || !cache) return false;
    addCacheProps(cache.p);
    Com<IUIAutomationTreeWalker> walker;
    HRESULT hr = raw ? uia->get_RawViewWalker(walker.out()) : uia->get_ControlViewWalker(walker.out());
    if (FAILED(hr) || !walker) return false;
    // Include the root itself.
    Com<IUIAutomationElement> cachedRoot;
    if (SUCCEEDED(root->BuildUpdatedCache(cache.p, cachedRoot.out())) && cachedRoot) {
        Elem e;
        e.index = 0;
        readElem(cachedRoot.p, e);
        cachedRoot->AddRef();
        snap.live.push_back(cachedRoot.p);
        snap.elems.push_back(e);
    }
    walk(walker.p, cache.p, root.p, snap.elems.empty() ? -1 : 0, 0, snap);
    return true;
}

// Score how specifically a snapshot identifies the Strawpage controls.
int specificScore(const Snapshot& s) {
    int score = 0;
    int sl = chooseSlider(s.elems, s.client);
    if (sl >= 0) {
        int pri = sliderPriority(s.elems, sl);
        if (s.elems[sl].kind == Kind::Slider) score += pri == 2 ? 100 : pri == 1 ? 70 : 10;
        else score += 60;
    }
    WheelChoice w = chooseWheel(s.elems, sl, s.client);
    if (w.index >= 0) {
        const Elem& e = s.elems[w.index];
        if (has(e.className, "canvcol")) score += 40;
        else if (has(e.automationId, "colpick")) score += 30;
        else score += w.confident ? 5 : 2;
    }
    int canvas = chooseCanvas(s.elems, sl, {}).index;
    if (canvas >= 0 && classToken(s.elems[canvas].className, "picasso")) score += 15;
    return score;
}

// Chrome may omit generic divs and spans from the control view. Check the raw view
// when the control view does not expose the specific Strawpage controls.
void improveWithRawView(IUIAutomation* uia, HWND hwnd, Snapshot& snap, bool sliderOnly = false) {
    int before = specificScore(snap);
    if (sliderOnly) {
        int sl = chooseSlider(snap.elems, snap.client);
        if (sl >= 0 && snap.elems[sl].kind == Kind::Slider && sliderPriority(snap.elems, sl) == 2) return;
    } else if (before >= 140) {
        return;
    }
    Snapshot raw;
    if (!snapshotWindow(uia, hwnd, raw, true)) return;
    int after = specificScore(raw);
    if (sliderOnly) {
        int a = chooseSlider(snap.elems, snap.client);
        int b = chooseSlider(raw.elems, raw.client);
        auto quality = [](const Snapshot& s, int i) {
            if (i < 0) return 0;
            const Elem& e = s.elems[i];
            return (e.kind == Kind::Slider ? 10 : 0) + sliderPriority(s.elems, i);
        };
        if (quality(raw, b) > quality(snap, a)) snap.swap(raw);
    } else if (after > before) {
        snap.swap(raw);
    }
}

// Prefer the document subtree when looking for page controls: returns index of the largest document, or -1.
int findDocument(const Snapshot& s) {
    int best = -1;
    long long bestArea = 0;
    for (const Elem& e : s.elems) {
        if (e.kind != Kind::Document || e.offscreen) continue;
        long long a = (long long)e.box.w() * e.box.h();
        if (a > bestArea) { bestArea = a; best = e.index; }
    }
    return best;
}

bool inDocument(const Snapshot& s, int doc, int idx) {
    if (doc < 0) return true;
    return idx == doc || isAncestor(s.elems, doc, idx);
}

std::wstring exeName(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = MAX_PATH * 2;
    std::wstring path;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) path = buf;
    CloseHandle(h);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    for (auto& c : name) c = towlower(c);
    return name;
}

void clickScreen(int x, int y) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in[3]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dx = ((x - vx) * 65536 + 32768) / std::max(1, vw);
    in[0].mi.dy = ((y - vy) * 65536 + 32768) / std::max(1, vh);
    in[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[2].type = INPUT_MOUSE;
    in[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(3, in, sizeof(INPUT));
}

void pressEscape() {
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_ESCAPE;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

// closeMethod: 0 click wheel, 1 Esc, 2 click point (falls back to Esc here).
void closePickerUi(const Box& wheel, int closeMethod, int delayMs) {
    if (closeMethod == 0) clickScreen(wheel.cx(), wheel.cy());
    else pressEscape();
    sleepMs(delayMs);
}

bool currentNumber(IUIAutomationElement* e, PROPERTYID id, double& out) {
    VARIANT v;
    VariantInit(&v);
    bool ok = false;
    if (SUCCEEDED(e->GetCurrentPropertyValue(id, &v))) {
        if (v.vt == VT_R8) { out = v.dblVal; ok = true; }
        else if (v.vt == VT_R4) { out = v.fltVal; ok = true; }
        else if (v.vt == VT_I4) { out = v.lVal; ok = true; }
    }
    VariantClear(&v);
    return ok && std::isfinite(out);
}

std::string currentString(IUIAutomationElement* e, PROPERTYID id) {
    VARIANT v;
    VariantInit(&v);
    std::string out;
    if (SUCCEEDED(e->GetCurrentPropertyValue(id, &v)) && v.vt == VT_BSTR && v.bstrVal) out = utf8(v.bstrVal);
    VariantClear(&v);
    return out;
}

bool parseNumber(std::string text, double& out) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r' || text.back() == '\n')) text.pop_back();
    size_t i = 0;
    while (i < text.size() && text[i] == ' ') ++i;
    if (i == text.size()) return false;
    const char* start = text.c_str() + i;
    char* end = nullptr;
    double v = std::strtod(start, &end);
    if (end == start || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parseRangeText(std::string text, Detection& d) {
    text = lower(text);
    for (char& c : text) if (c == ',' || c == ' ') c = ';';
    double mn = std::nan(""), mx = std::nan(""), step = std::nan(""), value = std::nan("");
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find(';', pos);
        if (end == std::string::npos) end = text.size();
        std::string part = text.substr(pos, end - pos);
        size_t eq = part.find('=');
        if (eq == std::string::npos) eq = part.find(':');
        if (eq != std::string::npos) {
            std::string k = part.substr(0, eq), val = part.substr(eq + 1);
            if (!val.empty() && (val[0] == '"' || val[0] == '\'')) val.erase(0, 1);
            if (!val.empty() && (val.back() == '"' || val.back() == '\'')) val.pop_back();
            double n;
            if (parseNumber(val, n)) {
                if (k == "min" || k == "valuemin" || k == "aria-valuemin") mn = n;
                else if (k == "max" || k == "valuemax" || k == "aria-valuemax") mx = n;
                else if (k == "step" || k == "valuestep" || k == "smallchange") step = n;
                else if (k == "value" || k == "valuenow") value = n;
            }
        }
        pos = end + 1;
    }
    if (std::isfinite(value)) d.rangeValue = value;
    if (!validSliderRange(mn, mx, step)) return false;
    d.rangeMin = mn; d.rangeMax = mx; d.rangeStep = step;
    return true;
}

// Read-only access to the slider range.
bool getRange(IUIAutomationElement* e, Detection& d) {
    auto accept = [&](double mn, double mx, double step, double value) {
        if (std::isfinite(value)) d.rangeValue = value;
        if (!validSliderRange(mn, mx, step)) return false;
        d.rangeMin = mn; d.rangeMax = mx; d.rangeStep = step;
        return true;
    };
    double mn, mx, step, value;
    Com<IUIAutomationRangeValuePattern> rv;
    if (SUCCEEDED(e->GetCachedPatternAs(UIA_RangeValuePatternId, IID_PPV_ARGS(rv.out()))) && rv) {
        mn = mx = step = value = 0;
        rv->get_CachedMinimum(&mn);
        rv->get_CachedMaximum(&mx);
        rv->get_CachedSmallChange(&step);
        rv->get_CachedValue(&value);
        if (accept(mn, mx, step, value)) return true;
        mn = mx = step = value = 0;
        rv->get_CurrentMinimum(&mn);
        rv->get_CurrentMaximum(&mx);
        rv->get_CurrentSmallChange(&step);
        rv->get_CurrentValue(&value);
        if (accept(mn, mx, step, value)) return true;
    }

    // Chromium's raw view may not provide the cached pattern or usable cached values.
    Com<IUIAutomationRangeValuePattern> current;
    if (SUCCEEDED(e->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_PPV_ARGS(current.out()))) && current) {
        mn = mx = step = value = 0;
        current->get_CurrentMinimum(&mn);
        current->get_CurrentMaximum(&mx);
        current->get_CurrentSmallChange(&step);
        current->get_CurrentValue(&value);
        if (accept(mn, mx, step, value)) return true;
    }

    mn = mx = step = 0;
    value = d.rangeValue;
    currentNumber(e, UIA_RangeValueMinimumPropertyId, mn);
    currentNumber(e, UIA_RangeValueMaximumPropertyId, mx);
    currentNumber(e, UIA_RangeValueSmallChangePropertyId, step);
    currentNumber(e, UIA_RangeValueValuePropertyId, value);
    if (accept(mn, mx, step, value)) return true;

    std::string text;
    Com<IUIAutomationValuePattern> vp;
    if (SUCCEEDED(e->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(vp.out()))) && vp) {
        BSTR b = nullptr;
        if (SUCCEEDED(vp->get_CurrentValue(&b)) && b) { text = utf8(b); SysFreeString(b); }
    }
    if (text.empty()) text = currentString(e, UIA_ValueValuePropertyId);
    if (!text.empty()) {
        if (parseRangeText(text, d)) return true;
        double n;
        if (parseNumber(text, n)) d.rangeValue = n;  // a plain value does not describe the range
    }
    std::string aria = currentString(e, UIA_AriaPropertiesPropertyId);
    if (!aria.empty() && parseRangeText(aria, d)) return true;
    return false;
}

bool valueSettable(IUIAutomationElement* e) {
    Com<IUIAutomationValuePattern> vp;
    if (FAILED(e->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(vp.out()))) || !vp) return false;
    BOOL ro = TRUE;
    vp->get_CurrentIsReadOnly(&ro);
    return !ro;
}

std::wstring describe(const Elem& e) {
    std::wstring s;
    auto add = [&](const std::string& u) {
        if (u.empty()) return;
        int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), int(u.size()), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, u.data(), int(u.size()), w.data(), n);
        if (!s.empty()) s += L" ";
        s += w;
    };
    add(e.name);
    if (s.empty()) add(e.className);
    if (s.size() > 30) s.resize(30);
    return s;
}

struct WindowSearch {
    DWORD pid = 0;
    bool visibleOnly = true;
    std::vector<HWND> windows;
};

BOOL CALLBACK collectBrowserWindows(HWND h, LPARAM lp) {
    auto* data = reinterpret_cast<WindowSearch*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == data->pid && (!data->visibleOnly || IsWindowVisible(h))) data->windows.push_back(h);
    return TRUE;
}

std::vector<HWND> browserWindows(HWND browser) {
    WindowSearch data;
    GetWindowThreadProcessId(browser, &data.pid);
    if (data.pid) EnumWindows(collectBrowserWindows, reinterpret_cast<LPARAM>(&data));
    return data.windows;
}

bool containsWindow(const std::vector<HWND>& list, HWND h) {
    return std::find(list.begin(), list.end(), h) != list.end();
}

std::string windowTextUtf8(HWND h, bool cls) {
    wchar_t b[256]{};
    if (cls) GetClassNameW(h, b, 255);
    else GetWindowTextW(h, b, 255);
    int n = WideCharToMultiByte(CP_UTF8, 0, b, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, b, -1, out.data(), n, nullptr, nullptr);
    return diagClean(out);
}

struct PopupWindow {
    HWND hwnd = nullptr;
    Box box;
    bool fresh = false;
    double distance = 0;
};

// Chromium's <input type=color> opens a separate top-level popup of the browser process.
std::vector<PopupWindow> pickerPopups(HWND browser, const Box& wheel, const std::vector<HWND>& before) {
    std::vector<PopupWindow> out;
    for (HWND h : browserWindows(browser)) {
        if (h == browser || IsIconic(h)) continue;
        RECT r{};
        if (!GetWindowRect(h, &r)) continue;
        Box b = toBox(r);
        if (b.empty()) continue;
        bool fresh = !containsWindow(before, h);
        double dist = boxGap(b, wheel);
        std::string cls = windowTextUtf8(h, true);
        bool chromium = cls.rfind("Chrome_WidgetWin_", 0) == 0;
        // Another existing browser window may also be near the wheel; prefer new windows
        // and small pre-existing popups.
        if (!fresh) {
            if (dist > 400) continue;
            if (b.w() > 1000 && b.h() > 700) continue;
        }
        double rank = dist + (fresh ? 0 : 10000) + (chromium ? 0 : 1000);
        out.push_back({h, b, fresh, rank});
    }
    std::stable_sort(out.begin(), out.end(), [](const PopupWindow& a, const PopupWindow& b) { return a.distance < b.distance; });
    return out;
}

struct PickerSearch {
    int toggleX = 0, toggleY = 0;
    bool toggle = false;
    bool popup = false;
    std::vector<HWND> freshPopups;
};

bool allRgb(const int idx[3]) { return idx[0] >= 0 && idx[1] >= 0 && idx[2] >= 0; }

void setRgbItems(const Snapshot& s, const int idx[3], Detection& d) {
    for (int k = 0; k < 3; ++k) {
        d.rgb[k] = Item{};
        if (idx[k] >= 0) {
            d.rgb[k].found = true;
            d.rgb[k].box = s.elems[idx[k]].box;
            d.rgb[k].label = describe(s.elems[idx[k]]);
        }
    }
    d.rgbValueSettable = false;
    if (allRgb(idx)) {
        d.rgbValueSettable = valueSettable(s.live[idx[0]]) && valueSettable(s.live[idx[1]]) && valueSettable(s.live[idx[2]]);
        d.rgbNote.clear();
    }
}

// Looks first in native picker popups, then in the browser page.
PickerSearch findRgb(IUIAutomation* uia, HWND hwnd, Detection& d, const std::vector<HWND>& before) {
    PickerSearch result;
    for (auto& item : d.rgb) item = Item{};
    d.rgbValueSettable = false;

    auto popups = pickerPopups(hwnd, d.wheel.box, before);
    bool nonRgb = false;
    for (const auto& popup : popups) {
        if (popup.fresh) result.freshPopups.push_back(popup.hwnd);
        Snapshot s;
        if (!snapshotWindow(uia, popup.hwnd, s, true)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(popup.hwnd, &pid);
        if (d.diagPopup.size() < 1500) {
            d.diagPopup.push_back("=== Color picker popup: class=" + windowTextUtf8(popup.hwnd, true) +
                                  " title=\"" + windowTextUtf8(popup.hwnd, false) + "\" pid=" + std::to_string(pid) +
                                  " box=" + diagBox(popup.box) + (popup.fresh ? " new" : " near wheel") +
                                  " elements=" + std::to_string(s.elems.size()) + " ===");
            size_t room = 1500 - d.diagPopup.size();
            auto lines = diagnosticElements(s.elems, room);
            d.diagPopup.insert(d.diagPopup.end(), lines.begin(), lines.end());
            d.diagPopup.push_back("=== End of color picker popup ===");
        }
        int idx[3];
        findRgbBoxes(s.elems, idx);
        int tog = findPopupFormatToggle(s.elems);
        bool partial = idx[0] >= 0 || idx[1] >= 0 || idx[2] >= 0;
        if (allRgb(idx)) {
            setRgbItems(s, idx, d);
            result.popup = true;
            return result;
        }
        if (!result.toggle && tog >= 0 && (popup.fresh || looksNonRgb(s.elems) || partial)) {
            result.toggle = true;
            result.toggleX = s.elems[tog].box.cx();
            result.toggleY = s.elems[tog].box.cy();
            result.popup = true;
        }
        if (looksNonRgb(s.elems)) nonRgb = true;
        if (partial && !d.rgb[0].found && !d.rgb[1].found && !d.rgb[2].found) setRgbItems(s, idx, d);
    }
    if (d.diagPopup.empty()) d.diagPopup.push_back("=== Color picker popup: no matching browser popup window found ===");

    // A native popup in another format: toggle it there before scanning the whole page.
    if (result.toggle && nonRgb) {
        d.rgbNote = L"The picker seems to show hex or HSL instead of R, G, B.";
        return result;
    }

    Snapshot s;
    if (!snapshotWindow(uia, hwnd, s)) return result;
    int idx[3];
    findRgbBoxes(s.elems, idx);
    if (allRgb(idx)) {
        setRgbItems(s, idx, d);
        return result;
    }
    bool havePopupPartial = d.rgb[0].found || d.rgb[1].found || d.rgb[2].found;
    if (!havePopupPartial) setRgbItems(s, idx, d);
    if (!result.toggle) {
        int tog = findFormatToggle(s.elems);
        if (tog >= 0) {
            result.toggle = true;
            result.toggleX = s.elems[tog].box.cx();
            result.toggleY = s.elems[tog].box.cy();
        }
    }
    if (nonRgb || looksNonRgb(s.elems))
        d.rgbNote = L"The picker seems to show hex or HSL instead of R, G, B.";
    return result;
}

bool rgbFound(const Detection& d) {
    return d.rgb[0].found && d.rgb[1].found && d.rgb[2].found;
}

void closeDetectedPicker(const Box& wheel, int closeMethod, int delayMs, const std::vector<HWND>& popups) {
    bool useEscape = false;
    if (closeMethod == 0) {
        for (HWND h : popups) {
            RECT r{};
            if (IsWindow(h) && IsWindowVisible(h) && GetWindowRect(h, &r) && toBox(r).contains(wheel.cx(), wheel.cy()))
                useEscape = true;  // clicking the wheel position would click inside the popup
        }
    }
    closePickerUi(wheel, useEscape ? 1 : closeMethod, delayMs);
    for (HWND h : popups) {
        if (IsWindow(h) && IsWindowVisible(h)) {
            pressEscape();
            sleepMs(delayMs);
            break;
        }
    }
}

}  // namespace

bool isSupportedBrowser(void* h, std::wstring& name) {
    HWND hwnd = static_cast<HWND>(h);
    if (!hwnd) return false;
    std::wstring exe = exeName(hwnd);
    struct { const wchar_t* exe; const wchar_t* name; } known[] = {
        {L"chrome.exe", L"Chrome"}, {L"msedge.exe", L"Edge"}, {L"brave.exe", L"Brave"},
        {L"opera.exe", L"Opera"}, {L"firefox.exe", L"Firefox"}, {L"chromium.exe", L"Chromium"},
    };
    for (auto& k : known)
        if (exe == k.exe) { name = k.name; return true; }
    return false;
}

bool windowRect(void* h, Box& out) {
    RECT r{};
    if (!h || !GetWindowRect(static_cast<HWND>(h), &r)) return false;
    out = toBox(r);
    return true;
}

Detection detect(void* h, bool probePicker, int closeMethod, int delayMs) {
    Detection d;
    HWND hwnd = static_cast<HWND>(h);
    d.hwnd = h;
    d.inset = 4;
    if (!hwnd || !IsWindow(hwnd)) { d.message = L"No browser window was chosen."; return d; }
    if (!isSupportedBrowser(h, d.browser)) {
        d.message = L"The chosen window is not Chrome, Edge, Brave, Opera or Firefox. Click into the Strawpage tab and try again, or use the manual F6/F8/F9 setup.";
        return d;
    }
    windowRect(h, d.windowRect);
    ComInit com;
    Com<IUIAutomation> uia;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.out()));
    if (FAILED(hr) || !uia) { d.message = L"Windows UI Automation is not available. Use the manual F6/F8/F9 setup."; return d; }
    d.uiaOk = true;

    // Chromium turns its web accessibility tree on lazily and can turn it back off when idle.
    // Asking the page's render widget for its accessible object wakes it up.
    auto wakeRenderer = [&] {
        EnumChildWindows(hwnd, [](HWND c, LPARAM) -> BOOL {
            wchar_t cls[64]{};
            GetClassNameW(c, cls, 64);
            if (wcscmp(cls, L"Chrome_RenderWidgetHostHWND") == 0) {
                DWORD_PTR res = 0;
                SendMessageTimeoutW(c, WM_GETOBJECT, 0, LPARAM(OBJID_CLIENT), SMTO_ABORTIFHUNG, 500, &res);
                SendMessageTimeoutW(c, WM_GETOBJECT, 0, LPARAM(-25) /* UiaRootObjectId */, SMTO_ABORTIFHUNG, 500, &res);
            }
            return TRUE;
        }, 0);
    };
    wakeRenderer();

    Snapshot snap;
    int slider = -1;
    int attempts = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (attempt > 0) wakeRenderer();
        ++attempts;
        snap.clear();
        snapshotWindow(uia.p, hwnd, snap);
        slider = chooseSlider(snap.elems, snap.client);
        if (slider >= 0) break;
        if (attempt < 5) sleepMs(400);  // Chromium builds its accessibility tree lazily
    }
    improveWithRawView(uia.p, hwnd, snap);
    slider = chooseSlider(snap.elems, snap.client);

    WheelChoice wc = chooseWheel(snap.elems, slider, snap.client);
    Box wr = d.windowRect;
    CanvasChoice cc = chooseCanvas(snap.elems, slider, wr);
    d.diagTotal = snap.elems.size();
    d.diagElements = diagnosticElements(snap.elems);
    d.diagHeader = {
        std::string("Accessibility view: ") + (snap.raw ? "raw" : "control"),
        "Elements read: " + std::to_string(snap.elems.size()) + ", attempts: " + std::to_string(attempts) +
            ", depth limit reached: " + (snap.depthLimited ? "true" : "false") +
            ", element limit reached: " + (snap.sizeLimited ? "true" : "false"),
        "Browser window: " + diagBox(d.windowRect),
        "Browser client area: " + diagBox(snap.client),
        "Chosen canvas: " + (cc.index >= 0 ? diagElement(snap.elems[cc.index]) : "not found"),
        "Chosen size slider: " + (slider >= 0 ? diagElement(snap.elems[slider]) : "not found"),
        "Chosen color wheel: " + (wc.index >= 0 ? diagElement(snap.elems[wc.index]) + (wc.confident ? "" : " (low confidence)") : "not found")
    };

    if (snap.elems.size() < 3) {
        d.message = L"The browser exposed almost no UI elements. Accessibility may need enabling: open chrome://accessibility and turn on web accessibility, then reload the page. Manual F6/F8/F9 setup still works.";
        return d;
    }
    int doc = findDocument(snap);
    bool webArea = false;
    for (const Elem& e : snap.elems)
        if (e.automationId == "RootWebArea" || (e.kind == Kind::Document && e.className.empty() && e.box.w() > 200)) { webArea = true; break; }
    if (!webArea && slider < 0) {
        d.message = L"The browser didn't expose the page this time (its accessibility went idle). Open " +
                    std::wstring(d.browser == L"Opera" ? L"opera://accessibility" : L"chrome://accessibility") +
                    L", make sure Web accessibility and HTML are on, tick \"Lock the current accessibility mode\", reload the page and detect again. Your previous setup was kept.";
        return d;
    }

    if (slider >= 0) {
        const Elem& se = snap.elems[slider];
        d.slider.found = true;
        d.slider.box = se.box;
        d.slider.label = describe(se);
        d.haveRange = getRange(snap.live[slider], d);
        // The actual range control may also be exposed by a child element.
        if (!d.haveRange) {
            for (size_t i = size_t(slider) + 1; i < snap.elems.size(); ++i) {
                if (!isAncestor(snap.elems, slider, int(i))) {
                    // Descendants are stored contiguously by the depth-first walk.
                    break;
                }
                if (getRange(snap.live[i], d)) { d.haveRange = true; break; }
            }
        }
    }

    if (cc.index >= 0) {
        d.canvas.found = true;
        d.canvas.box = snap.elems[cc.index].box;
        d.canvas.label = describe(snap.elems[cc.index]);
    }

    if (wc.index >= 0) {
        d.wheel.found = true;
        d.wheel.box = snap.elems[wc.index].box;
        d.wheel.label = describe(snap.elems[wc.index]);
        d.wheel.confident = wc.confident;
    }

    if (probePicker && d.wheel.found) {
        {
            // Same approach as ForegroundGuard::focus(): our own window may still be in front.
            HWND f = GetForegroundWindow();
            if (!f || GetAncestor(f, GA_ROOT) != hwnd) {
                DWORD fgThread = f ? GetWindowThreadProcessId(f, nullptr) : 0;
                DWORD self = GetCurrentThreadId();
                bool attached = fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE);
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                BringWindowToTop(hwnd);
                SetForegroundWindow(hwnd);
                if (attached) AttachThreadInput(self, fgThread, FALSE);
                for (int i = 0; i < 30; ++i) {
                    HWND g = GetForegroundWindow();
                    if (g && GetAncestor(g, GA_ROOT) == hwnd) break;
                    sleepMs(10);
                }
            }
        }
        sleepMs(150);
        std::vector<HWND> before = browserWindows(hwnd);
        clickScreen(d.wheel.box.cx(), d.wheel.box.cy());
        sleepMs(std::max(400, delayMs * 2));
        PickerSearch picker = findRgb(uia.p, hwnd, d, before);
        if (!rgbFound(d) && !picker.popup) {
            // The native popup can appear or build its accessibility tree a little later.
            sleepMs(300);
            d.diagPopup.clear();
            picker = findRgb(uia.p, hwnd, d, before);
        }
        if (!rgbFound(d) && picker.toggle && (!d.rgbNote.empty() || picker.popup)) {
            // Cycle through formats if necessary (for example HEX -> RGB).
            for (int tries = 0; tries < (picker.popup ? 3 : 1); ++tries) {
                clickScreen(picker.toggleX, picker.toggleY);
                sleepMs(std::max(250, delayMs));
                d.diagPopup.push_back("=== After switching the color picker format ===");
                PickerSearch next = findRgb(uia.p, hwnd, d, before);
                for (HWND h : picker.freshPopups)
                    if (!containsWindow(next.freshPopups, h)) next.freshPopups.push_back(h);
                picker = next;
                if (rgbFound(d) || !picker.toggle) break;
            }
        }
        if (!rgbFound(d)) {
            // Some Chromium builds (Opera GX) expose the native picker window but nothing inside it.
            // Fall back to Chromium's fixed picker layout, measured on a 234x252 popup:
            // R, G, B boxes are centred at x = 53, 112, 170 and y = 198 from the popup's top-left.
            for (HWND h : picker.freshPopups) {
                RECT r{};
                if (!IsWindow(h) || !IsWindowVisible(h) || !GetWindowRect(h, &r)) continue;
                Box b = toBox(r);
                if (b.w() < 150 || b.w() > 400 || b.h() < 160 || b.h() > 450) continue;
                double sx = b.w() / 234.0, sy = b.h() / 252.0;
                const int xs[3] = {53, 112, 170};
                for (int k = 0; k < 3; ++k) {
                    int cx = b.l + int(std::lround(xs[k] * sx)), cy = b.t + int(std::lround(198 * sy));
                    int hw = int(std::lround(24 * sx)), hh = int(std::lround(12 * sy));
                    d.rgb[k] = Item{};
                    d.rgb[k].found = true;
                    d.rgb[k].box = Box{cx - hw, cy - hh, cx + hw, cy + hh};
                    d.rgb[k].label = L"picker layout (estimated)";
                    d.rgb[k].confident = false;
                }
                d.rgbValueSettable = false;
                d.rgbNote = L"R/G/B placed from the picker's standard layout; check them with Show detected.";
                d.diagPopup.push_back("=== R/G/B placed from Chromium picker layout in popup " + diagBox(b) + " ===");
                break;
            }
        }
        closeDetectedPicker(d.wheel.box, closeMethod, delayMs, picker.freshPopups);
    }

    std::wstring m = L"Detected in " + d.browser + L": ";
    m += d.canvas.found ? L"canvas ✓" : L"canvas ✗";
    m += d.slider.found ? L", size slider ✓" : L", size slider ✗";
    m += d.wheel.found ? (d.wheel.confident ? L", color wheel ✓" : L", color wheel ✓ (low confidence)") : L", color wheel ✗";
    if (probePicker) m += (d.rgb[0].found && d.rgb[1].found && d.rgb[2].found) ? L", R/G/B ✓" : L", R/G/B ✗";
    if (slider < 0) m += L". No slider found; accessibility may need enabling (chrome://accessibility). Missing items can be set manually with F6/F8/F9.";
    else m += L". Missing items can be set manually with F6/F8/F9.";
    if (!d.rgbNote.empty()) m += L" " + d.rgbNote;
    d.message = m;
    return d;
}

// Read-only: never set the slider through UIA, because the page may ignore
// value changes that are not accompanied by real input events.
bool getSliderValue(void* h, double& value) {
    HWND hwnd = static_cast<HWND>(h);
    if (!hwnd || !IsWindow(hwnd)) return false;
    ComInit com;
    Com<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.out()))) || !uia) return false;

    // The slider was just focused by the keyboard interaction.
    Com<IUIAutomationElement> focused;
    if (SUCCEEDED(uia->GetFocusedElement(focused.out())) && focused) {
        DWORD pid = 0, fpid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        int epid = 0;
        focused->get_CurrentProcessId(&epid);
        fpid = DWORD(epid);
        CONTROLTYPEID type = 0;
        focused->get_CurrentControlType(&type);
        BSTR id = nullptr, cls = nullptr;
        std::string ident;
        if (SUCCEEDED(focused->get_CurrentAutomationId(&id)) && id) { ident += utf8(id); SysFreeString(id); }
        if (SUCCEEDED(focused->get_CurrentClassName(&cls)) && cls) { ident += " " + utf8(cls); SysFreeString(cls); }
        if (pid == fpid && (type == UIA_SliderControlTypeId || has(ident, "canvsizing"))) {
            Com<IUIAutomationRangeValuePattern> rv;
            if (SUCCEEDED(focused->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_PPV_ARGS(rv.out()))) && rv &&
                SUCCEEDED(rv->get_CurrentValue(&value))) return true;
        }
    }

    Snapshot s;
    if (!snapshotWindow(uia.p, hwnd, s)) return false;
    improveWithRawView(uia.p, hwnd, s, true);
    int slider = chooseSlider(s.elems, s.client);
    if (slider < 0) return false;
    Com<IUIAutomationRangeValuePattern> rv;
    s.live[slider]->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_PPV_ARGS(rv.out()));
    if (!rv && s.elems[slider].kind != Kind::Slider) {
        for (size_t i = size_t(slider) + 1; i < s.elems.size() && isAncestor(s.elems, slider, int(i)); ++i) {
            if (SUCCEEDED(s.live[i]->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_PPV_ARGS(rv.out()))) && rv) break;
        }
    }
    return rv && SUCCEEDED(rv->get_CurrentValue(&value));
}

bool setRgbValues(void* h, const Box wheel, int r, int g, int b, int closeMethod, int delayMs) {
    HWND hwnd = static_cast<HWND>(h);
    if (!hwnd || !IsWindow(hwnd) || wheel.empty()) return false;
    ComInit com;
    Com<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.out()))) || !uia) return false;
    std::vector<HWND> before = browserWindows(hwnd);
    clickScreen(wheel.cx(), wheel.cy());
    sleepMs(std::max(300, delayMs));
    bool ok = false;
    std::vector<HWND> fresh;
    auto writeValues = [&](HWND target, bool raw) {
        Snapshot s;
        if (!snapshotWindow(uia.p, target, s, raw)) return false;
        int idx[3];
        findRgbBoxes(s.elems, idx);
        if (!allRgb(idx)) return false;
        const int vals[3] = {r, g, b};
        for (int k = 0; k < 3; ++k) {
            Com<IUIAutomationValuePattern> vp;
            if (FAILED(s.live[idx[k]]->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(vp.out()))) || !vp) return false;
            BOOL ro = TRUE;
            vp->get_CurrentIsReadOnly(&ro);
            if (ro) return false;
            BSTR v = SysAllocString(std::to_wstring(vals[k]).c_str());
            bool written = SUCCEEDED(vp->SetValue(v));
            SysFreeString(v);
            if (!written) return false;
        }
        return true;
    };
    for (const auto& popup : pickerPopups(hwnd, wheel, before)) {
        if (popup.fresh) fresh.push_back(popup.hwnd);
        if (!ok) ok = writeValues(popup.hwnd, true);
    }
    if (!ok) ok = writeValues(hwnd, false);
    closeDetectedPicker(wheel, closeMethod, delayMs, fresh);
    return ok;
}

}  // namespace cda
