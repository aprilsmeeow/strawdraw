#pragma once
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>

// Shared light/dark appearance for all three StrawDraw editions.
namespace sdtheme {

constexpr int kToggleId = 3000;
constexpr COLORREF kBackground = RGB(0x1e, 0x1e, 0x1e);
constexpr COLORREF kPanel = RGB(0x25, 0x25, 0x26);
constexpr COLORREF kText = RGB(0xe6, 0xe6, 0xe6);
constexpr COLORREF kDisabled = RGB(0x9a, 0x9a, 0x9a);
constexpr COLORREF kBorder = RGB(0x50, 0x50, 0x52);
constexpr COLORREF kAccent = RGB(0x00, 0x78, 0xd7);

inline bool dark = false;
inline bool loaded = false;
inline bool explicitChoice = false;
inline HWND mainWindow = nullptr;
inline std::filesystem::path settingsPath;
inline std::wstring settingsSection;
inline COLORREF lightListBg = RGB(255, 255, 255), lightListText = RGB(0, 0, 0), lightListTextBg = RGB(255, 255, 255);
inline HWND savedList = nullptr;

template <class T> inline T loadProc(const wchar_t* dll, const char* name) {
    HMODULE m = LoadLibraryW(dll);
    T f = nullptr;
    if (m) {
        FARPROC p = GetProcAddress(m, name);
        std::memcpy(&f, &p, sizeof(f));
    }
    return f;
}

inline HBRUSH backgroundBrush() { static HBRUSH b = CreateSolidBrush(kBackground); return b; }
inline HBRUSH panelBrush() { static HBRUSH b = CreateSolidBrush(kPanel); return b; }
inline HBRUSH borderBrush() { static HBRUSH b = CreateSolidBrush(kBorder); return b; }
inline HBRUSH accentBrush() { static HBRUSH b = CreateSolidBrush(kAccent); return b; }

inline void fill(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

inline bool isClass(HWND h, const wchar_t* cls) {
    wchar_t b[64]{};
    GetClassNameW(h, b, 63);
    return _wcsicmp(b, cls) == 0;
}

inline std::wstring windowText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(size_t(std::max(0, n)) + 1, L'\0');
    int got = GetWindowTextW(h, s.data(), n + 1);
    s.resize(size_t(std::max(0, got)));
    return s;
}

inline int px(HWND h, int v) {
    UINT dpi = GetDpiForWindow(h);
    if (!dpi) dpi = 96;
    return MulDiv(v, int(dpi), 96);
}

inline void load(const std::filesystem::path& path, const wchar_t* section) {
    settingsPath = path;
    settingsSection = section;
    int saved = path.empty() ? -1 : int(GetPrivateProfileIntW(section, L"DarkMode", 2, path.c_str()));
    explicitChoice = saved == 0 || saved == 1;
    if (explicitChoice) dark = saved == 1;
    else {
        DWORD value = 1, size = sizeof(value);
        LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
        dark = st == ERROR_SUCCESS && value == 0;
    }
    loaded = true;
}

inline void save() {
    if (!loaded || !explicitChoice || settingsPath.empty()) return;
    WritePrivateProfileStringW(settingsSection.c_str(), L"DarkMode", dark ? L"1" : L"0", settingsPath.c_str());
}

inline bool isCheck(LONG_PTR style) {
    LONG_PTR t = style & BS_TYPEMASK;
    return t == BS_CHECKBOX || t == BS_AUTOCHECKBOX || t == BS_RADIOBUTTON || t == BS_AUTORADIOBUTTON ||
           t == BS_3STATE || t == BS_AUTO3STATE;
}

inline bool mouseOver(HWND h) {
    POINT p{}; RECT r{};
    GetCursorPos(&p); GetWindowRect(h, &r);
    return PtInRect(&r, p) && WindowFromPoint(p) == h;
}

inline void drawText(HWND h, HDC dc, const std::wstring& s, RECT r, UINT flags) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, IsWindowEnabled(h) ? kText : kDisabled);
    if (SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) flags |= DT_HIDEPREFIX;
    DrawTextW(dc, s.c_str(), int(s.size()), &r, flags);
}

