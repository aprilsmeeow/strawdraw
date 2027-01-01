#include "settings_migration.h"
#include "theme.h"
#include <fstream>
#include "painter_auto.h"
#include <initializer_list>
#include "layers.h"
#include "uia_auto.h"
#include <thread>
#include <commctrl.h>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <ctime>

namespace {
constexpr UINT WM_WORKER = WM_APP + 1;
constexpr UINT_PTR TIMER_POLL = 1, TIMER_DEBOUNCE = 2;

enum Id {
    ID_OPEN = 100, ID_EXPORT, ID_IMAGE,
    ID_OUTLINE, ID_FILL, ID_BOTH, ID_SOLID, ID_DITHER,
    ID_EDGE_LABEL, ID_EDGE, ID_THRESHOLD_LABEL, ID_THRESHOLD,
    ID_SPACING_LABEL, ID_SPACING, ID_SPEED_LABEL, ID_SPEED,
    ID_CONTRAST, ID_AREA_TITLE, ID_TL, ID_BR, ID_AREA,
    ID_INFO, ID_START, ID_PAUSE, ID_STOP, ID_PROGRESS, ID_STATUS,
    ID_MODE_LABEL, ID_STYLE_LABEL,
    // layers
    ID_COLORS_LABEL, ID_COLORS, ID_SKIPWHITE,
    ID_LAYERS, ID_ALL, ID_NONE, ID_UP, ID_DOWN,
    ID_PREV_ALL, ID_PREV_ONE,
    ID_ORDER_LABEL, ID_ORDER,
    ID_CM_LABEL, ID_CM_SINGLE, ID_CM_AUTO, ID_CM_PAUSE,
    ID_SETUP_LABEL, ID_SETUP_TARGET, ID_SETUP_SET, ID_SETUP_GUIDE, ID_SETUP_STATUS,
    ID_CLOSE_LABEL, ID_CLOSE, ID_COMMIT_LABEL, ID_COMMIT, ID_DELAY_LABEL, ID_DELAY, ID_TEST,
    ID_SIZE_ENABLE, ID_SIZE_FILL_LABEL, ID_SIZE_FILL, ID_SIZE_OUT_LABEL, ID_SIZE_OUT,
    ID_LAYER_SIZE_LABEL, ID_LAYER_SIZE, ID_LAYER_SIZE_USE, ID_LAYER_SIZE_CLEAR,
    // marker range / canvas scale / spacing
    ID_RANGE_LABEL, ID_MIN_LABEL, ID_MIN, ID_MAX_LABEL, ID_MAX, ID_STEP_LABEL, ID_STEP,
    ID_SCALE_LABEL, ID_SCALE, ID_SPACING_MANUAL, ID_SPACING_INFO,
    // layer by
    ID_LAYERBY_LABEL, ID_LAYERBY, ID_BANDS_LABEL, ID_BANDS, ID_BAND_ADD, ID_BAND_REMOVE,
    ID_BAND_FROM_LABEL, ID_BAND_FROM, ID_BAND_TO_LABEL, ID_BAND_TO, ID_BAND_APPLY,
    // auto-detect
    ID_AUTO_DETECT, ID_AUTO_SHOW, ID_AUTO_BEFORE, ID_AUTO_PROBE, ID_AUTO_INSET_LABEL, ID_AUTO_INSET, ID_AUTO_PANEL, ID_AUTO_LOG
};

// ---- auto-detect state ----
cda::Detection lastDet;
bool haveDet = false;
HWND browserWnd = nullptr;
std::atomic<bool> detecting{false};
int autoInset = 4;
bool useUiaValues = true;
bool detectThenStart = false;     // detection was requested as part of Start
constexpr UINT WM_DETECT_DONE = WM_APP + 30;

constexpr int ID_OVERLAP_LABEL = 400, ID_OVERLAP = 401, ID_FILL_BACKGROUND = 402;
constexpr int ID_SIZES_LABEL = 403, ID_SIZES = 404, ID_SIZES_CUSTOM = 405, ID_SIZES_INFO = 406;

// Marker size settings (Strawpage units).
int markerMin = 2, markerMax = 12, markerStep = 2;
double canvasScale = 1.0;
bool spacingManual = false;
int fillSize = 10, outlineSize = 4, layerSizeChoice = 4;  // Strawpage units

// Brightness bands.
bool layerByBrightness = false;
constexpr int ID_COLOR_COUNT = 3001;
int colorCount = 6;
int bandCount = 4;
std::vector<cd::Band> bands = cd::evenBands(4);

enum ColorMode { CM_SINGLE = 0, CM_AUTO = 1, CM_PAUSE = 2 };

struct LayerUi {
    bool checked = true;
    int size = -1;  // per-layer marker size override in Strawpage units, -1 = global
};

struct Result {
    uint64_t gen = 0;
    std::shared_ptr<cd::LayerSet> set;
    std::vector<uint32_t> pixels;
    int areaW = 0, areaH = 0;
    std::string error;
    bool preserveUi = false;
};

struct Job {
    uint64_t gen = 0;
    std::shared_ptr<const cd::RgbImage> image;
    int w = 0, h = 0;
    cd::LayerOptions opt;
    std::vector<int> order;       // list order (indices into set)
    std::vector<char> checked;
    int previewOnly = -1;         // layer index to show alone, or -1
    bool realColors = true;
    bool reuseSet = false;        // only re-render preview
    std::shared_ptr<cd::LayerSet> existing;
    std::vector<int> overrides;
    bool fillBackground = false;
};

struct LoadResult {
    uint64_t id = 0;
    fs::path path;
    std::shared_ptr<const cd::RgbImage> image;
    std::string error;
};

HINSTANCE instance;
HWND mainWnd = nullptr, previewWnd = nullptr, pickerWnd = nullptr, listWnd = nullptr;
std::vector<HWND> controls;
HFONT font = nullptr, bigFont = nullptr, countdownFont = nullptr;
UINT dpi = 96;
int S(int v) { return MulDiv(v, int(dpi), 96); }
HWND ctl(int id) { return GetDlgItem(mainWnd, id); }

std::shared_ptr<const cd::RgbImage> image;
fs::path imagePath;
std::shared_ptr<Result> result;
std::vector<int> listOrder;
std::vector<LayerUi> layerUi;   // indexed by layer index
bool hasA = false, hasB = false;
cd::Point cornerA, cornerB;
bool previewCurrent = false, loading = false, modal = false;
bool busy = false, pendingStart = false;
int pickerCorner = 0;
fs::path iniPath;
bool updatingList = false;

// calibration
ColorSetup setup;
int calibTarget = 0;       // 0 wheel, 1 R, 2 G, 3 B, 4 close, 5 size left, 6 size right
bool guiding = false;
int guideStep = 0;
const wchar_t* calibNames[] = {L"color wheel button", L"R box", L"G box", L"B box", L"close point",
                               L"size slider left end", L"size slider right end"};

std::thread workerThread, drawingThread, watchdogThread;
std::mutex workMutex;
std::condition_variable workCv;
bool workerQuit = false;
std::optional<std::pair<uint64_t, fs::path>> loadJob;
std::optional<Job> job;
std::optional<LoadResult> loadResult;
std::shared_ptr<Result> jobResult;
std::atomic<uint64_t> generation{0};
uint64_t loadSequence = 0;

std::mutex sessionMutex;
std::atomic<bool> drawingActive{false};
std::atomic<bool> drawingDone{false};
std::atomic<bool> watchdogQuit{false};
std::string drawingMessage;
std::wstring layerNotice;   // shown while paused between layers

RECT savedRect{};
WINDOWPLACEMENT savedPlacement{};
bool wasMoved = false, wasMinimized = false;

std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

void text(int id, const std::wstring& s) {
    HWND h = ctl(id);
    if (!h) return;
    int n = GetWindowTextLengthW(h);
    std::wstring old(size_t(n) + 1, L'\0');
    GetWindowTextW(h, old.data(), n + 1);
    old.resize(size_t(n));
    if (old != s) SetWindowTextW(h, s.c_str());
}

void status(const std::wstring& s) { text(ID_STATUS, s); }
bool checked(int id) { return SendMessageW(ctl(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
int slider(int id) { return int(SendMessageW(ctl(id), TBM_GETPOS, 0, 0)); }
int combo(int id) { return int(SendMessageW(ctl(id), CB_GETCURSEL, 0, 0)); }


// Snap a Strawpage marker size to the configured range and step.
int snapSize(int v) {
    int mn = std::min(markerMin, markerMax), mx = std::max(markerMin, markerMax);
    int st = std::max(1, markerStep);
    v = std::clamp(v, mn, mx);
    int k = int(std::lround(double(v - mn) / st));
    int snapped = mn + k * st;
    if (snapped > mx) snapped -= st;
    return std::clamp(snapped, mn, mx);
}

// Position of a size along the calibrated slider track, 0..100.
double sizeTrackPercent(int size) {
    int mn = std::min(markerMin, markerMax), mx = std::max(markerMin, markerMax);
    if (mx <= mn) return 0;
    size = std::clamp(size, mn, mx);
    return 100.0 * double(size - mn) / double(mx - mn);
}

// On-screen brush diameter in screen pixels.
double screenDiameter(int size) { return size / std::max(0.05, canvasScale); }

int autoSpacing() {
    // Use the size that matters most for coverage: fill size when filling, outline size otherwise.
    bool fill = checked(ID_FILL) || checked(ID_BOTH);
    int size = fill ? fillSize : outlineSize;
    return std::clamp(int(std::lround(0.55 * screenDiameter(size))), 1, 100);
}

int effectiveSpacing() {
    if (spacingManual) return std::clamp(slider(ID_SPACING), 1, 100);
    return autoSpacing();
}

int editInt(int id, int def) {
    wchar_t buf[32]{};
    GetWindowTextW(ctl(id), buf, 31);
    wchar_t* end = nullptr;
    long v = wcstol(buf, &end, 10);
    if (end == buf) return def;
    return int(v);
}

double editDouble(int id, double def) {
    wchar_t buf[32]{};
    GetWindowTextW(ctl(id), buf, 31);
    wchar_t* end = nullptr;
    double v = wcstod(buf, &end);
    if (end == buf || !std::isfinite(v)) return def;
    return v;
}

void fillSizeCombo(int id, int selected) {
    SendMessageW(ctl(id), CB_RESETCONTENT, 0, 0);
    int mn = std::min(markerMin, markerMax), mx = std::max(markerMin, markerMax), st = std::max(1, markerStep);
    int sel = 0, idx = 0;
    for (int v = mn; v <= mx; v += st, ++idx) {
        std::wstring t = std::to_wstring(v);
        SendMessageW(ctl(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t.c_str()));
        if (v == selected) sel = idx;
    }
    SendMessageW(ctl(id), CB_SETCURSEL, sel, 0);
}

int comboSize(int id, int def) {
    int i = combo(id);
    if (i < 0) return def;
    int mn = std::min(markerMin, markerMax), st = std::max(1, markerStep);
    return snapSize(mn + i * st);
}

cd::Options strokeOptions() {
    cd::Options o;
    o.mode = checked(ID_FILL) ? cd::Mode::Fill : checked(ID_BOTH) ? cd::Mode::Both : cd::Mode::Outline;
    o.dither = checked(ID_DITHER);
    o.edgeThreshold = std::clamp(slider(ID_EDGE), 1, 255);
    o.fillThreshold = std::clamp(slider(ID_THRESHOLD), 1, 255);
    o.spacing = effectiveSpacing();
    o.speed = cd::Speed(std::clamp(slider(ID_SPEED), 1, cd::kSpeedCount));
    o.autoContrast = false;
    return o;
}

std::vector<int> markerGrid() {
    std::vector<int> grid;
    int lo = std::min(markerMin, markerMax), hi = std::max(markerMin, markerMax);
    int step = std::max(1, markerStep);
    for (int v = lo; v <= hi && grid.size() < 1000; v += step)
        if (v > 0) grid.push_back(v);
    return grid;
}

std::vector<int> uniqueDescending(std::vector<int> v) {
    std::sort(v.begin(), v.end(), std::greater<int>());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

std::vector<int> automaticSizes() {
    auto grid = markerGrid();
    if (grid.empty()) return {};
    int hi = grid.back(), lo = grid.front();
    int mid = grid.front();
    for (int v : grid)
        if (std::abs(v * 2 - hi) < std::abs(mid * 2 - hi)) mid = v;
    return uniqueDescending({hi, mid, lo});
}

std::wstring sizeListText(const std::vector<int>& v, const wchar_t* sep = L"/") {
    std::wstring t;
    for (int x : v) {
        if (!t.empty()) t += sep;
        t += std::to_wstring(x);
    }
    return t;
}

std::vector<int> customSizes() {
    wchar_t b[256]{};
    if (ctl(ID_SIZES_CUSTOM)) GetWindowTextW(ctl(ID_SIZES_CUSTOM), b, 255);
    std::vector<int> v;
    const wchar_t* p = b;
    while (*p) {
        if (*p >= L'0' && *p <= L'9') {
            wchar_t* end = nullptr;
            long n = wcstol(p, &end, 10);
            p = end;
            int snapped = snapSize(int(std::clamp(n, 0L, 1000L)));
            if (snapped > 0) v.push_back(snapped);
        } else ++p;
    }
    return uniqueDescending(v);
}

int sizesMode() {
    if (!ctl(ID_SIZES)) return 0;
    int c = combo(ID_SIZES);
    return c < 0 ? 0 : c;
}

bool sliderAvailable() { return setup.hasSizeL && setup.hasSizeR; }

std::vector<int> selectedAdaptiveSizes() {
    int mode = sizesMode();
    if (mode == 2) return {};
    std::vector<int> v;
    if (mode == 1) {
        v = markerGrid();
        if (v.size() > 16) {
            std::vector<int> reduced;
            for (int i = 0; i < 16; ++i) reduced.push_back(v[size_t(i) * (v.size() - 1) / 15]);
            v.swap(reduced);
        }
        v = uniqueDescending(v);
    } else if (mode == 3) {
        v = customSizes();
    } else v = automaticSizes();
    if (v.empty()) v = automaticSizes();
    return v;
}

bool adaptiveRequested() {
    return sizesMode() != 2 && !(ctl(ID_DITHER) && checked(ID_DITHER)) &&
           !(ctl(ID_OUTLINE) && checked(ID_OUTLINE));
}

bool sizingEnabled() {
    return checked(ID_SIZE_ENABLE) || (sliderAvailable() && sizesMode() != 2);
}

int overlapValue() {
    if (!ctl(ID_OVERLAP)) return -1;
    int i = combo(ID_OVERLAP);
    static const int values[] = {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 20, 30, 40};
    if (i < 0 || i >= int(sizeof(values) / sizeof(values[0]))) return -1;
    return values[i];
}

cd::LayerPlanOptions layerPlanOptions() {
    cd::LayerPlanOptions p;
    p.fillSize = std::max(1, fillSize);
    p.outlineSize = std::max(1, outlineSize);
    p.scale = std::max(0.05, canvasScale);
    p.marker = screenDiameter(p.fillSize);
    p.outlineMarker = screenDiameter(p.outlineSize);
    p.overlap = overlapValue();
    p.manualSpacing = spacingManual;
    if (adaptiveRequested() && sliderAvailable() && sizingEnabled()) p.sizes = selectedAdaptiveSizes();
    return p;
}

int colorMode() {
    return checked(ID_CM_AUTO) ? CM_AUTO : checked(ID_CM_PAUSE) ? CM_PAUSE : CM_SINGLE;
}

cd::Rect selectedRect() {
    return {{std::min(cornerA.x, cornerB.x), std::min(cornerA.y, cornerB.y)},
            {std::max(cornerA.x, cornerB.x), std::max(cornerA.y, cornerB.y)}};
}

bool validRect() {
    if (!hasA || !hasB) return false;
    auto r = selectedRect();
    return r.width() >= 2 && r.height() >= 2 &&
           (long long)r.width() * r.height() <= 16LL * 1024 * 1024;
}

void crashRelease() {
    stopped.store(true);
    INPUT in[3]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = VK_CONTROL;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    in[2].type = INPUT_KEYBOARD;
    in[2].ki.wVk = 'A';
    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(3, in, sizeof(INPUT));
}

LONG WINAPI unhandled(EXCEPTION_POINTERS*) {
    crashRelease();
    return EXCEPTION_EXECUTE_HANDLER;
}

int iniInt(const wchar_t* section, const wchar_t* key, int def) {
    return int(GetPrivateProfileIntW(section, key, def, iniPath.c_str()));
}
void iniPut(const wchar_t* section, const wchar_t* key, int value) {
    auto s = std::to_wstring(value);
    WritePrivateProfileStringW(section, key, s.c_str(), iniPath.c_str());
}

void loadSetup() {
    auto pt = [&](const wchar_t* kx, const wchar_t* ky, bool& has, cd::Point& p) {
        int x = iniInt(L"ColorPicker", kx, INT_MIN), y = iniInt(L"ColorPicker", ky, INT_MIN);
        has = x != INT_MIN && y != INT_MIN;
        if (has) p = {x, y};
    };
    pt(L"WheelX", L"WheelY", setup.hasWheel, setup.wheel);
    pt(L"RX", L"RY", setup.hasR, setup.r);
    pt(L"GX", L"GY", setup.hasG, setup.g);
    pt(L"BX", L"BY", setup.hasB, setup.b);
    pt(L"CloseX", L"CloseY", setup.hasClose, setup.close);
    pt(L"SizeLX", L"SizeLY", setup.hasSizeL, setup.sizeL);
    pt(L"SizeRX", L"SizeRY", setup.hasSizeR, setup.sizeR);
    setup.closeMethod = CloseMethod(std::clamp(iniInt(L"ColorPicker", L"CloseMethod", 0), 0, 2));
    setup.commit = CommitKey(std::clamp(iniInt(L"ColorPicker", L"CommitKey", 0), 0, 1));
    setup.delayMs = std::clamp(iniInt(L"ColorPicker", L"DelayMs", 250), 50, 3000);
    setup.keyMs = std::clamp(iniInt(L"ColorPicker", L"KeyMs", 40), 10, 500);
}

void saveSetup() {
    auto pt = [&](const wchar_t* kx, const wchar_t* ky, bool has, cd::Point p) {
        if (!has) return;
        iniPut(L"ColorPicker", kx, p.x);
        iniPut(L"ColorPicker", ky, p.y);
    };
    pt(L"WheelX", L"WheelY", setup.hasWheel, setup.wheel);
    pt(L"RX", L"RY", setup.hasR, setup.r);
    pt(L"GX", L"GY", setup.hasG, setup.g);
    pt(L"BX", L"BY", setup.hasB, setup.b);
    pt(L"CloseX", L"CloseY", setup.hasClose, setup.close);
    pt(L"SizeLX", L"SizeLY", setup.hasSizeL, setup.sizeL);
    pt(L"SizeRX", L"SizeRY", setup.hasSizeR, setup.sizeR);
    iniPut(L"ColorPicker", L"CloseMethod", int(setup.closeMethod));
    iniPut(L"ColorPicker", L"CommitKey", int(setup.commit));
    iniPut(L"ColorPicker", L"DelayMs", setup.delayMs);
}

void syncColorCount(bool force = false) {
    HWND e = ctl(ID_COLOR_COUNT);
    if (!e) return;
    if (!force && GetFocus() == e) return;
    text(ID_COLOR_COUNT, std::to_wstring(colorCount));
}

int readColorCountEdit() {
    wchar_t b[32]{};
    GetWindowTextW(ctl(ID_COLOR_COUNT), b, 31);
    if (!b[0]) return colorCount;
    wchar_t* end = nullptr;
    if (b[0] < L'0' || b[0] > L'9') {
        if (b[0] == L'-') return 2;
        return colorCount;
    }
    long v = wcstol(b, &end, 10);
    if (end == b) return colorCount;
    return int(std::clamp(v, 2L, 64L));
}

void saveSettings() {
    if (iniPath.empty()) return;
    if (sdtheme::loaded)
        WritePrivateProfileStringW(sdtheme::settingsSection.c_str(), L"DarkMode", sdtheme::dark ? L"1" : L"0", iniPath.c_str());
    auto o = strokeOptions();
    iniPut(L"StrawDrawAuto", L"Mode", int(o.mode));
    iniPut(L"StrawDrawAuto", L"EdgeThreshold", o.edgeThreshold);
    iniPut(L"StrawDrawAuto", L"FillThreshold", o.fillThreshold);
    iniPut(L"StrawDrawAuto", L"BrushSpacing", o.spacing);
    iniPut(L"StrawDrawAuto", L"Dither", o.dither);
    iniPut(L"StrawDrawAuto", L"Speed", int(o.speed));
    if (ctl(ID_COLOR_COUNT)) colorCount = readColorCountEdit();
    iniPut(L"StrawDrawAuto", L"Colors", colorCount);
    iniPut(L"StrawDrawAuto", L"SkipWhite", checked(ID_SKIPWHITE));
    iniPut(L"StrawDrawAuto", L"ColorMode", colorMode());
    iniPut(L"StrawDrawAuto", L"ListOrder", combo(ID_ORDER) == 1);
    iniPut(L"StrawDrawAuto", L"SizeEnable", checked(ID_SIZE_ENABLE));
    iniPut(L"StrawDrawAuto", L"SizeFill", fillSize);
    iniPut(L"StrawDrawAuto", L"SizeOutline", outlineSize);
    iniPut(L"StrawDrawAuto", L"MarkerMin", markerMin);
    iniPut(L"StrawDrawAuto", L"MarkerMax", markerMax);
    iniPut(L"StrawDrawAuto", L"MarkerStep", markerStep);
    iniPut(L"StrawDrawAuto", L"SpacingManual", spacingManual ? 1 : 0);
    if (ctl(ID_OVERLAP) && ctl(ID_SIZES)) {
        iniPut(L"StrawDrawAuto", L"OverlapIndex", std::max(0, combo(ID_OVERLAP)));
        iniPut(L"StrawDrawAuto", L"FillBackground", checked(ID_FILL_BACKGROUND));
        iniPut(L"StrawDrawAuto", L"SizesMode", sizesMode());
        wchar_t custom[256]{};
        GetWindowTextW(ctl(ID_SIZES_CUSTOM), custom, 255);
        WritePrivateProfileStringW(L"StrawDrawAuto", L"CustomSizes", custom, iniPath.c_str());
    }
    {
        wchar_t b[32];
        swprintf(b, 32, L"%.3f", canvasScale);
        WritePrivateProfileStringW(L"StrawDrawAuto", L"CanvasScale", b, iniPath.c_str());
    }
    iniPut(L"StrawDrawAuto", L"LayerBy", layerByBrightness ? 1 : 0);
    iniPut(L"StrawDrawAuto", L"AutoBeforeStart", checked(ID_AUTO_BEFORE));
    iniPut(L"StrawDrawAuto", L"ProbePicker", checked(ID_AUTO_PROBE));
    iniPut(L"Detection", L"Inset", autoInset);
    iniPut(L"StrawDrawAuto", L"BandCount", bandCount);
    {
        std::wstring bs;
        for (size_t i = 0; i < bands.size(); ++i) {
            if (i) bs += L",";
            bs += std::to_wstring(bands[i].from) + L"-" + std::to_wstring(bands[i].to);
        }
        WritePrivateProfileStringW(L"StrawDrawAuto", L"Bands", bs.c_str(), iniPath.c_str());
    }
    setup.closeMethod = CloseMethod(std::clamp(combo(ID_CLOSE), 0, 2));
    setup.commit = CommitKey(std::clamp(combo(ID_COMMIT), 0, 1));
    setup.delayMs = std::clamp(slider(ID_DELAY), 50, 3000);
    saveSetup();
}

std::wstring hexOf(const cd::Layer& l) {
    wchar_t buf[16];
    swprintf(buf, 16, L"#%02X%02X%02X", l.r, l.g, l.b);
    return buf;
}

// Layers to draw, in drawing order.
std::vector<int> drawList() {
    std::vector<int> out;
    if (!result || !result->set) return out;
    const auto& set = *result->set;
    std::vector<int> order = cd::defaultOrder(set);
    for (int i : order)
        if (i >= 0 && i < int(layerUi.size()) && layerUi[i].checked && !set.layers[i].drawing.strokes.empty())
            out.push_back(i);
    return out;
}

int selectedLayer() {
    if (!listWnd) return -1;
    int row = ListView_GetNextItem(listWnd, -1, LVNI_SELECTED);
    if (row < 0 || row >= int(listOrder.size())) return -1;
    return listOrder[row];
}

void updateSetupStatus();
void refreshList();
void submitJob(bool reuse);
void updateControls();

void updateInfo() {
    if (loading) { text(ID_INFO, L"Loading image…"); return; }
    if (!image) { text(ID_INFO, L"No image loaded"); return; }
    if (!previewCurrent) { text(ID_INFO, L"Updating preview…"); return; }
    if (!result || !result->set) { text(ID_INFO, L"Preview unavailable"); return; }
    auto list = drawList();
    size_t strokes = 0;
    std::vector<std::pair<int, size_t>> counts;
    for (int i : list)
        for (const auto& part : result->set->layers[i].fillParts) {
            auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.first == part.size; });
            if (it == counts.end()) counts.push_back({part.size, part.drawing.strokes.size()});
            else it->second += part.drawing.strokes.size();
        }
    for (int i : list) strokes += result->set->layers[i].drawing.strokes.size();
    double ms = cd::layersEstimateMs(*result->set, list, strokeOptions().speed);
    text(ID_INFO, std::to_wstring(list.size()) + (list.size() == 1 ? L" layer, " : L" layers, ") +
                  std::to_wstring(strokes) + (strokes == 1 ? L" stroke" : L" strokes") +
                  L"  ·  about " + wide(duration(ms)));
    if (!counts.empty() && result->set->options.plan.sizes.size() > 0) {
        std::sort(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::wstring detail = L"Fill strokes by size: ";
        for (size_t i = 0; i < counts.size(); ++i) {
            if (i) detail += L",  ";
            detail += std::to_wstring(counts[i].first) + L" → " + std::to_wstring(counts[i].second);
        }
        text(ID_SIZES_LABEL, L"Sizes");
        if (!busy) {
            // Keep the per-size summary available beside the size setting.
            SetWindowTextW(ctl(ID_SIZES_INFO), detail.c_str());
        }
    } else if (ctl(ID_SIZES_INFO)) {
        SetWindowTextW(ctl(ID_SIZES_INFO), adaptiveRequested() && !sliderAvailable()
            ? L"Single size: detect or calibrate the size slider for adaptive fill."
            : L"");
    }
}

void updateControls() {
    if (!mainWnd) return;
    auto o = strokeOptions();
    const wchar_t* speeds[] = {L"Slow", L"Normal", L"Fast", L"Faster", L"Turbo", L"Max"};
    text(ID_EDGE_LABEL, L"Edge detail — threshold " + std::to_wstring(o.edgeThreshold) + L" (lower = more)");
    text(ID_THRESHOLD_LABEL, L"Fill threshold — " + std::to_wstring(o.fillThreshold));
    text(ID_SPACING_LABEL, L"Brush spacing — " + std::to_wstring(o.spacing) + L" px" +
         (spacingManual ? L" (manual)" : L" (auto from marker size)"));
    text(ID_SPEED_LABEL, std::wstring(L"Speed — ") + speeds[int(o.speed) - 1]);
    if (layerByBrightness)
        text(ID_COLORS_LABEL, L"Bands — " + std::to_wstring(bands.size()) + L" (lightest first)");
    else {
        text(ID_COLORS_LABEL, L"Colors — " + std::to_wstring(colorCount));
        syncColorCount();
    }
    text(ID_DELAY_LABEL, L"Picker delay — " + std::to_wstring(slider(ID_DELAY)) + L" ms");
    auto px = [](double v) {
        wchar_t b[32];
        swprintf(b, 32, v < 10 ? L"%.1f" : L"%.0f", v);
        return std::wstring(b);
    };
    text(ID_SIZE_FILL_LABEL, L"Fill size " + std::to_wstring(fillSize) + L" → " + px(screenDiameter(fillSize)) + L" screen px");
    text(ID_SIZE_OUT_LABEL, L"Outline size " + std::to_wstring(outlineSize) + L" → " + px(screenDiameter(outlineSize)) + L" screen px");
    {
        bool fill = checked(ID_FILL) || checked(ID_BOTH);
        int size = fill ? fillSize : outlineSize;
        text(ID_SPACING_INFO, L"size " + std::to_wstring(size) + L" → " + px(screenDiameter(size)) +
             L" screen px, auto " + std::to_wstring(autoSpacing()) + L" px");
    }

    bool idle = !busy && !pendingStart;
    bool edges = o.mode != cd::Mode::Fill;
    bool fills = o.mode != cd::Mode::Outline;
    auto en = [&](int id, bool enabled) {
        HWND h = ctl(id);
        if (h && (IsWindowEnabled(h) != FALSE) != enabled) EnableWindow(h, enabled);
    };
    for (int id : {ID_OPEN, ID_OUTLINE, ID_FILL, ID_BOTH, ID_SPACING, ID_SPEED, ID_COLORS, ID_SKIPWHITE,
                   ID_LAYERS, ID_ALL, ID_NONE, ID_UP, ID_DOWN, ID_PREV_ALL, ID_PREV_ONE, ID_ORDER,
                   ID_CM_SINGLE, ID_CM_AUTO, ID_CM_PAUSE, ID_TL, ID_BR, ID_SETUP_TARGET, ID_SETUP_SET,
                   ID_SETUP_GUIDE, ID_CLOSE, ID_COMMIT, ID_DELAY, ID_TEST, ID_SIZE_ENABLE, ID_SIZE_FILL,
                   ID_SIZE_OUT, ID_LAYER_SIZE, ID_LAYER_SIZE_USE})
        en(id, idle && !pickerWnd);
    en(ID_EDGE, idle && edges && !pickerWnd);
    for (int id : {ID_SOLID, ID_DITHER, ID_THRESHOLD}) en(id, idle && fills && !pickerWnd);
    bool sizeOn = checked(ID_SIZE_ENABLE);
    for (int id : {ID_SIZE_FILL, ID_SIZE_OUT, ID_LAYER_SIZE, ID_LAYER_SIZE_USE, ID_LAYER_SIZE_CLEAR})
        en(id, idle && !pickerWnd && sizeOn);
    en(ID_SPACING, idle && !pickerWnd && spacingManual);
    if (ctl(ID_OVERLAP) && ctl(ID_SIZES)) {
        for (int id : {ID_OVERLAP, ID_FILL_BACKGROUND, ID_SIZES})
            en(id, idle && !pickerWnd && (id == ID_SIZES || fills || (id == ID_FILL_BACKGROUND)));
        en(ID_SIZES_CUSTOM, idle && !pickerWnd && sizesMode() == 3);
        auto plan = layerPlanOptions();
        double base = plan.sizes.empty() ? plan.marker : plan.sizes.back() / plan.scale;
        int ov = plan.overlap < 0 ? std::max(1, int(std::lround(base / 2.0))) : plan.overlap;
        text(ID_OVERLAP_LABEL, L"Overlap " + std::to_wstring(ov) + L" px");
        text(ID_SIZES_LABEL, L"Sizes");
    }
    for (int id : {ID_MIN, ID_MAX, ID_STEP, ID_SCALE, ID_SPACING_MANUAL, ID_LAYERBY}) en(id, idle && !pickerWnd);
    for (int id : {ID_BANDS, ID_BAND_ADD, ID_BAND_REMOVE, ID_BAND_FROM, ID_BAND_TO, ID_BAND_APPLY})
        en(id, idle && !pickerWnd && layerByBrightness);
    en(ID_COLORS, idle && !pickerWnd && !layerByBrightness);
    en(ID_COLOR_COUNT, idle && !pickerWnd && !layerByBrightness);
    en(ID_BAND_ADD, idle && !pickerWnd && layerByBrightness && bands.size() < 8);
    en(ID_BAND_REMOVE, idle && !pickerWnd && layerByBrightness && bands.size() > 2);

    auto list = drawList();
    en(ID_EXPORT, idle && !loading && previewCurrent && result && result->set);
    en(ID_START, idle && !pickerWnd && image && !loading && validRect() && (!previewCurrent || !list.empty()));
    en(ID_PAUSE, busy && !stopped.load());
    en(ID_STOP, (busy && !stopped.load()) || pendingStart || pickerWnd);
    text(ID_PAUSE, (isPaused.load() || waitingForUser.load()) ? L"Resume (P)" : L"Pause (P)");

    std::wstring area;
    auto pt = [](cd::Point p) { return std::to_wstring(p.x) + L"," + std::to_wstring(p.y); };
    if (hasA && hasB) {
        auto r = selectedRect();
        if (validRect())
            area = pt(r.a) + L" → " + pt(r.b) + L" (" + std::to_wstring(r.width()) + L"×" +
                   std::to_wstring(r.height()) + L")";
        else area = L"Invalid area — choose two different corners";
    } else if (hasA) area = L"Top-left " + pt(cornerA) + L" → set bottom-right";
    else if (hasB) area = L"Set top-left → bottom-right " + pt(cornerB);
    else area = L"Hover over the canvas and press F8, then F9";
    text(ID_AREA, area);
    updateInfo();
    updateSetupStatus();
}

void updateSetupStatus() {
    auto mark = [](bool ok) { return ok ? L"✓" : L"—"; };
    std::wstring s = std::wstring(L"Wheel ") + mark(setup.hasWheel) + L"  R " + mark(setup.hasR) +
                     L"  G " + mark(setup.hasG) + L"  B " + mark(setup.hasB) + L"  Close " + mark(setup.hasClose) +
                     L"  Size " + mark(setup.hasSizeL && setup.hasSizeR);
    if (guiding) s = std::wstring(L"Hover the ") + calibNames[guideStep] + L", press F6";
    text(ID_SETUP_STATUS, s);
}

void changed(bool requantize) {
    ++generation;
    previewCurrent = false;
    if (image && !loading) {
        if (requantize) SetTimer(mainWnd, TIMER_DEBOUNCE, 150, nullptr);
        else submitJob(true);
    }
    updateControls();
}

void commitColorCount() {
    if (!ctl(ID_COLOR_COUNT)) return;
    int value = readColorCountEdit();
    if (busy || pendingStart || pickerWnd) value = colorCount;
    bool different = value != colorCount;
    colorCount = value;
    SendMessageW(ctl(ID_COLORS), TBM_SETPOS, TRUE, std::min(colorCount, 16));
    syncColorCount(true);
    if (!iniPath.empty()) iniPut(L"StrawDrawAuto", L"Colors", colorCount);
    if (different) changed(true);
    else updateControls();
}

void submitJob(bool reuse) {
    KillTimer(mainWnd, TIMER_DEBOUNCE);
    if (!image || busy || loading) return;
    Job j;
    j.gen = generation.load();
    j.image = image;
    j.opt.colors = std::clamp(colorCount, 2, 64);
    j.opt.skipWhite = checked(ID_SKIPWHITE);
    j.opt.brightness = layerByBrightness;
    j.opt.bands = bands;
    j.opt.bandCount = bandCount;
    j.opt.stroke = strokeOptions();
    j.opt.plan = layerPlanOptions();
    j.fillBackground = ctl(ID_FILL_BACKGROUND) && checked(ID_FILL_BACKGROUND);
    for (const auto& u : layerUi) j.overrides.push_back(sizingEnabled() ? u.size : -1);
    if (validRect()) {
        auto r = selectedRect();
        j.w = r.width(); j.h = r.height();
    } else {
        double scale = std::min(double(640) / image->w, double(480) / image->h);
        j.w = std::max(1, int(std::lround(image->w * scale)));
        j.h = std::max(1, int(std::lround(image->h * scale)));
    }
    if (reuse && result && result->set && result->areaW == j.w && result->areaH == j.h) {
        j.reuseSet = true;
        j.existing = result->set;
    }
    j.order = listOrder;
    for (auto& u : layerUi) j.checked.push_back(u.checked ? 1 : 0);
    j.previewOnly = checked(ID_PREV_ONE) ? selectedLayer() : -1;
    j.realColors = true;  // the preview always shows the layers in their real colors
    {
        std::lock_guard<std::mutex> lock(workMutex);
        job = std::move(j);
    }
    workCv.notify_one();
}

void workerLoop() {
    while (true) {
        std::optional<std::pair<uint64_t, fs::path>> load;
        std::optional<Job> j;
        {
            std::unique_lock<std::mutex> lock(workMutex);
            workCv.wait(lock, [] { return workerQuit || loadJob || job; });
            if (workerQuit) return;
            if (loadJob) { load = std::move(loadJob); loadJob.reset(); }
            else { j = std::move(job); job.reset(); }
        }
        if (load) {
            LoadResult r;
            r.id = load->first;
            r.path = load->second;
            try { r.image = std::make_shared<cd::RgbImage>(cd::loadColorImage(r.path)); }
            catch (const std::exception& e) { r.error = e.what(); }
            {
                std::lock_guard<std::mutex> lock(workMutex);
                if (workerQuit) return;
                loadResult = std::move(r);
            }
            PostMessageW(mainWnd, WM_WORKER, 0, 0);
            continue;
        }
        if (j->gen != generation.load()) continue;
        auto r = std::make_shared<Result>();
        r->gen = j->gen;
        auto check = [&] { if (j->gen != generation.load()) throw Abort("superseded"); };
        try {
            if (j->reuseSet && j->existing) {
                r->set = j->existing;
            } else {
                r->set = std::make_shared<cd::LayerSet>(cd::splitLayers(*j->image, j->w, j->h, j->opt, check));
            }
            r->areaW = r->set->areaW;
            r->areaH = r->set->areaH;
            bool reused = j->reuseSet && j->existing;
            int backgroundIndex = -1;
            auto ordered = cd::defaultOrder(*r->set);
            if (j->fillBackground) {
                for (int i : ordered) {
                    const auto& l = r->set->layers[i];
                    bool on = reused ? (i < int(j->checked.size()) && j->checked[i]) : l.drawn;
                    if (on && l.pixels > 0) { backgroundIndex = i; break; }
                }
            }
            bool copied = !reused;
            for (int i = 0; i < int(r->set->layers.size()); ++i) {
                int ov = reused && i < int(j->overrides.size()) ? j->overrides[i] : -1;
                bool bg = i == backgroundIndex;
                const auto& current = r->set->layers[i];
                if (current.plannedOverride == ov && current.plannedBackground == bg) continue;
                if (!copied) {
                    r->set = std::make_shared<cd::LayerSet>(*r->set);
                    r->preserveUi = true;
                    copied = true;
                }
                cd::planLayer(*r->set, r->set->layers[i], j->opt, ov, bg, check);
            }
            std::vector<int> show;
            if (j->previewOnly >= 0 && j->previewOnly < int(r->set->layers.size())) {
                show.push_back(j->previewOnly);
            } else {
                for (int i : ordered) {
                    bool on = reused ? (i < int(j->checked.size()) && j->checked[i]) : r->set->layers[i].drawn;
                    if (on) show.push_back(i);
                }
            }
            r->pixels = cd::compositePreview(*r->set, show, j->realColors, j->opt.stroke.spacing);
            check();
        } catch (const std::exception& e) {
            if (j->gen != generation.load()) continue;
            r->error = e.what();
            r->set.reset();
        }
        {
            std::lock_guard<std::mutex> lock(workMutex);
            if (workerQuit) return;
            jobResult = std::move(r);
        }
        PostMessageW(mainWnd, WM_WORKER, 0, 0);
    }
}

void openImage(const fs::path& path) {
    if (busy || pendingStart || pickerWnd) return;
    loading = true;
    ++generation;
    previewCurrent = false;
    KillTimer(mainWnd, TIMER_DEBOUNCE);
    {
        std::lock_guard<std::mutex> lock(workMutex);
        job.reset();
        loadJob = std::make_pair(++loadSequence, path);
    }
    workCv.notify_one();
    text(ID_IMAGE, L"Loading " + path.filename().wstring() + L"…");
    status(L"Loading image…");
    updateControls();
}

void chooseImage() {
    std::vector<wchar_t> buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mainWnd;
    ofn.lpstrFilter = L"All images\0*.png;*.apng;*.jpg;*.jpeg;*.jpe;*.jfif;*.bmp;*.dib;*.gif;*.tif;*.tiff;*.ico;*.cur;*.webp;*.heic;*.heif;*.hif;*.avif;*.avifs;*.jxl;*.jxr;*.wdp;*.hdp;*.dds;*.tga;*.psd;*.pnm;*.ppm;*.pgm;*.pbm;*.hdr;*.pic\0All files\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = DWORD(buf.size());
    ofn.lpstrTitle = L"StrawDraw Auto - open image";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_DONTADDTORECENT;
    modal = true;
    BOOL ok = GetOpenFileNameW(&ofn);
    modal = false;
    if (ok) openImage(fs::path(buf.data()));
}

void exportPreview() {
    if (busy || !previewCurrent || !result || !result->set) return;
    auto p = result;
    std::vector<wchar_t> buf(32768, L'\0');
    std::wstring name = L"StrawDrawAuto-preview.png";
    std::copy(name.begin(), name.end(), buf.begin());
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mainWnd;
    ofn.lpstrFilter = L"PNG image\0*.png\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = DWORD(buf.size());
    ofn.lpstrDefExt = L"png";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_DONTADDTORECENT;
    modal = true;
    BOOL ok = GetSaveFileNameW(&ofn);
    if (ok) {
        try {
            fs::path out(buf.data());
            std::error_code ec;
            if (fs::exists(out, ec) && fs::equivalent(out, imagePath, ec))
                throw std::runtime_error("Choose a different file so the original image is not overwritten.");
            std::vector<uint8_t> rgb(p->pixels.size() * 3);
            for (size_t i = 0; i < p->pixels.size(); ++i) {
                rgb[3 * i] = uint8_t(p->pixels[i] >> 16);
                rgb[3 * i + 1] = uint8_t(p->pixels[i] >> 8);
                rgb[3 * i + 2] = uint8_t(p->pixels[i]);
            }
            // Write through stb via a small helper: reuse savePreview only for grayscale, so encode here.
            extern int cdWritePng(const fs::path&, int, int, const uint8_t*);
            if (!cdWritePng(out, p->areaW, p->areaH, rgb.data()))
                throw std::runtime_error("Could not write the PNG.");
            status(L"Exported " + out.filename().wstring());
        } catch (const std::exception& e) {
            auto msg = wide(e.what());
            MessageBoxW(mainWnd, msg.c_str(), L"StrawDraw Auto", MB_OK | MB_ICONERROR);
        }
    }
    modal = false;
}

void refreshList() {
    if (!listWnd || !result || !result->set) {
        if (listWnd) ListView_DeleteAllItems(listWnd);
        return;
    }
    updatingList = true;
    int sel = selectedLayer();
    ListView_DeleteAllItems(listWnd);
    const auto& set = *result->set;
    for (size_t row = 0; row < listOrder.size(); ++row) {
        int i = listOrder[row];
        const auto& l = set.layers[i];
        LVITEMW it{};
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = int(row);
        std::wstring name = l.background ? L"background" : L"";
        if (l.bandFrom >= 0) name = std::to_wstring(l.bandFrom) + L"–" + std::to_wstring(l.bandTo) + (l.background ? L" bg" : L"");
        it.pszText = name.data();
        it.lParam = i;
        ListView_InsertItem(listWnd, &it);
        std::wstring rgb = std::to_wstring(l.r) + L"," + std::to_wstring(l.g) + L"," + std::to_wstring(l.b);
        ListView_SetItemText(listWnd, int(row), 1, rgb.data());
        std::wstring hex = hexOf(l);
        ListView_SetItemText(listWnd, int(row), 2, hex.data());
        wchar_t pct[16];
        swprintf(pct, 16, L"%.1f%%", l.percent);
        ListView_SetItemText(listWnd, int(row), 3, pct);
        std::wstring strokes = std::to_wstring(l.drawing.strokes.size());
        ListView_SetItemText(listWnd, int(row), 4, strokes.data());
        std::wstring size = layerUi[i].size < 0 ? L"global" : std::to_wstring(layerUi[i].size);
        ListView_SetItemText(listWnd, int(row), 5, size.data());
            std::wstring perSize;
            for (const auto& part : l.fillParts) {
                if (!perSize.empty()) perSize += L", ";
                perSize += std::to_wstring(part.size) + L": " + std::to_wstring(part.drawing.strokes.size());
            }
            ListView_SetItemText(listWnd, int(row), 6, perSize.data());
        ListView_SetCheckState(listWnd, int(row), layerUi[i].checked);
        if (i == sel) ListView_SetItemState(listWnd, int(row), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    updatingList = false;
}
void closePicker() {
    if (pickerWnd) {
        HWND h = pickerWnd;
        pickerWnd = nullptr;
        DestroyWindow(h);
    }
    pickerCorner = 0;
    SetForegroundWindow(mainWnd);
    updateControls();
}

void setCorner(int which, cd::Point p);
LRESULT CALLBACK pickerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        case WM_LBUTTONUP: {
            POINT p{};
            if (GetCursorPos(&p)) {
                int which = pickerCorner;
                closePicker();
                setCorner(which, {int(p.x), int(p.y)});
            }
            return 0;
        }
        case WM_RBUTTONUP:
            closePicker();
            status(L"Corner selection cancelled.");
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r; GetClientRect(h, &r);
            FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            POINT p{}; GetCursorPos(&p);
            HMONITOR mon = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{}; mi.cbSize = sizeof(mi);
            GetMonitorInfoW(mon, &mi);
            RECT box = mi.rcWork;
            MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&box), 2);
            box.top += S(30);
            box.bottom = box.top + S(60);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255,255,255));
            HGDIOBJ old = SelectObject(dc, bigFont);
            const wchar_t* s = pickerCorner == 1 ? L"Click the top-left corner — Esc cancels"
                                                 : L"Click the bottom-right corner — Esc cancels";
            DrawTextW(dc, s, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, old);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void beginPicker(int which) {
    if (busy || pendingStart || pickerWnd) return;
    pickerCorner = which;
    pickerWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW,
        L"StrawDrawPicker", L"StrawDraw - select corner", WS_POPUP,
        GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
        mainWnd, nullptr, instance, nullptr);
    if (!pickerWnd || !SetLayeredWindowAttributes(pickerWnd, 0, 150, LWA_ALPHA)) {
        if (pickerWnd) closePicker();
        status(which == 1 ? L"Hover over the top-left corner and press F8."
                          : L"Hover over the bottom-right corner and press F9.");
        return;
    }
    ShowWindow(pickerWnd, SW_SHOW);
    SetForegroundWindow(pickerWnd);
    SetFocus(pickerWnd);
    updateControls();
}

struct MoveSearch {
    RECT target, window;
    bool found = false;
    int x = 0, y = 0;
};

BOOL CALLBACK findSpace(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
    auto& s = *reinterpret_cast<MoveSearch*>(lp);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return TRUE;
    RECT w = mi.rcWork;
    int width = s.window.right - s.window.left;
    int height = s.window.bottom - s.window.top;
    if (width > w.right - w.left || height > w.bottom - w.top) return TRUE;
    int cx = std::clamp(int(s.window.left), int(w.left), int(w.right) - width);
    int cy = std::clamp(int(s.window.top), int(w.top), int(w.bottom) - height);
    const int gap = 12;
    POINT candidates[] = {
        {s.target.left - width - gap, cy},
        {s.target.right + gap, cy},
        {cx, s.target.top - height - gap},
        {cx, s.target.bottom + gap},
        {w.left, w.top}, {w.right - width, w.top},
        {w.left, w.bottom - height}, {w.right - width, w.bottom - height}
    };
    for (POINT p : candidates) {
        RECT r{p.x, p.y, p.x + width, p.y + height};
        RECT overlap{};
        if (r.left >= w.left && r.top >= w.top && r.right <= w.right && r.bottom <= w.bottom &&
            !IntersectRect(&overlap, &r, &s.target)) {
            s.found = true; s.x = p.x; s.y = p.y;
            return FALSE;
        }
    }
    return TRUE;
}

void clearDrawingArea(cd::Rect area) {
    wasMoved = wasMinimized = false;
    if (IsIconic(mainWnd)) return;
    GetWindowRect(mainWnd, &savedRect);
    int margin = std::max(8, S(8));
    RECT target{area.a.x - margin, area.a.y - margin, area.b.x + 1 + margin, area.b.y + 1 + margin};
    RECT overlap{};
    if (!IntersectRect(&overlap, &savedRect, &target)) return;
    MoveSearch search{target, savedRect};
    if (!IsZoomed(mainWnd)) EnumDisplayMonitors(nullptr, nullptr, findSpace, reinterpret_cast<LPARAM>(&search));
    if (search.found) {
        SetWindowPos(mainWnd, nullptr, search.x, search.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        wasMoved = true;
    } else {
        savedPlacement.length = sizeof(savedPlacement);
        GetWindowPlacement(mainWnd, &savedPlacement);
        ShowWindow(mainWnd, SW_SHOWMINNOACTIVE);
        wasMinimized = true;
    }
}

void restoreWindow() {
    if (wasMoved) {
        SetWindowPos(mainWnd, nullptr, savedRect.left, savedRect.top,
                     savedRect.right - savedRect.left, savedRect.bottom - savedRect.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    } else if (wasMinimized) {
        WINDOWPLACEMENT p = savedPlacement;
        if (p.showCmd == SW_SHOWMINIMIZED || p.showCmd == SW_MINIMIZE || p.showCmd == SW_HIDE)
            p.showCmd = SW_SHOWNOACTIVATE;
        else if (p.showCmd != SW_SHOWMAXIMIZED)
            p.showCmd = SW_SHOWNOACTIVATE;
        SetWindowPlacement(mainWnd, &p);
    }
    wasMoved = wasMinimized = false;
}

#define STBI_WRITE_NO_STDIO_DECLARE
#include "stb_image_write.h"
int cdWritePng(const fs::path& path, int w, int h, const uint8_t* rgb) {
    std::vector<uint8_t> png;
    auto cb = [](void* context, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(context);
        auto* p = static_cast<uint8_t*>(data);
        v->insert(v->end(), p, p + size);
    };
    if (!stbi_write_png_to_func(cb, &png, w, h, 3, rgb, w * 3)) return 0;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f || !f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()))) return 0;
    return 1;
}

// PNG export of the color preview.
int cdWritePng(const fs::path& path, int w, int h, const uint8_t* rgb);

struct LayerPlan {
    int index;
    std::shared_ptr<cd::Drawing> fill;     // fill strokes (or all strokes when not sizing)
    std::shared_ptr<cd::Drawing> outline;  // outline strokes when sizing and mode is Both
    int fillSize = -1;
    int outlineSize = -1;
    std::vector<std::pair<std::shared_ptr<cd::Drawing>, int>> parts;
};

struct Session {
    std::vector<LayerPlan> layers;
    cd::Point origin;
    cd::Rect area;
    cd::Speed speed = cd::Speed::Normal;
    int colorMode = CM_SINGLE;
    ColorSetup setup;
    bool sizeEnabled = false;
    int sizeMismatches = 0;
    cd::LayerSet set;
};
std::shared_ptr<Session> activeSession;

void copyText(const std::wstring& s) {
    if (!OpenClipboard(mainWnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (mem) {
        void* p = GlobalLock(mem);
        memcpy(p, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
        SetClipboardData(CF_UNICODETEXT, mem);
    }
    CloseClipboard();
}

// Wait while paused between layers. F10, P or Resume continues.
void waitBetweenLayers(Input& in, const std::wstring& message) {
    layerNotice = message;
    waitingForUser.store(true);
    resumeRequested.store(false);
    Key f10(VK_F10), p('P');
    try {
        while (true) {
            in.check();
            bool a = f10.pressed(), b = p.pressed();
            if (resumeRequested.exchange(false) || a || b) break;
            Sleep(15);
        }
    } catch (...) {
        waitingForUser.store(false);
        throw;
    }
    waitingForUser.store(false);
}

void runSession(std::shared_ptr<Session> s) {
    Painter painter(s->speed);
    Input in;
    ForegroundGuard fg;
    bool first = true;
    int currentSize = -1;
    size_t n = s->layers.size();
    for (size_t k = 0; k < n; ++k) {
        const LayerPlan& lp = s->layers[k];
        const cd::Layer& layer = s->set.layers[lp.index];
        currentLayer.store(lp.index);
        std::wstring hex = hexOf(layer);
        std::wstring rgb = std::to_wstring(layer.r) + L", " + std::to_wstring(layer.g) + L", " + std::to_wstring(layer.b);

        if (first) {
            // Countdown first so the user can focus the browser.
            painter.draw(cd::Drawing{}, s->origin, true);  // empty drawing: just the countdown
            fg.captureAndFocus({s->area.a.x + 1, s->area.a.y + 1});
        }

        if (s->colorMode == CM_PAUSE && !(first && false)) {
            currentSize = -1;
            if (k > 0 || s->colorMode == CM_PAUSE) {
                copyText(hex);
                waitBetweenLayers(in, L"Layer " + std::to_wstring(k + 1) + L"/" + std::to_wstring(n) + L": set color " +
                                      hex + L" (RGB " + rgb + L"), copied. Press F10 or Resume.");
                fg.captureAndFocus({s->area.a.x + 1, s->area.a.y + 1});
            }
        } else if (s->colorMode == CM_AUTO) {
            bool done = false;
            if (useUiaValues && browserWnd && lastDet.rgbValueSettable && lastDet.wheel.found) {
                in.check();
                if (fg.changed()) throw Abort("The active window changed during the color change. Drawing stopped.");
                ColorPopupScope popupScope(fg);
                done = cda::setRgbValues(browserWnd, lastDet.wheel.box, layer.r, layer.g, layer.b, int(s->setup.closeMethod), s->setup.delayMs);
            }
            if (!done) setSiteColor(in, s->setup, layer.r, layer.g, layer.b, fg);
        }

        auto drawPart = [&](const std::shared_ptr<cd::Drawing>& d, int size) {
            if (!d || d->strokes.empty()) return;
            if (s->sizeEnabled && size >= 0 && size != currentSize) {
                int mismatchesBefore = s->sizeMismatches;

                setSiteSize(in, s->setup, size, fg);
                double actual = 0;
                void* hwnd = fg.root ? static_cast<void*>(fg.root) : static_cast<void*>(browserWnd);
                bool read = cda::getSliderValue(hwnd, actual);
                std::ofstream log(executableDir() / L"StrawDrawAuto-size.txt", std::ios::binary | std::ios::app);
                if (read) {
                    bool mismatch = !std::isfinite(actual) || std::abs(actual - double(size)) > 0.01;
                    if (mismatch) ++s->sizeMismatches;
                    if (log) log << (mismatch ? "MISMATCH: " : "OK: ") << "requested marker size " << size
                                 << ", slider reports " << actual << "\r\n";
                } else if (log) {
                    log << "Sent keyboard input for marker size " << size << "; UIA could not read the slider value\r\n";
                }
                currentSize = s->sizeMismatches == mismatchesBefore ? size : -1;
            }
            painter.draw(*d, s->origin, false);
        };
        if (!lp.parts.empty()) {
            for (const auto& part : lp.parts) drawPart(part.first, part.second);
        } else if (lp.outline) {
            drawPart(lp.fill, lp.fillSize);
            drawPart(lp.outline, lp.outlineSize);
        } else {
            int size = lp.fillSize >= 0 ? lp.fillSize : lp.outlineSize;
            drawPart(lp.fill, size);
        }
        first = false;
    }
    currentLayer.store(-1);
}

void setCorner(int which, cd::Point p);
void closePicker();
void startDrawing();
void stopDrawing();

void finishDrawing(bool forceStop = false);


// ---------------- Auto-detect ----------------
std::thread detectThread;

std::wstring boxText(const cda::Box& b) {
    return L"(" + std::to_wstring(b.l) + L"," + std::to_wstring(b.t) + L")-(" + std::to_wstring(b.r) + L"," + std::to_wstring(b.b) + L")";
}

std::wstring detectionLogNote;

fs::path detectionLogPath() { return executableDir() / L"StrawDrawAuto-detect.txt"; }

std::string detectionUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void updateDetectPanel() {
    if (!ctl(ID_AUTO_PANEL)) return;
    auto line = [&](const wchar_t* name, const cda::Item& it, const std::wstring& extra = L"") {
        std::wstring t = std::wstring(it.found ? L"\u2713 " : L"\u2717 ") + name;
        if (it.found) t += L" " + boxText(it.box);
        if (it.found && !it.confident) t += L" (low confidence)";
        return t + extra + L"\r\n";
    };
    std::wstring t;
    if (!haveDet) t = L"Not detected yet. Click Auto-detect, then click into the Strawpage tab (or press F7 while the browser is focused).";
    else {
        t += line(L"Canvas", lastDet.canvas);
        std::wstring extra;
        if (lastDet.slider.found && lastDet.haveRange) {
            wchar_t b[96];
            swprintf(b, 96, L"  min %g max %g step %g%s", lastDet.rangeMin, lastDet.rangeMax, lastDet.rangeStep,
                     lastDet.haveRange ? L", set with keyboard" : L"");
            extra = b;
        }
        t += line(L"Size slider", lastDet.slider, extra);
        if (lastDet.slider.found && lastDet.rangeFallback && !lastDet.rangeNote.empty())
            t += L"  " + lastDet.rangeNote + L"\r\n";
        t += line(L"Color wheel", lastDet.wheel);
        const wchar_t* names[3] = {L"R box", L"G box", L"B box"};
        for (int k = 0; k < 3; ++k) t += line(names[k], lastDet.rgb[k]);
        if (lastDet.rgb[0].found && lastDet.rgbValueSettable) t += L"R/G/B can be set directly.\r\n";
        if (!lastDet.browser.empty()) t += L"Browser: " + lastDet.browser + L"\r\n";
    }
    if (!t.empty() && t.back() != L'\n') t += L"\r\n";
    if (!detectionLogNote.empty()) t += detectionLogNote + L"\r\n";
    else t += L"Detection log: " + detectionLogPath().wstring() + L"\r\n";
    SetWindowTextW(ctl(ID_AUTO_PANEL), t.c_str());
}

void writeDetectionLog(cda::Detection& d) {
    try {
        fs::path path = detectionLogPath();
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t stamp[64];
        swprintf(stamp, 64, L"%04u-%02u-%02u %02u:%02u:%02u", unsigned(now.wYear), unsigned(now.wMonth),
                 unsigned(now.wDay), unsigned(now.wHour), unsigned(now.wMinute), unsigned(now.wSecond));
        std::vector<std::string> header;
        header.push_back("StrawDraw Auto detection log - " + detectionUtf8(stamp) + " (local time)");
        header.push_back("Status: " + cda::diagClean(detectionUtf8(d.message)));
        header.push_back("Browser: " + cda::diagClean(detectionUtf8(d.browser)));
        if (d.diagHeader.empty()) {
            header.push_back("Chosen canvas: not found");
            header.push_back("Chosen size slider: not found");
            header.push_back("Chosen color wheel: not found");
        } else {
            header.insert(header.end(), d.diagHeader.begin(), d.diagHeader.end());
        }
        if (d.haveRange) {
            char b[160];
            std::snprintf(b, sizeof(b), "Slider range: min %g, max %g, step %g, value %g", d.rangeMin, d.rangeMax,
                          d.rangeStep, d.rangeValue);
            if (d.rangeFallback) header.push_back(std::string(b) + " (fallback: " + cda::diagClean(detectionUtf8(d.rangeNote)) + ")");
            else header.push_back(b);
        }
        const char* rgb[] = {"R", "G", "B"};
        for (int k = 0; k < 3; ++k)
            header.push_back(std::string("Chosen ") + rgb[k] + " box: " +
                             (d.rgb[k].found ? cda::diagBox(d.rgb[k].box) : "not found"));
        std::string data = "\xEF\xBB\xBF" + cda::joinDiagnostics(header, d.diagElements, d.diagTotal);
        if (!d.diagPopup.empty()) {
            if (!data.empty() && data.back() != '\n') data += "\r\n";
            data += "\r\n=== Native color picker popup windows ===\r\n";
            for (const auto& l : d.diagPopup) data += l + "\r\n";
            data += "=== End of native color picker popup windows ===\r\n";
        }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (f) f.write(data.data(), std::streamsize(data.size()));
        f.close();
        if (f) detectionLogNote = L"Detection log: " + path.wstring();
        else detectionLogNote = L"Could not write detection log: " + path.wstring();
    } catch (const std::exception& e) {
        detectionLogNote = L"Could not write detection log.";
        (void)e;
    }
    // Keep only the detection results in memory afterwards.
    std::vector<std::string>().swap(d.diagElements);
    std::vector<std::string>().swap(d.diagPopup);
}

void saveDetection() {
    if (iniPath.empty() || !haveDet) return;
    auto putBox = [&](const wchar_t* key, const cda::Item& it) {
        std::wstring v = it.found ? std::to_wstring(it.box.l) + L"," + std::to_wstring(it.box.t) + L"," +
                                    std::to_wstring(it.box.r) + L"," + std::to_wstring(it.box.b) : L"";
        WritePrivateProfileStringW(L"Detection", key, v.c_str(), iniPath.c_str());
    };
    putBox(L"Canvas", lastDet.canvas);
    putBox(L"Slider", lastDet.slider);
    putBox(L"Wheel", lastDet.wheel);
    putBox(L"R", lastDet.rgb[0]);
    putBox(L"G", lastDet.rgb[1]);
    putBox(L"B", lastDet.rgb[2]);
    iniPut(L"Detection", L"WindowL", lastDet.windowRect.l);
    iniPut(L"Detection", L"WindowT", lastDet.windowRect.t);
    iniPut(L"Detection", L"WindowR", lastDet.windowRect.r);
    iniPut(L"Detection", L"WindowB", lastDet.windowRect.b);
    iniPut(L"Detection", L"Inset", autoInset);
}

void loadDetection() {
    auto getBox = [&](const wchar_t* key, cda::Item& it) {
        wchar_t b[128]{};
        GetPrivateProfileStringW(L"Detection", key, L"", b, 127, iniPath.c_str());
        int l, t, r, bt;
        if (swscanf(b, L"%d,%d,%d,%d", &l, &t, &r, &bt) == 4) { it.found = true; it.box = {l, t, r, bt}; }
    };
    autoInset = std::clamp(iniInt(L"Detection", L"Inset", 4), 0, 200);
    getBox(L"Canvas", lastDet.canvas);
    getBox(L"Slider", lastDet.slider);
    getBox(L"Wheel", lastDet.wheel);
    getBox(L"R", lastDet.rgb[0]);
    getBox(L"G", lastDet.rgb[1]);
    getBox(L"B", lastDet.rgb[2]);
    lastDet.windowRect = {iniInt(L"Detection", L"WindowL", 0), iniInt(L"Detection", L"WindowT", 0),
                          iniInt(L"Detection", L"WindowR", 0), iniInt(L"Detection", L"WindowB", 0)};
    haveDet = lastDet.canvas.found || lastDet.slider.found || lastDet.wheel.found;
    // The browser window handle is not persisted; re-validation needs a fresh detection.
}

// Applies detection results to the drawing area, calibration and marker range.
// Runs on the UI thread before writing the log and applying the detection.
void resolveDetectionRange(cda::Detection& d) {
    if (!d.slider.found) return;
    if (d.haveRange && cda::validSliderRange(d.rangeMin, d.rangeMax, d.rangeStep)) return;
    int mn = 2, mx = 12, st = 2;
    d.rangeFallback = true;
    d.rangeNote = L"Browser did not report a valid slider range; using Strawpage defaults (2/12/2).";
    bool found = false;
    if (!iniPath.empty()) {
        int a = iniInt(L"StrawDrawAuto", L"MarkerMin", INT_MIN);
        int b = iniInt(L"StrawDrawAuto", L"MarkerMax", INT_MIN);
        int c = iniInt(L"StrawDrawAuto", L"MarkerStep", INT_MIN);
        if (a >= 0 && b <= 1000 && cda::validSliderRange(a, b, c)) {
            mn = a; mx = b; st = c;
            d.rangeNote = L"Browser did not report a valid slider range; using your saved values.";
            found = true;
        }
    }
    if (cda::validSliderRange(markerMin, markerMax, markerStep)) {
        if (!found || mn != markerMin || mx != markerMax || st != markerStep) {
            if (!(markerMin == 2 && markerMax == 12 && markerStep == 2) || found) {
                mn = markerMin; mx = markerMax; st = markerStep;
                d.rangeNote = L"Browser did not report a valid slider range; using your current marker settings.";
            }
        }
    }
    d.haveRange = true;
    d.rangeMin = mn; d.rangeMax = mx; d.rangeStep = st;
}

void applyDetection(const cda::Detection& d) {
    if (d.canvas.found) {
        cda::Box b = cda::insetBox(d.canvas.box, autoInset);
        cornerA = {b.l, b.t};
        cornerB = {b.r, b.b};
        hasA = hasB = true;
    }
    if (d.slider.found) {
        int lx, rx, y;
        cda::sliderTrackEnds(d.slider.box, lx, rx, y);
        setup.sizeL = {lx, y};
        setup.sizeR = {rx, y};
        setup.hasSizeL = setup.hasSizeR = true;
        if (d.haveRange && cda::validSliderRange(d.rangeMin, d.rangeMax, d.rangeStep)) {
            markerMin = int(std::lround(d.rangeMin));
            markerMax = int(std::lround(d.rangeMax));
            markerStep = cda::stepFromSmallChange(d.rangeStep);
            SetDlgItemInt(mainWnd, ID_MIN, markerMin, FALSE);
            SetDlgItemInt(mainWnd, ID_MAX, markerMax, FALSE);
            SetDlgItemInt(mainWnd, ID_STEP, markerStep, FALSE);
            fillSize = snapSize(fillSize);
            outlineSize = snapSize(outlineSize);
            layerSizeChoice = snapSize(layerSizeChoice);
            for (auto& u : layerUi) if (u.size >= 0) u.size = snapSize(u.size);
            fillSizeCombo(ID_SIZE_FILL, fillSize);
            fillSizeCombo(ID_SIZE_OUT, outlineSize);
            fillSizeCombo(ID_LAYER_SIZE, layerSizeChoice);
        }
    }
    if (ctl(ID_SIZES)) {
        std::wstring autoLabel = L"Auto (" + sizeListText(automaticSizes()) + L")";
        int selected = combo(ID_SIZES);
        SendMessageW(ctl(ID_SIZES), CB_DELETESTRING, 0, 0);
        SendMessageW(ctl(ID_SIZES), CB_INSERTSTRING, 0, reinterpret_cast<LPARAM>(autoLabel.c_str()));
        SendMessageW(ctl(ID_SIZES), CB_SETCURSEL, selected < 0 ? 0 : selected, 0);
    }
    if (d.wheel.found) { setup.wheel = {d.wheel.box.cx(), d.wheel.box.cy()}; setup.hasWheel = true; }
    cd::Point* pts[3] = {&setup.r, &setup.g, &setup.b};
    bool* hs[3] = {&setup.hasR, &setup.hasG, &setup.hasB};
    for (int k = 0; k < 3; ++k)
        if (d.rgb[k].found) { *pts[k] = {d.rgb[k].box.cx(), d.rgb[k].box.cy()}; *hs[k] = true; }
    saveSetup();
}

struct DetectRequest {
    HWND target = nullptr;
    bool probe = true;
    int closeMethod = 0;
    int delayMs = 250;
    bool countdown = true;
};

void runDetectionThread(DetectRequest req) {
    auto* result = new cda::Detection();
    HWND target = req.target;
    if (!target && req.countdown) {
        for (int i = 3; i >= 1; --i) {
            countdown.store(i);
            PostMessageW(mainWnd, WM_WORKER, 0, 0);
            for (int k = 0; k < 20; ++k) {
                Sleep(50);
                if (stopped.load()) break;
            }
            if (stopped.load()) break;
        }
        countdown.store(0);
    }
    if (!target) {
        HWND fg = GetForegroundWindow();
        target = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
    }
    if (stopped.load()) {
        result->message = L"Detection cancelled.";
    } else if (!target || target == mainWnd) {
        result->message = L"No browser window was focused. Click Auto-detect, then click into the Strawpage tab during the countdown.";
    } else {
        *result = cda::detect(target, req.probe, req.closeMethod, req.delayMs);
    }
    detecting.store(false);
    PostMessageW(mainWnd, WM_DETECT_DONE, 0, reinterpret_cast<LPARAM>(result));
}

// target = nullptr: countdown, then use the foreground window. Otherwise use target directly.
void beginDetection(HWND target, bool thenStart) {
    if (detecting.load() || busy || modal || pickerWnd) return;
    if (detectThread.joinable()) detectThread.join();
    detecting.store(true);
    detectThenStart = thenStart;
    stopped.store(false);
    DetectRequest req;
    req.target = target;
    req.probe = checked(ID_AUTO_PROBE);
    req.closeMethod = int(setup.closeMethod);
    req.delayMs = setup.delayMs;
    req.countdown = target == nullptr;
    status(target ? L"Detecting the Strawpage controls..." : L"Click into the Strawpage tab, detecting in 3...");
    updateControls();
    detectThread = std::thread(runDetectionThread, req);
}

// ---- overlay that outlines detected items ----
HWND overlayWnd = nullptr;
std::vector<std::pair<RECT, COLORREF>> overlayRects;

LRESULT CALLBACK overlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH key = CreateSolidBrush(RGB(255, 0, 255));
        FillRect(dc, &rc, key);
        DeleteObject(key);
        for (auto& r : overlayRects) {
            HBRUSH b = CreateSolidBrush(r.second);
            for (int i = 0; i < 3; ++i) {
                RECT q{r.first.left + i, r.first.top + i, r.first.right - i, r.first.bottom - i};
                FrameRect(dc, &q, b);
            }
            DeleteObject(b);
        }
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_TIMER) { DestroyWindow(h); return 0; }
    if (msg == WM_DESTROY) { overlayWnd = nullptr; return 0; }
    return DefWindowProcW(h, msg, wp, lp);
}

void showOverlay() {
    if (!haveDet) { status(L"Nothing detected yet."); return; }
    if (overlayWnd) DestroyWindow(overlayWnd);
    overlayRects.clear();
    auto addRect = [&](const cda::Item& it, COLORREF c) {
        if (it.found) overlayRects.push_back({RECT{it.box.l, it.box.t, it.box.r, it.box.b}, c});
    };
    if (lastDet.canvas.found) {
        cda::Item inset = lastDet.canvas;
        inset.box = cda::insetBox(lastDet.canvas.box, autoInset);
        addRect(inset, RGB(255, 40, 40));
    }
    addRect(lastDet.slider, RGB(40, 120, 255));
    addRect(lastDet.wheel, RGB(255, 160, 0));
    for (int k = 0; k < 3; ++k) addRect(lastDet.rgb[k], RGB(0, 180, 60));
    if (overlayRects.empty()) { status(L"Nothing detected to show."); return; }
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = overlayProc;
        wc.hInstance = instance;
        wc.lpszClassName = L"StrawDrawAutoOverlay";
        RegisterClassW(&wc);
        registered = true;
    }
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    overlayWnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"StrawDrawAutoOverlay", L"", WS_POPUP, vx, vy, vw, vh, nullptr, nullptr, instance, nullptr);
    if (!overlayWnd) return;
    SetLayeredWindowAttributes(overlayWnd, RGB(255, 0, 255), 0, LWA_COLORKEY);
    ShowWindow(overlayWnd, SW_SHOWNOACTIVATE);
    SetTimer(overlayWnd, 1, 2500, nullptr);
}