inline void drawCheck(HWND h, HDC dc, RECT box, bool radio, bool on) {
    bool enabled = IsWindowEnabled(h) != FALSE;
    COLORREF edge = enabled ? (on ? kAccent : RGB(0xa0, 0xa0, 0xa0)) : RGB(0x70, 0x70, 0x70);
    COLORREF inside = on ? (enabled ? kAccent : RGB(0x50, 0x60, 0x70)) : kPanel;
    HPEN pen = CreatePen(PS_SOLID, 1, edge);
    HBRUSH br = CreateSolidBrush(inside);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, br);
    if (radio) {
        Ellipse(dc, box.left, box.top, box.right, box.bottom);
        if (on) {
            HBRUSH dot = CreateSolidBrush(RGB(255, 255, 255));
            HGDIOBJ old = SelectObject(dc, dot);
            HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
            int inset = std::max(3, int(box.right - box.left) / 3);
            Ellipse(dc, box.left + inset, box.top + inset, box.right - inset + 1, box.bottom - inset + 1);
            SelectObject(dc, oldPen);
            SelectObject(dc, old);
            DeleteObject(dot);
        }
    } else {
        Rectangle(dc, box.left, box.top, box.right, box.bottom);
        if (on) {
            HPEN tick = CreatePen(PS_SOLID, std::max(1, px(h, 2)), RGB(255, 255, 255));
            SelectObject(dc, tick);
            int w = box.right - box.left, ht = box.bottom - box.top;
            MoveToEx(dc, box.left + w / 5, box.top + ht / 2, nullptr);
            LineTo(dc, box.left + (w * 2) / 5, box.top + (ht * 3) / 4);
            LineTo(dc, box.right - std::max(2, w / 5), box.top + ht / 4);
            SelectObject(dc, pen);
            DeleteObject(tick);
        }
    }
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