bool skipAutoOnce = false;

void startDrawing() {
    if (busy || modal || pickerWnd || detecting.load()) return;
    if (!skipAutoOnce && checked(ID_AUTO_BEFORE) && image && !loading) {
        // Detect again right before drawing so the positions are fresh.
        beginDetection(browserWnd && IsWindow(browserWnd) ? browserWnd : nullptr, true);
        return;
    }
    if (!skipAutoOnce && haveDet && browserWnd && IsWindow(browserWnd)) {
        cda::Box now;
        if (cda::windowRect(browserWnd, now) &&
            (now.l != lastDet.windowRect.l || now.t != lastDet.windowRect.t || now.r != lastDet.windowRect.r || now.b != lastDet.windowRect.b)) {
            beginDetection(browserWnd, true);
            return;
        }
    }
    if (!skipAutoOnce && haveDet && !browserWnd) {
        status(L"Note: the saved detection is from an earlier session. Run Auto-detect again if the browser moved.");
    }
    skipAutoOnce = false;
    if (!image || loading) { status(L"Open an image first."); return; }
    if (!validRect()) { status(L"Set the drawing area with F8 and F9 first."); return; }
    if (!previewCurrent) {
        pendingStart = true;
        status(L"Preparing preview…");
        submitJob(result && result->set);
        updateControls();
        return;
    }
    pendingStart = false;
    auto list = drawList();
    if (list.empty()) { status(L"No checked layers have strokes."); updateControls(); return; }
    int cm = colorMode();
    if (cm == CM_AUTO && !setup.complete()) {
        status(L"Set the color picker positions first (Color picker setup).");
        updateControls();
        return;
    }
    bool sizeOn = sizingEnabled();
    if (sizeOn && !(setup.hasSizeL && setup.hasSizeR)) {
        status(L"Set both ends of the marker size slider first.");
        updateControls();
        return;
    }
    saveSettings();

    auto s = std::make_shared<Session>();
    s->set = *result->set;
    s->area = selectedRect();
    s->origin = s->area.a;
    s->speed = strokeOptions().speed;
    s->colorMode = cm;
    s->setup = setup;
    s->setup.markerMin = markerMin;
    s->setup.markerMax = markerMax;
    s->setup.markerStep = markerStep;
    s->sizeEnabled = sizeOn;
    if (sizeOn) {
        std::ofstream log(executableDir() / L"StrawDrawAuto-size.txt", std::ios::binary | std::ios::trunc);
        if (log) log << "Marker size changes (keyboard: Home, then Right)\r\n";
    }
    auto mode = strokeOptions().mode;
    for (int i : list) {
        LayerPlan lp;
        lp.index = i;
        const auto& layer = s->set.layers[i];
        int override = layerUi[i].size;
        int fillSizeL = override >= 0 ? override : fillSize;
        int outSizeL = override >= 0 ? override : outlineSize;
        if (!layer.fillParts.empty() || !layer.outlinePart.drawing.strokes.empty()) {
            for (const auto& fillPart : layer.fillParts)
                lp.parts.push_back({std::make_shared<cd::Drawing>(fillPart.drawing), fillPart.size});
            if (!layer.outlinePart.drawing.strokes.empty())
                lp.parts.push_back({std::make_shared<cd::Drawing>(layer.outlinePart.drawing), layer.outlinePart.size});
        } else {
            lp.fill = std::make_shared<cd::Drawing>(layer.drawing);
            if (mode == cd::Mode::Outline) lp.outlineSize = outSizeL;
            else lp.fillSize = fillSizeL;
        }
        s->layers.push_back(std::move(lp));
    }

    {
        std::lock_guard<std::mutex> lock(sessionMutex);
        std::lock_guard<std::mutex> input(inputMutex);
        stopped.store(false);
        pauseRequested.store(false);
        isPaused.store(false);
        resumeRequested.store(false);
        waitingForUser.store(false);
        countdown.store(3);
        progressValue.store(0);
        drawingDone.store(false);
        drawingActive.store(true);
        if (down(VK_ESCAPE)) stopped.store(true);
    }
    activeSession = s;
    busy = true;
    drawingMessage.clear();
    SendMessageW(ctl(ID_PROGRESS), PBM_SETPOS, 0, 0);
    updateControls();
    clearDrawingArea(s->area);
    try {
        drawingThread = std::thread([s] {
            try {
                runSession(s);
                drawingMessage = "Done.";
            } catch (const Abort& e) {
                drawingMessage = e.what();
            } catch (const std::exception& e) {
                drawingMessage = std::string("Error: ") + e.what();
            } catch (...) {
                drawingMessage = "Error: drawing stopped unexpectedly.";
            }
            releaseMouse();
            Input::releaseHeldKeys();
            ignoreEscape.store(false);
            waitingForUser.store(false);
            {
                std::lock_guard<std::mutex> lock(sessionMutex);
                drawingActive.store(false);
            }
            drawingDone.store(true);
        });
    } catch (const std::exception& e) {
        drawingMessage = std::string("Error: ") + e.what();
        finishDrawing(true);
    }
}

void restoreWindow();

void finishDrawing(bool forceStop) {
    if (!busy) return;
    if (forceStop) requestStop();
    if (drawingThread.joinable()) drawingThread.join();
    {
        std::lock_guard<std::mutex> lock(sessionMutex);
        drawingActive.store(false);
    }
    busy = false;
    drawingDone.store(false);
    countdown.store(0);
    isPaused.store(false);
    pauseRequested.store(false);
    waitingForUser.store(false);
    currentLayer.store(-1);
    restoreWindow();
    SetWindowTextW(mainWnd, L"StrawDraw Auto");
    if (activeSession && activeSession->sizeMismatches) {
        drawingMessage += " Warning: the marker size slider did not report the requested size " +
                          std::to_string(activeSession->sizeMismatches) + " time(s). See " ;
        drawingMessage += "StrawDrawAuto-size.txt";
    }
    activeSession.reset();
    status(wide(drawingMessage));
    InvalidateRect(previewWnd, nullptr, FALSE);
    updateControls();
}

void stopDrawing() {
    if (pickerWnd) {
        closePicker();
        status(L"Corner selection cancelled.");
        return;
    }
    if (guiding) {
        guiding = false;
        status(L"Setup cancelled.");
        updateControls();
        return;
    }
    if (pendingStart) {
        pendingStart = false;
        status(L"Stopped.");
    }
    if (busy) {
        requestStop();
        status(L"Stopping…");
    }
    updateControls();
}