inline bool paintControl(HWND h, HDC dc) {
    RECT r{}; GetClientRect(h, &r);
    HFONT f = reinterpret_cast<HFONT>(SendMessageW(h, WM_GETFONT, 0, 0));
    HGDIOBJ oldFont = f ? SelectObject(dc, f) : nullptr;
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
    bool handled = true;
    bool focus = GetFocus() == h;

    if (isClass(h, L"Button")) {
        std::wstring s = windowText(h);
        LRESULT state = SendMessageW(h, BM_GETSTATE, 0, 0);
        if (isCheck(style)) {
            FillRect(dc, &r, backgroundBrush());
            bool radio = (style & BS_TYPEMASK) == BS_RADIOBUTTON || (style & BS_TYPEMASK) == BS_AUTORADIOBUTTON;
            int size = std::min(px(h, 13), std::max(8, int(r.bottom) - 2));
            RECT box{r.left + px(h, 1), r.top + (r.bottom - r.top - size) / 2, 0, 0};
            box.right = box.left + size; box.bottom = box.top + size;
            drawCheck(h, dc, box, radio, SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED);
            RECT tr = r; tr.left = box.right + px(h, 5);
            drawText(h, dc, s, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (focus && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
                RECT measured = tr;
                DrawTextW(dc, s.c_str(), int(s.size()), &measured, DT_CALCRECT | DT_SINGLELINE);
                int th = measured.bottom - measured.top;
                RECT fr{tr.left - 1, (r.bottom - th) / 2, std::min(r.right, tr.left + measured.right - measured.left + 2), (r.bottom + th) / 2};
                SetTextColor(dc, kText); SetBkColor(dc, kBackground);
                DrawFocusRect(dc, &fr);
            }
        } else {
            COLORREF bg = RGB(0x32, 0x32, 0x34);
            if (IsWindowEnabled(h)) {
                if (state & BST_PUSHED) bg = RGB(0x1f, 0x4e, 0x73);
                else if (mouseOver(h)) bg = RGB(0x3e, 0x3e, 0x42);
            } else bg = kPanel;
            fill(dc, r, bg);
            FrameRect(dc, &r, focus && IsWindowEnabled(h) ? accentBrush() : borderBrush());
            RECT tr = r; InflateRect(&tr, -px(h, 3), -px(h, 2));
            drawText(h, dc, s, tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    } else if (isClass(h, L"ComboBox")) {
        FillRect(dc, &r, panelBrush());
        FrameRect(dc, &r, focus && IsWindowEnabled(h) ? accentBrush() : borderBrush());
        int arrowW = std::min(px(h, 22), int(r.right) / 2);
        RECT tr = r; tr.left += px(h, 5); tr.right -= arrowW;
        drawText(h, dc, windowText(h), tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        int cx = r.right - arrowW / 2 - 1, cy = (r.top + r.bottom) / 2;
        int a = std::max(3, px(h, 3));
        POINT pts[3] = {{cx - a, cy - a / 2}, {cx + a + 1, cy - a / 2}, {cx, cy + a}};
        HBRUSH b = CreateSolidBrush(IsWindowEnabled(h) ? kText : kDisabled);
        HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
        Polygon(dc, pts, 3);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(b);
    } else if (isClass(h, TRACKBAR_CLASSW)) {
        FillRect(dc, &r, backgroundBrush());
        RECT ch{}, th{};
        SendMessageW(h, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&ch));
        SendMessageW(h, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&th));
        fill(dc, ch, RGB(0x60, 0x60, 0x64));
        RECT done = ch;
        done.right = std::clamp((th.left + th.right) / 2, ch.left, ch.right);
        fill(dc, done, IsWindowEnabled(h) ? kAccent : RGB(0x70, 0x70, 0x70));
        fill(dc, th, IsWindowEnabled(h) ? RGB(0xd8, 0xd8, 0xd8) : RGB(0x88, 0x88, 0x88));
        FrameRect(dc, &th, focus ? accentBrush() : borderBrush());
    } else if (isClass(h, PROGRESS_CLASSW)) {
        FillRect(dc, &r, panelBrush());
        FrameRect(dc, &r, borderBrush());
        PBRANGE range{};
        SendMessageW(h, PBM_GETRANGE, TRUE, reinterpret_cast<LPARAM>(&range));
        int pos = int(SendMessageW(h, PBM_GETPOS, 0, 0));
        if (range.iHigh > range.iLow) {
            RECT bar = r; InflateRect(&bar, -1, -1);
            double v = std::clamp(double(pos - range.iLow) / double(range.iHigh - range.iLow), 0.0, 1.0);
            bar.right = bar.left + int((bar.right - bar.left) * v);
            FillRect(dc, &bar, accentBrush());
        }
    } else if (isClass(h, WC_HEADERW)) {
        FillRect(dc, &r, backgroundBrush());
        int count = int(SendMessageW(h, HDM_GETITEMCOUNT, 0, 0));
        for (int i = 0; i < count; ++i) {
            RECT ir{};
            SendMessageW(h, HDM_GETITEMRECT, WPARAM(i), reinterpret_cast<LPARAM>(&ir));
            wchar_t text[128]{};
            HDITEMW item{};
            item.mask = HDI_TEXT | HDI_FORMAT;
            item.pszText = text; item.cchTextMax = 127;
            SendMessageW(h, HDM_GETITEMW, WPARAM(i), reinterpret_cast<LPARAM>(&item));
            fill(dc, ir, kPanel);
            FrameRect(dc, &ir, borderBrush());
            RECT tr = ir; tr.left += px(h, 5); tr.right -= px(h, 3);
            UINT fmt = DT_LEFT;
            if ((item.fmt & HDF_JUSTIFYMASK) == HDF_CENTER) fmt = DT_CENTER;
            else if ((item.fmt & HDF_JUSTIFYMASK) == HDF_RIGHT) fmt = DT_RIGHT;
            drawText(h, dc, text, tr, fmt | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    } else handled = false;

    if (oldFont) SelectObject(dc, oldFont);
    return handled;
}

inline bool framed(HWND h) {
    return isClass(h, L"Edit") || isClass(h, WC_LISTVIEWW) || isClass(h, L"ListBox") || isClass(h, L"ComboLBox") ||
           isClass(h, L"StrawDrawPreview");
}

inline void paintScrollbars(HWND h) {
    if (!dark || (!isClass(h, L"Edit") && !isClass(h, WC_LISTVIEWW) && !isClass(h, L"ListBox") &&
                  !isClass(h, L"ComboLBox"))) return;
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
    bool vert = (style & WS_VSCROLL) != 0, horz = (style & WS_HSCROLL) != 0;
    if (!vert && !horz) return;
    RECT wr{}; GetWindowRect(h, &wr);
    HDC dc = GetWindowDC(h);
    if (!dc) return;
    RECT vb{}, hb{};
    for (int k = 0; k < 2; ++k) {
        if ((k == 0 && !vert) || (k == 1 && !horz)) continue;
        SCROLLBARINFO si{}; si.cbSize = sizeof(si);
        if (!GetScrollBarInfo(h, k == 0 ? OBJID_VSCROLL : OBJID_HSCROLL, &si)) continue;
        RECT b = si.rcScrollBar;
        OffsetRect(&b, -wr.left, -wr.top);
        if (k == 0) vb = b; else hb = b;
        fill(dc, b, kPanel);
        RECT thumb = b;
        if (k == 0) {
            thumb.top = b.top + si.xyThumbTop;
            thumb.bottom = b.top + si.xyThumbBottom;
            InflateRect(&thumb, -std::max(2, px(h, 3)), 0);
        } else {
            thumb.left = b.left + si.xyThumbTop;
            thumb.right = b.left + si.xyThumbBottom;
            InflateRect(&thumb, 0, -std::max(2, px(h, 3)));
        }
        if (thumb.right > thumb.left && thumb.bottom > thumb.top) fill(dc, thumb, RGB(0x70, 0x70, 0x74));
        int len = si.dxyLineButton;
        for (int e = 0; e < 2; ++e) {
            int cx, cy;
            if (k == 0) {
                cx = (b.left + b.right) / 2;
                cy = e == 0 ? b.top + len / 2 : b.bottom - len / 2;
            } else {
                cx = e == 0 ? b.left + len / 2 : b.right - len / 2;
                cy = (b.top + b.bottom) / 2;
            }
            int a = std::max(2, px(h, 3));
            POINT pts[3];
            int dir = e == 0 ? -1 : 1;
            if (k == 0) {
                pts[0] = {cx - a, cy - dir * a / 2};
                pts[1] = {cx + a, cy - dir * a / 2};
                pts[2] = {cx, cy + dir * a};
            } else {
                pts[0] = {cx - dir * a / 2, cy - a};
                pts[1] = {cx - dir * a / 2, cy + a};
                pts[2] = {cx + dir * a, cy};
            }
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(0xb0, 0xb0, 0xb0));
            HGDIOBJ old = SelectObject(dc, pen);
            MoveToEx(dc, pts[0].x, pts[0].y, nullptr);
            LineTo(dc, pts[2].x, pts[2].y);
            LineTo(dc, pts[1].x, pts[1].y);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }
    if (vert && horz && vb.right > vb.left && hb.bottom > hb.top) {
        RECT corner{vb.left, hb.top, vb.right, hb.bottom};
        fill(dc, corner, kPanel);
    }
    ReleaseDC(h, dc);
}

inline void paintListChecks(HWND h) {
    if (!dark || !isClass(h, WC_LISTVIEWW)) return;
    HDC dc = GetDC(h);
    if (!dc) return;
    int saved = SaveDC(dc);
    RECT client{}; GetClientRect(h, &client);
    HWND header = ListView_GetHeader(h);
    if (header && IsWindowVisible(header)) {
        RECT hr{}; GetWindowRect(header, &hr);
        MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&hr), 2);
        client.top = std::max(client.top, hr.bottom);
    }
    IntersectClipRect(dc, client.left, client.top, client.right, client.bottom);
    int top = ListView_GetTopIndex(h);
    int end = std::min(ListView_GetItemCount(h), top + ListView_GetCountPerPage(h) + 2);
    for (int i = std::max(0, top); i < end; ++i) {
        RECT bounds{}, label{};
        if (!ListView_GetItemRect(h, i, &bounds, LVIR_BOUNDS)) continue;
        if (!ListView_GetItemRect(h, i, &label, LVIR_LABEL)) continue;
        int size = std::min(px(h, 13), std::max(8, int(bounds.bottom - bounds.top) - 3));
        RECT box{};
        box.left = bounds.left + px(h, 3);
        box.top = bounds.top + (bounds.bottom - bounds.top - size) / 2;
        box.right = box.left + size;
        box.bottom = box.top + size;
        RECT clear{bounds.left, bounds.top + 1, std::min(label.left, bounds.left + px(h, 19)), bounds.bottom - 1};
        bool selected = (ListView_GetItemState(h, i, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        COLORREF bg = selected ? GetSysColor(COLOR_HIGHLIGHT) : kPanel;
        if (clear.right > clear.left) fill(dc, clear, bg);
        drawCheck(h, dc, box, false, ListView_GetCheckState(h, i) != 0);
    }
    RestoreDC(dc, saved);
    ReleaseDC(h, dc);
}

inline void paintFrame(HWND h) {
    if (!dark || !framed(h)) return;
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (!(style & WS_BORDER) && !(ex & (WS_EX_CLIENTEDGE | WS_EX_STATICEDGE))) return;
    RECT wr{}, cr{};
    GetWindowRect(h, &wr);
    HDC dc = GetWindowDC(h);
    if (!dc) return;
    cr = {0, 0, wr.right - wr.left, wr.bottom - wr.top};
    FrameRect(dc, &cr, borderBrush());
    if (ex & WS_EX_CLIENTEDGE) {
        InflateRect(&cr, -1, -1);
        FrameRect(dc, &cr, panelBrush());
    }
    ReleaseDC(h, dc);
}

inline bool colorMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    if (!dark) return false;
    HDC dc = reinterpret_cast<HDC>(wp);
    HWND h = reinterpret_cast<HWND>(lp);
    switch (msg) {
        case WM_CTLCOLORSTATIC:
            SetTextColor(dc, h && !IsWindowEnabled(h) ? kDisabled : kText);
            if (h && isClass(h, L"Edit")) {
                SetBkColor(dc, kPanel);
                SetBkMode(dc, OPAQUE);
                result = reinterpret_cast<LRESULT>(panelBrush());
            } else {
                SetBkColor(dc, kBackground);
                SetBkMode(dc, TRANSPARENT);
                result = reinterpret_cast<LRESULT>(backgroundBrush());
            }
            return true;
        case WM_CTLCOLORBTN:
            SetTextColor(dc, kText);
            SetBkColor(dc, kBackground);
            result = reinterpret_cast<LRESULT>(backgroundBrush());
            return true;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORSCROLLBAR:
            SetTextColor(dc, h && !IsWindowEnabled(h) ? kDisabled : kText);
            SetBkColor(dc, kPanel);
            result = reinterpret_cast<LRESULT>(panelBrush());
            return true;
    }
    return false;
}

inline LRESULT CALLBACK childProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    LRESULT cr = 0;
    if (colorMessage(msg, wp, lp, cr)) return cr;
    if (dark) {
        bool custom = isClass(h, L"Button") || isClass(h, L"ComboBox") || isClass(h, TRACKBAR_CLASSW) ||
                      isClass(h, PROGRESS_CLASSW) || isClass(h, WC_HEADERW);
        if (custom && msg == WM_PAINT) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r{}; GetClientRect(h, &r);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, int(r.right)), std::max(1, int(r.bottom)));
            HGDIOBJ old = SelectObject(mem, bmp);
            paintControl(h, mem);
            BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
        if (custom && (msg == WM_PRINTCLIENT || msg == WM_PRINT) && wp) {
            paintControl(h, reinterpret_cast<HDC>(wp));
            return 0;
        }
        if (custom && msg == WM_ERASEBKGND) return 1;
        if (isClass(h, WC_LISTVIEWW) && msg == WM_NOTIFY) {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm && nm->code == NM_CUSTOMDRAW && isClass(nm->hwndFrom, WC_HEADERW)) {
                // The header subclass paints itself.
                return CDRF_DODEFAULT;
            }
        }
    }

    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(h, childProc, id);
        return DefSubclassProc(h, msg, wp, lp);
    }
    LRESULT result = DefSubclassProc(h, msg, wp, lp);
    if (dark) {
        if (msg == WM_NCPAINT || msg == WM_PAINT || ((msg == WM_NCACTIVATE) && framed(h)))
            paintFrame(h);
        if (msg == WM_PAINT) paintListChecks(h);
        if (msg == WM_NCPAINT || msg == WM_PAINT || msg == WM_VSCROLL || msg == WM_HSCROLL ||
            msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL || msg == WM_NCLBUTTONDOWN ||
            msg == WM_NCLBUTTONUP || msg == WM_NCMOUSEMOVE || msg == WM_NCMOUSELEAVE ||
            msg == SBM_SETSCROLLINFO || msg == WM_TIMER || msg == WM_SIZE ||
            (isClass(h, L"Edit") && (msg == WM_SETTEXT || msg == EM_LINESCROLL)))
            paintScrollbars(h);
        bool repaint = msg == WM_ENABLE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_SETTEXT ||
                       msg == BM_SETCHECK || msg == BM_SETSTATE || msg == CB_SETCURSEL || msg == CB_SHOWDROPDOWN ||
                       msg == TBM_SETPOS || msg == PBM_SETPOS || msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE ||
                       msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_UPDATEUISTATE;
        if (repaint && (isClass(h, L"Button") || isClass(h, L"ComboBox") || isClass(h, TRACKBAR_CLASSW) ||
                        isClass(h, PROGRESS_CLASSW))) {
            if (msg == WM_MOUSEMOVE) {
                TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
                TrackMouseEvent(&t);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
    }
    return result;
}

inline void setTitle(HWND h) {
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static Fn fn = loadProc<Fn>(L"dwmapi.dll", "DwmSetWindowAttribute");
    if (!fn) return;
    BOOL value = dark ? TRUE : FALSE;
    if (FAILED(fn(h, 20, &value, sizeof(value)))) fn(h, 19, &value, sizeof(value));
}

inline void themeChild(HWND h) {
    using Fn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    static Fn fn = loadProc<Fn>(L"uxtheme.dll", "SetWindowTheme");
    SetWindowSubclass(h, childProc, 3000, 0);
    if (fn) {
        if (dark) {
            if (isClass(h, L"ComboBox") || isClass(h, L"Edit")) fn(h, L"DarkMode_CFD", nullptr);
            else if (!isClass(h, L"StrawDrawPreview")) fn(h, L"DarkMode_Explorer", nullptr);
        } else {
            // Only reset controls that were previously given a dark theme.
        }
    }
}

inline BOOL CALLBACK applyChild(HWND h, LPARAM reset) {
    themeChild(h);
    if (!dark && reset) {
        using Fn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
        static Fn fn = loadProc<Fn>(L"uxtheme.dll", "SetWindowTheme");
        if (fn && !isClass(h, L"StrawDrawPreview")) fn(h, nullptr, nullptr);
    }
    if (isClass(h, WC_LISTVIEWW)) {
        if (savedList != h) {
            savedList = h;
            lightListBg = ListView_GetBkColor(h);
            lightListText = ListView_GetTextColor(h);
            lightListTextBg = ListView_GetTextBkColor(h);
        }
        ListView_SetBkColor(h, dark ? kPanel : lightListBg);
        ListView_SetTextColor(h, dark ? kText : lightListText);
        ListView_SetTextBkColor(h, dark ? kPanel : lightListTextBg);
    }
    if (isClass(h, L"ComboBox")) {
        COMBOBOXINFO ci{}; ci.cbSize = sizeof(ci);
        if (GetComboBoxInfo(h, &ci) && ci.hwndList) {
            SetWindowSubclass(ci.hwndList, childProc, 3000, 0);
            using Fn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
            static Fn fn = loadProc<Fn>(L"uxtheme.dll", "SetWindowTheme");
            if (fn) {
                if (dark) fn(ci.hwndList, L"DarkMode_Explorer", nullptr);
                else if (reset) fn(ci.hwndList, nullptr, nullptr);
            }
            InvalidateRect(ci.hwndList, nullptr, TRUE);
        }
    }
    return TRUE;
}

inline void apply(bool reset = false) {
    HWND h = mainWindow;
    if (!h || !IsWindow(h)) return;
    setTitle(h);
    HWND toggle = GetDlgItem(h, kToggleId);
    if (toggle) SendMessageW(toggle, BM_SETCHECK, dark ? BST_CHECKED : BST_UNCHECKED, 0);
    EnumChildWindows(h, applyChild, reset ? 1 : 0);
    RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

inline bool handle(HWND h, UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    if (colorMessage(msg, wp, lp, result)) return true;
    if (msg == WM_ERASEBKGND && dark) {
        RECT r{}; GetClientRect(h, &r);
        FillRect(reinterpret_cast<HDC>(wp), &r, backgroundBrush());
        result = 1;
        return true;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == kToggleId && HIWORD(wp) == BN_CLICKED) {
        bool previous = dark;
        dark = SendMessageW(GetDlgItem(h, kToggleId), BM_GETCHECK, 0, 0) == BST_CHECKED;
        explicitChoice = true;
        save();
        apply(previous && !dark);
        result = 0;
        return true;
    }
    if (msg == WM_SETTINGCHANGE && loaded && !explicitChoice && mainWindow) {
        if (lp && wcscmp(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0) {
            bool previous = dark;
            load(settingsPath, settingsSection.c_str());
            if (previous != dark) apply(previous && !dark);
        }
    }
    if (msg == WM_NOTIFY && dark && lp) {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm->code == NM_CUSTOMDRAW && nm->hwndFrom && isClass(nm->hwndFrom, TRACKBAR_CLASSW)) {
            auto* c = reinterpret_cast<NMCUSTOMDRAW*>(lp);
            result = CDRF_DODEFAULT;
            if (c->dwDrawStage == CDDS_PREPAINT) {
                RECT r{}; GetClientRect(nm->hwndFrom, &r);
                FillRect(c->hdc, &r, backgroundBrush());
                result = CDRF_NOTIFYITEMDRAW;
            } else if (c->dwDrawStage == CDDS_ITEMPREPAINT) {
                if (c->dwItemSpec == TBCD_CHANNEL) fill(c->hdc, c->rc, RGB(0x60, 0x60, 0x64));
                else fill(c->hdc, c->rc, RGB(0xd8, 0xd8, 0xd8));
                result = CDRF_SKIPDEFAULT;
            }
            return true;
        }
        if (nm->code == NM_CUSTOMDRAW && nm->hwndFrom && isClass(nm->hwndFrom, WC_LISTVIEWW)) {
            auto* c = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
            c->clrText = kText;
            c->clrTextBk = kPanel;
        }
    }
    return false;
}

inline COLORREF previewBackground() { return dark ? kBackground : RGB(232, 234, 237); }
inline COLORREF previewBorder() { return dark ? kBorder : RGB(170, 174, 180); }

inline void drawPreviewFrame(HDC dc, RECT r) {
    if (dark) FrameRect(dc, &r, borderBrush());
    else {
        HBRUSH b = CreateSolidBrush(RGB(200, 203, 208));
        FrameRect(dc, &r, b);
        DeleteObject(b);
    }
}

}  // namespace sdtheme