void refreshDrawing() {
    if (!busy) return;
    if (drawingDone.load()) {
        finishDrawing(false);
        return;
    }
    int c = countdown.load();
    int progress = progressValue.load();
    std::wstring title, state;
    if (stopped.load()) {
        title = L"StrawDraw Auto - stopping";
        state = L"Stopping…";
    } else if (waitingForUser.load()) {
        title = L"StrawDraw Auto - waiting for F10";
        state = layerNotice;
    } else if (isPaused.load()) {
        title = L"StrawDraw Auto - paused";
        state = L"Paused — press P to resume or Esc to stop";
    } else if (c > 0) {
        title = L"StrawDraw Auto - starting in " + std::to_wstring(c);
        state = L"Starting in " + std::to_wstring(c) + L"… take your hand off the mouse";
    } else {
        std::wstring eta = wide(duration(etaMs.load()));
        std::wstring percent = std::to_wstring(progress / 10);
        title = L"StrawDraw Auto - " + percent + L"% - ETA " + eta;
        state = L"Drawing " + percent + L"%  ·  " + eta + L" remaining";
    }
    wchar_t old[256]{};
    GetWindowTextW(mainWnd, old, 256);
    if (title != old) {
        SetWindowTextW(mainWnd, title.c_str());
        InvalidateRect(previewWnd, nullptr, FALSE);
    }
    status(state);
    SendMessageW(ctl(ID_PROGRESS), PBM_SETPOS, WPARAM(progress), 0);
    updateControls();
}

void receiveWorker() {
    std::optional<LoadResult> loaded;
    std::shared_ptr<Result> res;
    {
        std::lock_guard<std::mutex> lock(workMutex);
        loaded = std::move(loadResult); loadResult.reset();
        res = std::move(jobResult); jobResult.reset();
    }
    if (loaded && loaded->id == loadSequence) {
        loading = false;
        if (loaded->image) {
            image = loaded->image;
            imagePath = loaded->path;
            result.reset();
            listOrder.clear();
            layerUi.clear();
            status(L"Adjust the settings, then set the drawing area.");
        }
        if (image) {
            text(ID_IMAGE, imagePath.filename().wstring() + L" (" + std::to_wstring(image->w) + L" × " +
                           std::to_wstring(image->h) + L")");
            ++generation;
            previewCurrent = false;
            submitJob(false);
        } else {
            text(ID_IMAGE, L"Or drop an image onto this window");
            status(L"Could not open the image.");
        }
        refreshList();
        updateControls();
        if (!loaded->error.empty()) {
            modal = true;
            auto msg = wide(loaded->error);
            MessageBoxW(mainWnd, msg.c_str(), L"StrawDraw Auto - could not open image", MB_OK | MB_ICONERROR);
            modal = false;
        }
    }
    if (res && res->gen == generation.load() && !loading) {
        previewCurrent = true;
        if (res->set) {
            bool fresh = !res->preserveUi && (!result || !result->set || result->set != res->set);
            result = res;
            if (fresh) {
                listOrder.resize(res->set->layers.size());
                for (size_t i = 0; i < listOrder.size(); ++i) listOrder[i] = int(i);
                layerUi.assign(res->set->layers.size(), LayerUi{});
                for (size_t i = 0; i < layerUi.size(); ++i) layerUi[i].checked = res->set->layers[i].drawn;
            }
            refreshList();
        } else {
            status(L"Preview error: " + wide(res->error));
        }
        InvalidateRect(previewWnd, nullptr, FALSE);
        updateControls();
        if (pendingStart) {
            pendingStart = false;
            if (!modal) startDrawing();
            updateControls();
        }
    }
}

void setCorner(int which, cd::Point p) {
    if (which == 1) { cornerA = p; hasA = true; }
    else { cornerB = p; hasB = true; }
    changed(true);
    if (validRect()) status(L"Drawing area set. Press F10 to start.");
    else if (hasA && hasB) status(L"Choose an area at least 2 × 2 pixels and at most 16 megapixels.");
    else status(which == 1 ? L"Top-left set. Press F9 at the bottom-right." : L"Bottom-right set. Press F8 at the top-left.");
}

void recordCalibration(cd::Point p) {
    int t = guiding ? guideStep : calibTarget;
    switch (t) {
        case 0: setup.wheel = p; setup.hasWheel = true; break;
        case 1: setup.r = p; setup.hasR = true; break;
        case 2: setup.g = p; setup.hasG = true; break;
        case 3: setup.b = p; setup.hasB = true; break;
        case 4: setup.close = p; setup.hasClose = true; break;
        case 5: setup.sizeL = p; setup.hasSizeL = true; break;
        case 6: setup.sizeR = p; setup.hasSizeR = true; break;
    }
    saveSetup();
    if ((t == 5 || t == 6) && sliderAvailable()) changed(true);
    if (guiding) {
        ++guideStep;
        if (guideStep == 4 && setup.closeMethod != CloseMethod::ClickPoint) guideStep = 5;
        if (guideStep > 6) {
            guiding = false;
            status(L"Color picker setup finished.");
        }
    } else {
        calibTarget = std::min(6, calibTarget + 1);
        SendMessageW(ctl(ID_SETUP_TARGET), CB_SETCURSEL, calibTarget, 0);
        status(std::wstring(L"Saved the ") + calibNames[t] + L".");
    }
    updateControls();
}

void startTest() {
    if (busy || !setup.complete()) {
        status(L"Set the color wheel and R, G, B positions first.");
        return;
    }
    // Reuse the drawing thread machinery with a tiny session that only sets a color.
    auto cs = setup;
    {
        std::lock_guard<std::mutex> lock(sessionMutex);
        std::lock_guard<std::mutex> input(inputMutex);
        stopped.store(false);
        drawingDone.store(false);
        drawingActive.store(true);
    }
    busy = true;
    updateControls();
    drawingThread = std::thread([cs] {
        try {
            Input in;
            ForegroundGuard fg;
            // Give the user a moment to focus the browser if needed; use the window under the wheel.
            for (int i = 3; i >= 1; --i) { countdown.store(i); in.wait(1000); }
            countdown.store(0);
            fg.captureAndFocus(cs.wheel);
            setSiteColor(in, cs, 255, 0, 0, fg);
            drawingMessage = "Test finished: the color should now be red (255, 0, 0).";
        } catch (const std::exception& e) {
            drawingMessage = e.what();
        }
        releaseMouse();
        Input::releaseHeldKeys();
        ignoreEscape.store(false);
        {
            std::lock_guard<std::mutex> lock(sessionMutex);
            drawingActive.store(false);
        }
        drawingDone.store(true);
    });
}
LRESULT CALLBACK previewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_DROPFILES:
            return SendMessageW(mainWnd, WM_DROPFILES, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r; GetClientRect(h, &r);
            int w = std::max(1, int(r.right)), height = std::max(1, int(r.bottom));
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, w, height);
            HGDIOBJ oldBmp = SelectObject(mem, bmp);
            HBRUSH bg = CreateSolidBrush(sdtheme::previewBackground());
            FillRect(mem, &r, bg);
            DeleteObject(bg);
            SetBkMode(mem, TRANSPARENT);

            if (result && result->set && !result->pixels.empty()) {
                struct { int areaW, areaH; } d{result->areaW, result->areaH};
                int pad = S(12);
                int aw = std::max(1, w - 2 * pad), ah = std::max(1, height - 2 * pad);
                double scale = std::min(double(aw) / d.areaW, double(ah) / d.areaH);
                int dw = std::max(1, int(std::lround(d.areaW * scale)));
                int dh = std::max(1, int(std::lround(d.areaH * scale)));
                int x = (w - dw) / 2, y = (height - dh) / 2;
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = d.areaW;
                bi.bmiHeader.biHeight = -d.areaH;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                SetStretchBltMode(mem, HALFTONE);
                SetBrushOrgEx(mem, 0, 0, nullptr);
                StretchDIBits(mem, x, y, dw, dh, 0, 0, d.areaW, d.areaH,
                              result->pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
                RECT border{x - 1, y - 1, x + dw + 1, y + dh + 1};
                HBRUSH line = CreateSolidBrush(sdtheme::previewBorder());
                FrameRect(mem, &border, line);
                DeleteObject(line);
            } else {
                RECT inner{S(1), S(1), w - S(1), height - S(1)};
                FillRect(mem, &inner, sdtheme::dark ? sdtheme::panelBrush() : static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
                RECT box{S(20), height / 2 - S(40), w - S(20), height / 2 + S(40)};
                SetTextColor(mem, sdtheme::dark ? sdtheme::kText : RGB(100, 104, 110));
                HGDIOBJ old = SelectObject(mem, font);
                const wchar_t* s = loading ? L"Loading image…" :
                    image ? L"Preparing preview…" :
                    L"Open an image or drop one here to see a preview";
                DrawTextW(mem, s, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(mem, old);
            }

            if (busy && (countdown.load() > 0 || isPaused.load())) {
                int bw = std::min(w - S(20), S(220));
                int bh = S(160);
                RECT box{(w - bw) / 2, (height - bh) / 2, (w + bw) / 2, (height + bh) / 2};
                HBRUSH dark = CreateSolidBrush(RGB(35, 38, 43));
                FillRect(mem, &box, dark);
                DeleteObject(dark);
                SetTextColor(mem, RGB(255,255,255));
                bool paused = isPaused.load();
                std::wstring s = paused ? L"Paused" : std::to_wstring(countdown.load());
                HGDIOBJ old = SelectObject(mem, paused ? bigFont : countdownFont);
                DrawTextW(mem, s.c_str(), -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(mem, old);
            }
            if (sdtheme::dark) sdtheme::drawPreviewFrame(mem, r);
            BitBlt(dc, 0, 0, w, height, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}


LRESULT CALLBACK childProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_DROPFILES) return SendMessageW(mainWnd, WM_DROPFILES, wp, lp);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, childProc, 1);
    return DefSubclassProc(h, msg, wp, lp);
}

HWND add(const wchar_t* cls, const wchar_t* label, DWORD style, int id) {
    HWND h = CreateWindowExW(0, cls, label, WS_CHILD | WS_VISIBLE | style,
        0, 0, 10, 10, mainWnd, reinterpret_cast<HMENU>(INT_PTR(id)), instance, nullptr);
    if (!h) throw std::runtime_error("Could not create a window control.");
    controls.push_back(h);
    DragAcceptFiles(h, TRUE);
    SetWindowSubclass(h, childProc, 1, 0);
    return h;
}

void createFonts() {
    HFONT oldFont = font, oldBig = bigFont, oldCount = countdownFont;
    auto make = [](int size, int weight) {
        return CreateFontW(-S(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    font = make(13, FW_NORMAL);
    bigFont = make(19, FW_SEMIBOLD);
    countdownFont = make(88, FW_SEMIBOLD);
    for (HWND h : controls)
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(h == ctl(ID_START) ? bigFont : font), TRUE);
    if (listWnd) SendMessageW(listWnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (oldFont) DeleteObject(oldFont);
    if (oldBig) DeleteObject(oldBig);
    if (oldCount) DeleteObject(oldCount);
}

constexpr int MID_W = 320;
constexpr int RIGHT_W = 380;
constexpr int CLIENT_W = 1320;
constexpr int CLIENT_H = 1104;

void layout() {
    if (!mainWnd || !previewWnd) return;
    RECT r; GetClientRect(mainWnd, &r);
    int m = S(10);
    int midW = S(MID_W), rightW = S(RIGHT_W);
    int rightX = r.right - m - rightW;
    int midX = rightX - m - midW;
    MoveWindow(previewWnd, m, m, std::max(1, midX - 2 * m), std::max(1, int(r.bottom) - 2 * m), TRUE);

    auto put = [&](int id, int x, int y, int w, int h) {
        MoveWindow(ctl(id), S(x) + x * 0, y, S(w), S(h), TRUE);
        (void)x;
    };
    (void)put;
    auto P = [&](int id, int base, int dx, int y, int w, int h) {
        MoveWindow(ctl(id), base + S(dx), S(y), S(w), S(h), TRUE);
    };

    // Middle column
    int x = midX, y = 10;
    P(sdtheme::kToggleId, x, 0, y, 120, 21); y += 24;
    P(ID_OPEN, x, 0, y, 155, 30); P(ID_EXPORT, x, MID_W - 155, y, 155, 30); y += 34;
    P(ID_IMAGE, x, 0, y, MID_W, 18); y += 26;
    P(ID_MODE_LABEL, x, 0, y + 2, 70, 20);
    P(ID_OUTLINE, x, 72, y, 80, 22); P(ID_FILL, x, 154, y, 60, 22); P(ID_BOTH, x, 220, y, 90, 22); y += 26;
    P(ID_STYLE_LABEL, x, 0, y + 2, 70, 20);
    P(ID_SOLID, x, 72, y, 80, 22); P(ID_DITHER, x, 154, y, 160, 22); y += 30;
    const int labels[] = {ID_EDGE_LABEL, ID_THRESHOLD_LABEL, ID_SPACING_LABEL, ID_SPEED_LABEL};
    const int sliders[] = {ID_EDGE, ID_THRESHOLD, ID_SPACING, ID_SPEED};
    for (int i = 0; i < 4; ++i) {
        P(labels[i], x, 0, y, MID_W, 18); y += 18;
        P(sliders[i], x, 0, y, MID_W, 24); y += 27;
    }
    P(ID_SPACING_MANUAL, x, 0, y, 120, 20); P(ID_SPACING_INFO, x, 122, y + 1, MID_W - 122, 20); y += 24;
    P(ID_AREA_TITLE, x, 0, y, MID_W, 18); y += 20;
    P(ID_TL, x, 0, y, 155, 28); P(ID_BR, x, MID_W - 155, y, 155, 28); y += 32;
    P(ID_AREA, x, 0, y, MID_W, 20); y += 26;
    P(ID_INFO, x, 0, y, MID_W, 20); y += 24;
    P(ID_START, x, 0, y, MID_W, 42); y += 48;
    P(ID_PAUSE, x, 0, y, 155, 30); P(ID_STOP, x, MID_W - 155, y, 155, 30); y += 36;
    P(ID_PROGRESS, x, 0, y, MID_W, 14); y += 20;
    P(ID_AUTO_DETECT, x, 0, y, 155, 28); P(ID_AUTO_SHOW, x, MID_W - 155, y, 155, 28); y += 32;
    P(ID_AUTO_BEFORE, x, 0, y, 200, 20); P(ID_AUTO_PROBE, x, 200, y, 120, 20); y += 22;
    P(ID_AUTO_INSET_LABEL, x, 0, y + 3, 120, 18); P(ID_AUTO_INSET, x, 122, y, 50, 22); P(ID_AUTO_LOG, x, MID_W - 138, y - 1, 138, 24); y += 26;
    MoveWindow(ctl(ID_AUTO_PANEL), x, S(y), midW, S(118), TRUE); y += 122;
    MoveWindow(ctl(ID_STATUS), x, S(y), midW, std::max(S(40), int(r.bottom) - S(y) - m), TRUE);

    // Right column
    x = rightX; y = 34;
    P(ID_LAYERBY_LABEL, x, 0, y + 3, 60, 20); P(ID_LAYERBY, x, 62, y, 150, 200);
    P(ID_SKIPWHITE, x, 220, y, RIGHT_W - 220, 22); y += 28;
    P(ID_COLORS_LABEL, x, 0, y, 200, 18); y += 18;
    if (layerByBrightness) {
        P(ID_BANDS, x, 0, y, 60, 200); P(ID_BAND_ADD, x, 66, y, 80, 24); P(ID_BAND_REMOVE, x, 150, y, 100, 24);
        P(ID_BAND_FROM_LABEL, x, 254, y + 3, 32, 18); P(ID_BAND_FROM, x, 286, y, 40, 22);
    } else {
        P(ID_COLORS, x, 0, y, RIGHT_W - 50, 24);
        P(ID_COLOR_COUNT, x, RIGHT_W - 44, y + 1, 44, 22);
    }
    y += 28;
    if (layerByBrightness) {
        P(ID_BAND_TO_LABEL, x, 0, y + 3, 20, 18); P(ID_BAND_TO, x, 22, y, 40, 22);
        P(ID_BAND_APPLY, x, 68, y, 90, 24);
        y += 28;
    }
    ShowWindow(ctl(ID_COLORS), layerByBrightness ? SW_HIDE : SW_SHOW);
    ShowWindow(ctl(ID_COLOR_COUNT), layerByBrightness ? SW_HIDE : SW_SHOW);
    for (int id : {ID_BANDS, ID_BAND_ADD, ID_BAND_REMOVE, ID_BAND_FROM, ID_BAND_TO, ID_BAND_APPLY, ID_BAND_FROM_LABEL, ID_BAND_TO_LABEL})
        ShowWindow(ctl(id), layerByBrightness ? SW_SHOW : SW_HIDE);
    int listH = std::max(100, int(r.bottom / (dpi / 96.0)) - 24 - 10 - 46 - 30 - 26 - 24 - 22 - 26 - 22 - 24 - 22 - 22 - 24 - 20 - 24 - 22 - 20
                         - 28 - 10 - 56 - 26 - 20 - 46 - (layerByBrightness ? 28 : 0));
    MoveWindow(listWnd, x, S(y), rightW, S(listH), TRUE); y += listH + 4;
    P(ID_ALL, x, 0, y, 70, 26); P(ID_NONE, x, 74, y, 70, 26);
    P(ID_UP, x, 148, y, 70, 26); P(ID_DOWN, x, 222, y, 70, 26); y += 30;
    P(ID_PREV_ALL, x, 0, y, 190, 22); P(ID_PREV_ONE, x, 196, y, 180, 22); y += 24;
    ShowWindow(ctl(ID_ORDER_LABEL), SW_HIDE);
    ShowWindow(ctl(ID_ORDER), SW_HIDE);
    P(ID_OVERLAP_LABEL, x, 0, y + 3, 100, 18); P(ID_OVERLAP, x, 102, y, 150, 250);
    P(ID_FILL_BACKGROUND, x, 260, y, RIGHT_W - 260, 22); y += 28;
    P(ID_SIZES_LABEL, x, 0, y + 3, 50, 18); P(ID_SIZES, x, 52, y, 190, 200);
    P(ID_SIZES_CUSTOM, x, 248, y, RIGHT_W - 248, 22); y += 26;
    P(ID_SIZES_INFO, x, 0, y, RIGHT_W, 18); y += 20;
    P(ID_CM_LABEL, x, 0, y, RIGHT_W, 18); y += 20;
    P(ID_CM_SINGLE, x, 0, y, 110, 22); P(ID_CM_AUTO, x, 112, y, 140, 22); P(ID_CM_PAUSE, x, 254, y, 126, 22); y += 28;
    P(ID_SETUP_LABEL, x, 0, y, RIGHT_W, 18); y += 20;
    P(ID_SETUP_TARGET, x, 0, y, 170, 200); P(ID_SETUP_SET, x, 176, y, 100, 26); P(ID_SETUP_GUIDE, x, 280, y, RIGHT_W - 280, 26); y += 28;
    P(ID_SETUP_STATUS, x, 0, y, RIGHT_W, 18); y += 22;
    P(ID_CLOSE_LABEL, x, 0, y + 3, 50, 20); P(ID_CLOSE, x, 52, y, 150, 200);
    P(ID_COMMIT_LABEL, x, 208, y + 3, 50, 20); P(ID_COMMIT, x, 258, y, 70, 200); y += 28;
    P(ID_DELAY_LABEL, x, 0, y, 150, 18); P(ID_DELAY, x, 150, y - 4, 140, 24); P(ID_TEST, x, 296, y - 4, RIGHT_W - 296, 26); y += 26;
    P(ID_SIZE_ENABLE, x, 0, y, RIGHT_W, 22); y += 22;
    P(ID_SIZE_FILL_LABEL, x, 0, y + 3, 190, 18); P(ID_SIZE_FILL, x, 194, y, 64, 200);
    P(ID_SIZE_OUT_LABEL, x, 0, y + 31, 190, 18); P(ID_SIZE_OUT, x, 194, y + 28, 64, 200); y += 56;
    P(ID_LAYER_SIZE_LABEL, x, 0, y + 3, 110, 18); P(ID_LAYER_SIZE, x, 112, y, 60, 200);
    P(ID_LAYER_SIZE_USE, x, 178, y, 60, 24); P(ID_LAYER_SIZE_CLEAR, x, 242, y, 64, 24); y += 28;
    P(ID_RANGE_LABEL, x, 0, y, RIGHT_W, 18); y += 20;
    P(ID_MIN_LABEL, x, 0, y + 3, 26, 18); P(ID_MIN, x, 28, y, 40, 22);
    P(ID_MAX_LABEL, x, 76, y + 3, 30, 18); P(ID_MAX, x, 106, y, 40, 22);
    P(ID_STEP_LABEL, x, 154, y + 3, 32, 18); P(ID_STEP, x, 186, y, 40, 22);
    P(ID_SCALE_LABEL, x, 232, y + 3, 84, 18); P(ID_SCALE, x, 318, y, RIGHT_W - 318, 22); y += 26;
    InvalidateRect(mainWnd, nullptr, TRUE);
}

void comboAdd(int id, std::initializer_list<const wchar_t*> items) {
    for (auto s : items) SendMessageW(ctl(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
    SendMessageW(ctl(id), CB_SETCURSEL, 0, 0);
}

void createControls() {
    HWND darkToggle = add(L"BUTTON", L"Dark mode", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP, sdtheme::kToggleId);
    SendMessageW(darkToggle, BM_SETCHECK, sdtheme::dark ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"BUTTON", L"Open image…", BS_PUSHBUTTON | WS_TABSTOP, ID_OPEN);
    add(L"BUTTON", L"Export preview PNG", BS_PUSHBUTTON | WS_TABSTOP, ID_EXPORT);
    add(L"STATIC", L"Or drop an image onto this window", SS_LEFT | SS_PATHELLIPSIS | SS_NOPREFIX, ID_IMAGE);
    add(L"STATIC", L"Mode", SS_LEFT, ID_MODE_LABEL);
    add(L"BUTTON", L"Outline", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, ID_OUTLINE);
    add(L"BUTTON", L"Fill", BS_AUTORADIOBUTTON, ID_FILL);
    add(L"BUTTON", L"Both", BS_AUTORADIOBUTTON, ID_BOTH);
    add(L"STATIC", L"Fill style", SS_LEFT, ID_STYLE_LABEL);
    add(L"BUTTON", L"Solid", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, ID_SOLID);
    add(L"BUTTON", L"Shaded (dither)", BS_AUTORADIOBUTTON, ID_DITHER);

    auto track = [&](int label, int id, int lo, int hi, int value) {
        if (label) add(L"STATIC", L"", SS_LEFT, label);
        HWND h = add(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, id);
        SendMessageW(h, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
        SendMessageW(h, TBM_SETPOS, TRUE, value);
    };
    auto ini = [&](const wchar_t* k, int def, int lo, int hi) {
        return std::clamp(iniInt(L"StrawDrawAuto", k, def), lo, hi);
    };
    track(ID_EDGE_LABEL, ID_EDGE, 1, 255, ini(L"EdgeThreshold", 40, 1, 255));
    track(ID_THRESHOLD_LABEL, ID_THRESHOLD, 1, 255, ini(L"FillThreshold", 128, 1, 255));
    track(ID_SPACING_LABEL, ID_SPACING, 1, 10, ini(L"BrushSpacing", 2, 1, 10));
    track(ID_SPEED_LABEL, ID_SPEED, 1, cd::kSpeedCount, ini(L"Speed", 2, 1, cd::kSpeedCount));
    add(L"STATIC", L"Drawing area", SS_LEFT, ID_AREA_TITLE);
    add(L"BUTTON", L"Set top-left (F8)", BS_PUSHBUTTON | WS_TABSTOP, ID_TL);
    add(L"BUTTON", L"Set bottom-right (F9)", BS_PUSHBUTTON | WS_TABSTOP, ID_BR);
    add(L"STATIC", L"", SS_LEFT, ID_AREA);
    add(L"STATIC", L"", SS_LEFT, ID_INFO);
    add(L"BUTTON", L"Start (F10)", BS_PUSHBUTTON | WS_TABSTOP, ID_START);
    add(L"BUTTON", L"Pause (P)", BS_PUSHBUTTON | WS_TABSTOP, ID_PAUSE);
    add(L"BUTTON", L"Stop (Esc)", BS_PUSHBUTTON | WS_TABSTOP, ID_STOP);
    HWND progress = add(PROGRESS_CLASSW, L"", PBS_SMOOTH, ID_PROGRESS);
    SendMessageW(progress, PBM_SETRANGE32, 0, 1000);
    add(L"STATIC", L"Choose a brush in your drawing app before starting.", SS_LEFT, ID_STATUS);

    int mode = ini(L"Mode", 2, 1, 3);
    SendMessageW(ctl(mode == 2 ? ID_FILL : mode == 3 ? ID_BOTH : ID_OUTLINE), BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(ctl(ini(L"Dither", 0, 0, 1) ? ID_DITHER : ID_SOLID), BM_SETCHECK, BST_CHECKED, 0);

    // Right column
    add(L"STATIC", L"", SS_LEFT, ID_COLORS_LABEL);
    add(L"BUTTON", L"Skip near-white background", BS_AUTOCHECKBOX | WS_TABSTOP, ID_SKIPWHITE);
    SendMessageW(ctl(ID_SKIPWHITE), BM_SETCHECK, ini(L"SkipWhite", 1, 0, 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    colorCount = ini(L"Colors", 6, 2, 64);
    track(0, ID_COLORS, 2, 16, std::min(colorCount, 16));
    HWND colorEdit = add(L"EDIT", std::to_wstring(colorCount).c_str(), WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_CENTER, ID_COLOR_COUNT);
    SendMessageW(colorEdit, EM_SETLIMITTEXT, 6, 0);

    listWnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        0, 0, 10, 10, mainWnd, reinterpret_cast<HMENU>(INT_PTR(ID_LAYERS)), instance, nullptr);
    ListView_SetExtendedListViewStyle(listWnd, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* cols[] = {L"Layer", L"RGB", L"Hex", L"Pixels", L"Strokes", L"Size", L"Strokes by size"};
    int widths[] = {78, 78, 62, 52, 52, 48, 150};
    for (int i = 0; i < 7; ++i) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = const_cast<wchar_t*>(cols[i]);
        c.cx = widths[i];
        ListView_InsertColumn(listWnd, i, &c);
    }
    add(L"BUTTON", L"All", BS_PUSHBUTTON | WS_TABSTOP, ID_ALL);
    add(L"BUTTON", L"None", BS_PUSHBUTTON | WS_TABSTOP, ID_NONE);
    add(L"BUTTON", L"Move up", BS_PUSHBUTTON | WS_TABSTOP, ID_UP);
    add(L"BUTTON", L"Move down", BS_PUSHBUTTON | WS_TABSTOP, ID_DOWN);
    add(L"BUTTON", L"Preview checked layers", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, ID_PREV_ALL);
    add(L"BUTTON", L"Preview selected layer", BS_AUTORADIOBUTTON, ID_PREV_ONE);
    SendMessageW(ctl(ID_PREV_ALL), BM_SETCHECK, BST_CHECKED, 0);
    add(L"STATIC", L"Draw order", SS_LEFT, ID_ORDER_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_ORDER);
    comboAdd(ID_ORDER, {L"Largest first, details last"});
    add(L"STATIC", L"Overlap", SS_LEFT, ID_OVERLAP_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_OVERLAP);
    comboAdd(ID_OVERLAP, {L"Auto (half marker)", L"Off (0)", L"1 px", L"2 px", L"3 px", L"4 px", L"5 px",
                          L"6 px", L"7 px", L"8 px", L"10 px", L"12 px", L"16 px", L"20 px", L"30 px", L"40 px"});
    SendMessageW(ctl(ID_OVERLAP), CB_SETCURSEL, ini(L"OverlapIndex", 0, 0, 15), 0);
    add(L"BUTTON", L"Fill background", BS_AUTOCHECKBOX | WS_TABSTOP, ID_FILL_BACKGROUND);
    SendMessageW(ctl(ID_FILL_BACKGROUND), BM_SETCHECK, ini(L"FillBackground", 0, 0, 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"STATIC", L"Sizes", SS_LEFT, ID_SIZES_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, ID_SIZES);
    {
        std::wstring autoLabel = L"Auto (" + sizeListText(automaticSizes()) + L")";
        comboAdd(ID_SIZES, {autoLabel.c_str(), L"All marker sizes", L"Single size (fill size)", L"Custom sizes →"});
        SendMessageW(ctl(ID_SIZES), CB_SETCURSEL, ini(L"SizesMode", 0, 0, 3), 0);
    }
    {
        wchar_t custom[256]{};
        GetPrivateProfileStringW(L"StrawDrawAuto", L"CustomSizes", L"12, 8, 4, 2", custom, 256, iniPath.c_str());
        add(L"EDIT", custom, WS_BORDER | WS_TABSTOP, ID_SIZES_CUSTOM);
    }
    add(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, ID_SIZES_INFO);

    add(L"STATIC", L"Color mode", SS_LEFT, ID_CM_LABEL);
    add(L"BUTTON", L"Single color", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, ID_CM_SINGLE);
    add(L"BUTTON", L"Use layer colors", BS_AUTORADIOBUTTON, ID_CM_AUTO);
    add(L"BUTTON", L"Pause between", BS_AUTORADIOBUTTON, ID_CM_PAUSE);
    int cm = ini(L"ColorMode", 0, 0, 2);
    SendMessageW(ctl(cm == 1 ? ID_CM_AUTO : cm == 2 ? ID_CM_PAUSE : ID_CM_SINGLE), BM_SETCHECK, BST_CHECKED, 0);

    add(L"STATIC", L"Color picker setup (hover a spot, press F6)", SS_LEFT, ID_SETUP_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_SETUP_TARGET);
    comboAdd(ID_SETUP_TARGET, {L"Color wheel button", L"R box", L"G box", L"B box", L"Close point",
                               L"Size slider left end", L"Size slider right end"});
    add(L"BUTTON", L"Set (F6)", BS_PUSHBUTTON | WS_TABSTOP, ID_SETUP_SET);
    add(L"BUTTON", L"Guided setup", BS_PUSHBUTTON | WS_TABSTOP, ID_SETUP_GUIDE);
    add(L"STATIC", L"", SS_LEFT, ID_SETUP_STATUS);
    add(L"STATIC", L"Close", SS_LEFT, ID_CLOSE_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_CLOSE);
    comboAdd(ID_CLOSE, {L"Click wheel again", L"Press Esc", L"Click close point"});
    add(L"STATIC", L"Commit", SS_LEFT, ID_COMMIT_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_COMMIT);
    comboAdd(ID_COMMIT, {L"Tab", L"Enter"});
    loadSetup();
    SendMessageW(ctl(ID_CLOSE), CB_SETCURSEL, int(setup.closeMethod), 0);
    SendMessageW(ctl(ID_COMMIT), CB_SETCURSEL, int(setup.commit), 0);
    add(L"STATIC", L"", SS_LEFT, ID_DELAY_LABEL);
    track(0, ID_DELAY, 50, 3000, setup.delayMs);
    add(L"BUTTON", L"Test red", BS_PUSHBUTTON | WS_TABSTOP, ID_TEST);

    add(L"BUTTON", L"Set marker size per layer (slider)", BS_AUTOCHECKBOX | WS_TABSTOP, ID_SIZE_ENABLE);
    SendMessageW(ctl(ID_SIZE_ENABLE), BM_SETCHECK, ini(L"SizeEnable", 0, 0, 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"STATIC", L"", SS_LEFT, ID_SIZE_FILL_LABEL);
    track(0, ID_SIZE_FILL, 0, 100, ini(L"SizeFill", 70, 0, 100));
    add(L"STATIC", L"", SS_LEFT, ID_SIZE_OUT_LABEL);
    track(0, ID_SIZE_OUT, 0, 100, ini(L"SizeOutline", 25, 0, 100));
    add(L"STATIC", L"Selected layer size", SS_LEFT, ID_LAYER_SIZE_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_LAYER_SIZE);
    add(L"BUTTON", L"Apply", BS_PUSHBUTTON | WS_TABSTOP, ID_LAYER_SIZE_USE);
    add(L"BUTTON", L"Global", BS_PUSHBUTTON | WS_TABSTOP, ID_LAYER_SIZE_CLEAR);

    // Marker range, canvas scale, manual spacing.
    add(L"STATIC", L"Marker range (Strawpage slider)", SS_LEFT, ID_RANGE_LABEL);
    add(L"STATIC", L"Min", SS_LEFT, ID_MIN_LABEL);
    add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_MIN);
    add(L"STATIC", L"Max", SS_LEFT, ID_MAX_LABEL);
    add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_MAX);
    add(L"STATIC", L"Step", SS_LEFT, ID_STEP_LABEL);
    add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_STEP);
    add(L"STATIC", L"Canvas scale", SS_LEFT, ID_SCALE_LABEL);
    add(L"EDIT", L"", WS_BORDER | WS_TABSTOP, ID_SCALE);
    add(L"BUTTON", L"Manual spacing", BS_AUTOCHECKBOX | WS_TABSTOP, ID_SPACING_MANUAL);
    add(L"STATIC", L"", SS_LEFT, ID_SPACING_INFO);

    markerMin = ini(L"MarkerMin", 2, 0, 1000);
    markerMax = ini(L"MarkerMax", 12, 1, 1000);
    markerStep = ini(L"MarkerStep", 2, 1, 1000);
    if (markerMax <= markerMin) { markerMin = 2; markerMax = 12; markerStep = 2; }
    {
        wchar_t b[32]{};
        GetPrivateProfileStringW(L"StrawDrawAuto", L"CanvasScale", L"1.0", b, 31, iniPath.c_str());
        canvasScale = wcstod(b, nullptr);
        if (!std::isfinite(canvasScale) || canvasScale < 0.05 || canvasScale > 20) canvasScale = 1.0;
    }
    spacingManual = ini(L"SpacingManual", 0, 0, 1) != 0;
    SendMessageW(ctl(ID_SPACING_MANUAL), BM_SETCHECK, spacingManual ? BST_CHECKED : BST_UNCHECKED, 0);
    fillSize = snapSize(ini(L"SizeFill", 10, 0, 1000));
    outlineSize = snapSize(ini(L"SizeOutline", 4, 0, 1000));
    layerSizeChoice = outlineSize;
    SetDlgItemInt(mainWnd, ID_MIN, markerMin, FALSE);
    SetDlgItemInt(mainWnd, ID_MAX, markerMax, FALSE);
    SetDlgItemInt(mainWnd, ID_STEP, markerStep, FALSE);
    {
        wchar_t b[32];
        swprintf(b, 32, L"%.3f", canvasScale);
        SetWindowTextW(ctl(ID_SCALE), b);
    }

    // Replace the percent sliders for fill/outline size with combos of allowed sizes.
    controls.erase(std::remove(controls.begin(), controls.end(), ctl(ID_SIZE_FILL)), controls.end());
    DestroyWindow(ctl(ID_SIZE_FILL));
    controls.erase(std::remove(controls.begin(), controls.end(), ctl(ID_SIZE_OUT)), controls.end());
    DestroyWindow(ctl(ID_SIZE_OUT));
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_SIZE_FILL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_SIZE_OUT);
    fillSizeCombo(ID_SIZE_FILL, fillSize);
    fillSizeCombo(ID_SIZE_OUT, outlineSize);
    fillSizeCombo(ID_LAYER_SIZE, layerSizeChoice);

    // Layer by
    add(L"STATIC", L"Layer by", SS_LEFT, ID_LAYERBY_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_LAYERBY);
    comboAdd(ID_LAYERBY, {L"Color (auto)", L"Brightness ranges"});
    layerByBrightness = ini(L"LayerBy", 0, 0, 1) != 0;
    SendMessageW(ctl(ID_LAYERBY), CB_SETCURSEL, layerByBrightness ? 1 : 0, 0);
    add(L"STATIC", L"Band count", SS_LEFT, ID_BANDS_LABEL);
    add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, ID_BANDS);
    comboAdd(ID_BANDS, {L"2", L"3", L"4", L"5", L"6", L"7", L"8"});
    bandCount = ini(L"BandCount", 4, 2, 8);
    bands = cd::evenBands(bandCount);
    {
        wchar_t b[256]{};
        GetPrivateProfileStringW(L"StrawDrawAuto", L"Bands", L"", b, 255, iniPath.c_str());
        std::vector<cd::Band> parsed;
        std::wstring str = b, item;
        str += L",";
        for (wchar_t c : str) {
            if (c == L',') {
                int f = 0, t = 0;
                if (swscanf(item.c_str(), L"%d-%d", &f, &t) == 2) parsed.push_back({f, t});
                item.clear();
            } else item += c;
        }
        if (parsed.size() >= 2 && parsed.size() <= 8) { bands = parsed; bandCount = int(parsed.size()); }
    }
    SendMessageW(ctl(ID_BANDS), CB_SETCURSEL, int(bands.size()) - 2, 0);
    add(L"BUTTON", L"Add band", BS_PUSHBUTTON | WS_TABSTOP, ID_BAND_ADD);
    add(L"BUTTON", L"Remove band", BS_PUSHBUTTON | WS_TABSTOP, ID_BAND_REMOVE);
    add(L"STATIC", L"From", SS_LEFT, ID_BAND_FROM_LABEL);
    add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_BAND_FROM);
    add(L"STATIC", L"To", SS_LEFT, ID_BAND_TO_LABEL);
    add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_BAND_TO);
    add(L"BUTTON", L"Set range", BS_PUSHBUTTON | WS_TABSTOP, ID_BAND_APPLY);

    add(L"BUTTON", L"Auto-detect", BS_PUSHBUTTON | WS_TABSTOP, ID_AUTO_DETECT);
    add(L"BUTTON", L"Show detected", BS_PUSHBUTTON | WS_TABSTOP, ID_AUTO_SHOW);
    add(L"BUTTON", L"Re-detect before Start", BS_AUTOCHECKBOX | WS_TABSTOP, ID_AUTO_BEFORE);
    SendMessageW(ctl(ID_AUTO_BEFORE), BM_SETCHECK, ini(L"AutoBeforeStart", 0, 0, 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"BUTTON", L"Find R/G/B", BS_AUTOCHECKBOX | WS_TABSTOP, ID_AUTO_PROBE);
    SendMessageW(ctl(ID_AUTO_PROBE), BM_SETCHECK, ini(L"ProbePicker", 1, 0, 1) ? BST_CHECKED : BST_UNCHECKED, 0);
    add(L"STATIC", L"Canvas inset (px)", SS_LEFT, ID_AUTO_INSET_LABEL);
    add(L"EDIT", L"4", WS_BORDER | ES_NUMBER | WS_TABSTOP, ID_AUTO_INSET);
    add(L"BUTTON", L"Open detection log", BS_PUSHBUTTON | WS_TABSTOP, ID_AUTO_LOG);
    add(L"EDIT", L"", WS_BORDER | ES_MULTILINE | ES_READONLY | WS_VSCROLL, ID_AUTO_PANEL);
    loadDetection();
    SetDlgItemInt(mainWnd, ID_AUTO_INSET, autoInset, FALSE);
    updateDetectPanel();

    createFonts();
}

void setAllChecked(bool on) {
    for (auto& u : layerUi) u.checked = on;
    refreshList();
    changed(false);
}

void moveSelected(int dir) {
    int row = ListView_GetNextItem(listWnd, -1, LVNI_SELECTED);
    int to = row + dir;
    if (row < 0 || to < 0 || to >= int(listOrder.size())) return;
    std::swap(listOrder[row], listOrder[to]);
    refreshList();
    ListView_SetItemState(listWnd, to, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    if (combo(ID_ORDER) != 1) {
        SendMessageW(ctl(ID_ORDER), CB_SETCURSEL, 1, 0);
        status(L"Draw order switched to list order.");
    }
    changed(false);
}

void pollKeys() {
    static Key f8(VK_F8), f9(VK_F9), f10(VK_F10), f6(VK_F6), f7(VK_F7), esc(VK_ESCAPE);
    bool a = f8.pressed(), b = f9.pressed(), start = f10.pressed(), cap = f6.pressed(), escape = esc.pressed();
    bool f7hit = f7.pressed();
    if (modal) return;
    if (detecting.load()) { if (escape) stopped.store(true); return; }
    if (f7hit && !busy && !pickerWnd) {
        HWND fg = GetForegroundWindow();
        HWND root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
        beginDetection(root && root != mainWnd ? root : nullptr, false);
        return;
    }
    if (busy) {
        if ((escape || down(VK_ESCAPE)) && !ignoreEscape.load() && !stopped.load()) stopDrawing();
        if (waitingForUser.load() && start) resumeRequested.store(true);
        return;
    }
    if (pickerWnd) {
        if (escape) { stopDrawing(); return; }
        if (a || b) {
            try { auto p = cursor(); closePicker(); setCorner(a ? 1 : 2, p); }
            catch (const std::exception& e) { status(wide(e.what())); }
        }
        return;
    }
    if (pendingStart) { if (escape) stopDrawing(); return; }
    if (escape && guiding) { stopDrawing(); return; }
    if (cap) {
        try { recordCalibration(cursor()); } catch (const std::exception& e) { status(wide(e.what())); }
        return;
    }
    try {
        if (a) setCorner(1, cursor());
        if (b) setCorner(2, cursor());
    } catch (const std::exception& e) { status(wide(e.what())); }
    if (start) startDrawing();
}

void shutdown() {
    stopped.store(true);
    if (detectThread.joinable()) detectThread.join();
    if (overlayWnd) DestroyWindow(overlayWnd);
    if (busy) {
        requestStop();
        if (drawingThread.joinable()) drawingThread.join();
        drawingActive.store(false);
        busy = false;
    }
    ++generation;
    {
        std::lock_guard<std::mutex> lock(workMutex);
        workerQuit = true;
        loadJob.reset();
        job.reset();
    }
    workCv.notify_all();
    if (workerThread.joinable()) workerThread.join();
    watchdogQuit.store(true);
    if (watchdogThread.joinable()) watchdogThread.join();
}

LRESULT CALLBACK mainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT themeResult = 0;
    if (sdtheme::handle(h, msg, wp, lp, themeResult)) return themeResult;
    switch (msg) {
        case WM_CREATE:
            mainWnd = h;
            dpi = GetDpiForWindow(h);
            if (!dpi) dpi = 96;
            try {
                previewWnd = CreateWindowExW(0, L"StrawDrawPreview", L"", WS_CHILD | WS_VISIBLE,
                                             0, 0, 10, 10, h, nullptr, instance, nullptr);
                if (!previewWnd) return -1;
                DragAcceptFiles(h, TRUE);
                DragAcceptFiles(previewWnd, TRUE);
                createControls();
            } catch (...) { return -1; }
            sdtheme::mainWindow = h;
            sdtheme::apply();
            layout();
            updateControls();
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            RECT r{0, 0, S(1100), S(700)};
            AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES | WS_EX_CONTROLPARENT, dpi);
            mm->ptMinTrackSize.x = r.right - r.left;
            mm->ptMinTrackSize.y = r.bottom - r.top;
            return 0;
        }
        case WM_DPICHANGED: {
            dpi = HIWORD(wp);
            createFonts();
            auto* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == ID_LAYERS && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    if (cd->iSubItem == 0 && result && result->set) {
                        int row = int(cd->nmcd.dwItemSpec);
                        if (row >= 0 && row < int(listOrder.size())) {
                            const auto& l = result->set->layers[listOrder[row]];
                            RECT rc{};
                            ListView_GetSubItemRect(listWnd, row, 0, LVIR_BOUNDS, &rc);
                            rc.left += S(20);
                            rc.right = rc.left + S(16);
                            rc.top += S(2);
                            rc.bottom -= S(2);
                            HBRUSH br = CreateSolidBrush(RGB(l.r, l.g, l.b));
                            FillRect(cd->nmcd.hdc, &rc, br);
                            DeleteObject(br);
                            FrameRect(cd->nmcd.hdc, &rc, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
                        }
                    }
                    return CDRF_DODEFAULT;
                }
                return CDRF_DODEFAULT;
            }
            if (nm->idFrom == ID_LAYERS && nm->code == LVN_ITEMCHANGED && !updatingList) {
                auto* lv = reinterpret_cast<NMLISTVIEW*>(lp);
                int row = lv->iItem;
                if (row >= 0 && row < int(listOrder.size())) {
                    UINT oldState = (lv->uOldState & LVIS_STATEIMAGEMASK) >> 12;
                    UINT newState = (lv->uNewState & LVIS_STATEIMAGEMASK) >> 12;
                    if (oldState && newState && oldState != newState) {
                        layerUi[listOrder[row]].checked = newState == 2;
                        changed(false);
                    }
                    if ((lv->uNewState & LVIS_SELECTED) && !(lv->uOldState & LVIS_SELECTED)) {
                        if (checked(ID_PREV_ONE)) changed(false);
                        int li = listOrder[row];
                        if (layerByBrightness && result && result->set && li < int(result->set->layers.size())) {
                            const auto& bl = result->set->layers[li];
                            if (bl.bandFrom >= 0) {
                                SetDlgItemInt(mainWnd, ID_BAND_FROM, bl.bandFrom, FALSE);
                                SetDlgItemInt(mainWnd, ID_BAND_TO, bl.bandTo, FALSE);
                            }
                        }
                    }
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_COLOR_COUNT) {
                if (HIWORD(wp) == EN_KILLFOCUS) commitColorCount();
                return 0;
            }
            int code = HIWORD(wp);
            if (id == ID_STOP && code == BN_CLICKED) { stopDrawing(); return 0; }
            if (id == ID_PAUSE && code == BN_CLICKED) {
                if (busy && !stopped.load()) {
                    if (waitingForUser.load()) resumeRequested.store(true);
                    else pauseRequested.store(true);
                }
                return 0;
            }
            if (busy || pendingStart) return 0;
            if (code == CBN_SELCHANGE) {
                if (id == ID_SETUP_TARGET) calibTarget = std::max(0, combo(ID_SETUP_TARGET));
                else if (id == ID_SIZE_FILL) { fillSize = comboSize(ID_SIZE_FILL, fillSize); changed(true); updateControls(); }
                else if (id == ID_SIZE_OUT) { outlineSize = comboSize(ID_SIZE_OUT, outlineSize); changed(true); updateControls(); }
                else if (id == ID_OVERLAP || id == ID_SIZES) { changed(true); updateControls(); }
                else if (id == ID_LAYER_SIZE) { layerSizeChoice = comboSize(ID_LAYER_SIZE, layerSizeChoice); }
                else if (id == ID_LAYERBY) {
                    layerByBrightness = combo(ID_LAYERBY) == 1;
                    layout();
                    changed(true);
                } else if (id == ID_BANDS) {
                    bandCount = std::clamp(combo(ID_BANDS) + 2, 2, 8);
                    bands = cd::evenBands(bandCount);
                    changed(true);
                }
                else if (id == ID_ORDER) changed(false);
                else if (id == ID_CLOSE) { setup.closeMethod = CloseMethod(std::clamp(combo(ID_CLOSE), 0, 2)); saveSetup(); updateControls(); }
                else if (id == ID_COMMIT) { setup.commit = CommitKey(std::clamp(combo(ID_COMMIT), 0, 1)); saveSetup(); }
                return 0;
            }
            if (code == EN_CHANGE && id == ID_SIZES_CUSTOM) {
                if (ctl(ID_SIZES) && sizesMode() == 3) changed(true);
                return 0;
            }
            if (code == EN_KILLFOCUS && (id == ID_MIN || id == ID_MAX || id == ID_STEP || id == ID_SCALE)) {
                if (id == ID_SCALE) {
                    double v = editDouble(ID_SCALE, canvasScale);
                    if (std::isfinite(v) && v >= 0.05 && v <= 20) canvasScale = v;
                    wchar_t b[32];
                    swprintf(b, 32, L"%.3f", canvasScale);
                    SetWindowTextW(ctl(ID_SCALE), b);
                } else {
                    int mn = std::clamp(editInt(ID_MIN, markerMin), 0, 1000);
                    int mx = std::clamp(editInt(ID_MAX, markerMax), 0, 1000);
                    int st = std::clamp(editInt(ID_STEP, markerStep), 1, 1000);
                    if (mx > mn) { markerMin = mn; markerMax = mx; markerStep = st; }
                    SetDlgItemInt(mainWnd, ID_MIN, markerMin, FALSE);
                    SetDlgItemInt(mainWnd, ID_MAX, markerMax, FALSE);
                    SetDlgItemInt(mainWnd, ID_STEP, markerStep, FALSE);
                    fillSize = snapSize(fillSize);
                    outlineSize = snapSize(outlineSize);
                    layerSizeChoice = snapSize(layerSizeChoice);
                    for (auto& u : layerUi) if (u.size >= 0) u.size = snapSize(u.size);
                    fillSizeCombo(ID_SIZE_FILL, fillSize);
                    fillSizeCombo(ID_SIZE_OUT, outlineSize);
                    fillSizeCombo(ID_LAYER_SIZE, layerSizeChoice);
                    refreshList();
                }
                {
                    std::wstring autoLabel = L"Auto (" + sizeListText(automaticSizes()) + L")";
                    int selected = combo(ID_SIZES);
                    SendMessageW(ctl(ID_SIZES), CB_DELETESTRING, 0, 0);
                    SendMessageW(ctl(ID_SIZES), CB_INSERTSTRING, 0, reinterpret_cast<LPARAM>(autoLabel.c_str()));
                    SendMessageW(ctl(ID_SIZES), CB_SETCURSEL, selected < 0 ? 0 : selected, 0);
                }
                changed(true);
                return 0;
            }
            if (code == EN_KILLFOCUS && id == ID_AUTO_INSET) {
                autoInset = std::clamp(int(GetDlgItemInt(mainWnd, ID_AUTO_INSET, nullptr, FALSE)), 0, 200);
                SetDlgItemInt(mainWnd, ID_AUTO_INSET, autoInset, FALSE);
                if (haveDet && lastDet.canvas.found) {
                    cda::Box b = cda::insetBox(lastDet.canvas.box, autoInset);
                    cornerA = {b.l, b.t}; cornerB = {b.r, b.b}; hasA = hasB = true;
                    changed(true);
                }
                return 0;
            }
            if (code != BN_CLICKED) break;
            switch (id) {
                case ID_AUTO_DETECT: beginDetection(nullptr, false); break;
                case ID_AUTO_SHOW: showOverlay(); break;
                case ID_AUTO_LOG: {
                    fs::path path = detectionLogPath();
                    std::error_code ec;
                    if (!fs::exists(path, ec)) {
                        status(L"No detection log yet. Run Auto-detect first. The log is saved to " + path.wstring());
                    } else {
                        HINSTANCE h = ShellExecuteW(mainWnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        if (reinterpret_cast<INT_PTR>(h) <= 32) {
                            std::wstring arg = L"\"" + path.wstring() + L"\"";
                            h = ShellExecuteW(mainWnd, L"open", L"notepad.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
                            if (reinterpret_cast<INT_PTR>(h) <= 32)
                                status(L"Could not open the detection log: " + path.wstring());
                        }
                    }
                    break;
                }
                case ID_OPEN: chooseImage(); break;
                case ID_EXPORT: exportPreview(); break;
                case ID_TL: beginPicker(1); break;
                case ID_BR: beginPicker(2); break;
                case ID_START: startDrawing(); break;
                case ID_OUTLINE: case ID_FILL: case ID_BOTH:
                case ID_SOLID: case ID_DITHER: case ID_SKIPWHITE:
                    changed(true); break;
                case ID_CM_SINGLE: case ID_CM_AUTO: case ID_CM_PAUSE:
                case ID_PREV_ALL: case ID_PREV_ONE:
                    changed(false); break;
                case ID_SIZE_ENABLE:
                case ID_FILL_BACKGROUND:
                    changed(true); break;
                case ID_ALL: setAllChecked(true); break;
                case ID_NONE: setAllChecked(false); break;
                case ID_UP: moveSelected(-1); break;
                case ID_DOWN: moveSelected(1); break;
                case ID_SETUP_SET:
                    status(std::wstring(L"Hover the ") + calibNames[calibTarget] + L" and press F6.");
                    break;
                case ID_SETUP_GUIDE:
                    guiding = true; guideStep = 0;
                    status(L"Guided setup: hover each spot and press F6. Esc cancels.");
                    updateControls();
                    break;
                case ID_TEST: startTest(); break;
                case ID_LAYER_SIZE_CLEAR: {
                    int sel = selectedLayer();
                    if (sel >= 0 && sel < int(layerUi.size())) {
                        layerUi[sel].size = -1;
                        refreshList();
                        changed(false);
                        status(L"Selected layer uses the global marker size again.");
                    } else status(L"Select a layer first.");
                    break;
                }
                case ID_BAND_ADD: {
                    if (bands.size() < 8) {
                        // Split the widest band in two.
                        size_t w = 0;
                        for (size_t i = 1; i < bands.size(); ++i)
                            if (bands[i].to - bands[i].from > bands[w].to - bands[w].from) w = i;
                        cd::Band b = bands[w];
                        if (b.to - b.from >= 1) {
                            int mid = (b.from + b.to) / 2;
                            bands[w] = {mid + 1, b.to};
                            bands.insert(bands.begin() + w + 1, {b.from, mid});
                        }
                        bandCount = int(bands.size());
                        SendMessageW(ctl(ID_BANDS), CB_SETCURSEL, bandCount - 2, 0);
                        changed(true);
                    }
                    break;
                }
                case ID_BAND_REMOVE: {
                    if (bands.size() > 2) {
                        int sel = selectedLayer();
                        if (sel < 0 || sel >= int(bands.size())) sel = int(bands.size()) - 1;
                        // Merge into the neighbour above (lighter) when possible.
                        size_t nb = sel > 0 ? size_t(sel - 1) : size_t(sel + 1);
                        bands[nb].from = std::min(bands[nb].from, bands[sel].from);
                        bands[nb].to = std::max(bands[nb].to, bands[sel].to);
                        bands.erase(bands.begin() + sel);
                        bandCount = int(bands.size());
                        SendMessageW(ctl(ID_BANDS), CB_SETCURSEL, bandCount - 2, 0);
                        changed(true);
                    }
                    break;
                }
                case ID_BAND_APPLY: {
                    int sel = selectedLayer();
                    if (sel >= 0 && sel < int(bands.size())) {
                        int f = std::clamp(editInt(ID_BAND_FROM, bands[sel].from), 0, 255);
                        int t = std::clamp(editInt(ID_BAND_TO, bands[sel].to), 0, 255);
                        if (f > t) std::swap(f, t);
                        bands[sel] = {f, t};
                        changed(true);
                    } else status(L"Select a band in the layer list first.");
                    break;
                }
                case ID_SPACING_MANUAL:
                    spacingManual = checked(ID_SPACING_MANUAL);
                    changed(true);
                    break;
                case ID_LAYER_SIZE_USE: {
                    int sel = selectedLayer();
                    if (sel >= 0) {
                        layerUi[sel].size = comboSize(ID_LAYER_SIZE, layerSizeChoice);
                        refreshList();
                        changed(false);
                        status(L"Layer size set to " + std::to_wstring(layerUi[sel].size) + L". Use Global to undo.");
                    } else status(L"Select a layer first.");
                    break;
                }
            }
            return 0;
        }
        case WM_HSCROLL:
            if (!busy && !pendingStart && lp) {
                int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
                if (id == ID_COLORS) {
                    colorCount = std::clamp(slider(ID_COLORS), 2, 16);
                    syncColorCount(true);
                    if (!iniPath.empty()) iniPut(L"StrawDrawAuto", L"Colors", colorCount);
                    changed(true);
                } else if (id == ID_EDGE || id == ID_THRESHOLD || id == ID_SPACING) changed(true);
                else if (id == ID_DELAY) { setup.delayMs = slider(ID_DELAY); updateControls(); }
                else updateControls();
            }
            return 0;
        case WM_DETECT_DONE: {
            std::unique_ptr<cda::Detection> d(reinterpret_cast<cda::Detection*>(lp));
            if (detectThread.joinable()) detectThread.join();
            bool thenStart = detectThenStart;
            detectThenStart = false;
            resolveDetectionRange(*d);
            writeDetectionLog(*d);
            if (d->hwnd) browserWnd = static_cast<HWND>(d->hwnd);
            if (d->uiaOk && (d->canvas.found || d->slider.found || d->wheel.found)) {
                lastDet = *d;
                haveDet = true;
                applyDetection(lastDet);
                saveDetection();
                changed(true);
            }
            updateDetectPanel();
            status(d->message);
            updateControls();
            if (thenStart) {
                if (d->canvas.found || validRect()) { skipAutoOnce = true; startDrawing(); }
                else status(d->message + L" The drawing area is not set, so drawing did not start.");
            }
            return 0;
        }
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            if (!busy && !pendingStart && !pickerWnd && !modal) {
                UINT n = DragQueryFileW(drop, 0, nullptr, 0);
                if (n) {
                    std::wstring path(size_t(n) + 1, L'\0');
                    DragQueryFileW(drop, 0, path.data(), n + 1);
                    path.resize(n);
                    openImage(fs::path(path));
                }
            }
            DragFinish(drop);
            return 0;
        }
        case WM_TIMER:
            if (wp == TIMER_DEBOUNCE) submitJob(false);
            else if (wp == TIMER_POLL) { pollKeys(); refreshDrawing(); }
            return 0;
        case WM_WORKER:
            receiveWorker();
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_CLOSE:
            if (busy) requestStop();
            saveSettings();
            shutdown();
            if (pickerWnd) { DestroyWindow(pickerWnd); pickerWnd = nullptr; }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            KillTimer(h, TIMER_POLL);
            KillTimer(h, TIMER_DEBOUNCE);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
}  // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetUnhandledExceptionFilter(unhandled);
    std::set_terminate([] {
        crashRelease();
        TerminateProcess(GetCurrentProcess(), 3);
        std::abort();
    });
    instance = hInstance;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);
    timerActive = timeBeginPeriod(1) == TIMERR_NOERROR;
    int resultCode = 0;
    try {
        iniPath = strawSettings(executableDir(), L"Auto");
        sdtheme::load(iniPath, L"StrawDrawAuto");
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = mainProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wc.lpszClassName = L"StrawDrawAutoMain";
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Could not register the main window.");
        wc.hbrBackground = nullptr;
        wc.lpfnWndProc = previewProc;
        wc.lpszClassName = L"StrawDrawPreview";
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Could not register the preview panel.");
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpfnWndProc = pickerProc;
        wc.lpszClassName = L"StrawDrawPicker";
        if (!RegisterClassExW(&wc)) throw std::runtime_error("Could not register the corner picker.");

        workerThread = std::thread(workerLoop);
        watchdogThread = std::thread([] {
            while (!watchdogQuit.load()) {
                {
                    std::lock_guard<std::mutex> lock(sessionMutex);
                    if (drawingActive.load() && !stopped.load() && down(VK_ESCAPE) && !ignoreEscape.load())
                        requestStop();
                }
                Sleep(5);
            }
        });

        UINT systemDpi = GetDpiForSystem();
        if (systemDpi) dpi = systemDpi;
        DWORD ex = WS_EX_ACCEPTFILES | WS_EX_CONTROLPARENT;
        RECT r{0, 0, S(CLIENT_W), S(CLIENT_H)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, ex, dpi);
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int width = std::min(int(r.right - r.left), int(work.right - work.left));
        int height = std::min(int(r.bottom - r.top), int(work.bottom - work.top));
        int x = work.left + std::max(0, (int(work.right - work.left) - width) / 2);
        int y = work.top + std::max(0, (int(work.bottom - work.top) - height) / 2);
        HWND h = CreateWindowExW(ex, L"StrawDrawAutoMain", L"StrawDraw Auto",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height, nullptr, nullptr, instance, nullptr);
        if (!h) throw std::runtime_error("Could not create the main window.");
        ShowWindow(h, show);
        UpdateWindow(h);
        SetTimer(h, TIMER_POLL, 15, nullptr);
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            if (argc > 1) openImage(fs::path(argv[1]));
            LocalFree(argv);
        }
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if ((msg.message == WM_KEYDOWN || msg.message == WM_KEYUP || msg.message == WM_CHAR) &&
                msg.wParam == VK_RETURN && msg.hwnd == ctl(ID_COLOR_COUNT)) {
                if (msg.message == WM_KEYDOWN) {
                    commitColorCount();
                    SendMessageW(msg.hwnd, EM_SETSEL, 0, -1);
                }
                continue;
            }
            if (!pickerWnd && IsDialogMessageW(h, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    } catch (const std::exception& e) {
        if (busy) requestStop();
        auto msg = wide(e.what());
        MessageBoxW(mainWnd, msg.c_str(), L"StrawDraw Auto", MB_OK | MB_ICONERROR);
        resultCode = 1;
    }
    shutdown();
    if (timerActive.exchange(false)) timeEndPeriod(1);
    if (SUCCEEDED(hr)) CoUninitialize();
    return resultCode;
}
