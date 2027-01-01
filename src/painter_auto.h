#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <objbase.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include "core.h"
#include <thread>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {
struct Abort : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::mutex inputMutex;
std::atomic<bool> stopped{false};
std::atomic<bool> timerActive{false};
std::atomic<bool> pauseRequested{false};
std::atomic<bool> isPaused{false};
std::atomic<int> countdown{0};
std::atomic<int> progressValue{0};
std::atomic<int> etaMs{0};
std::atomic<bool> resumeRequested{false};   // F10 / Resume while waiting between layers
std::atomic<bool> waitingForUser{false};
std::atomic<bool> ignoreEscape{false};      // set while we send Esc ourselves
std::atomic<int> currentLayer{-1};

bool down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool sendMouse(DWORD flags, LONG x = 0, LONG y = 0) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = x;
    in.mi.dy = y;
    in.mi.dwFlags = flags;
    return SendInput(1, &in, sizeof(INPUT)) == 1;
}

bool releaseMouse() {
    std::lock_guard<std::mutex> lock(inputMutex);
    bool ok = sendMouse(MOUSEEVENTF_LEFTUP);
    if (!ok) ok = sendMouse(MOUSEEVENTF_LEFTUP);
    return ok;
}

[[noreturn]] void emergencyExit(const char* message, UINT code) {
    {
        std::lock_guard<std::mutex> lock(inputMutex);
        stopped.store(true);
        for (int i = 0; i < 3; ++i)
            if (sendMouse(MOUSEEVENTF_LEFTUP)) break;
    }
    if (timerActive.exchange(false)) timeEndPeriod(1);
    (void)message;
    TerminateProcess(GetCurrentProcess(), code);
    ExitProcess(code);
}

void requestStop() {
    std::lock_guard<std::mutex> lock(inputMutex);
    stopped.store(true);
    sendMouse(MOUSEEVENTF_LEFTUP);
}

struct Key {
    int vk;
    bool previous;
    explicit Key(int v) : vk(v), previous(down(v)) {}
    bool pressed() {
        bool now = down(vk);
        bool hit = now && !previous;
        previous = now;
        return hit;
    }
};

void checkEscape() {
    if (stopped.load() || (down(VK_ESCAPE) && !ignoreEscape.load())) throw Abort("Stopped.");
}

cd::Point cursor() {
    POINT p{};
    if (!GetCursorPos(&p)) throw std::runtime_error("Could not read the mouse position.");
    return {int(p.x), int(p.y)};
}

fs::path executableDir() {
    std::vector<wchar_t> buf(32768);
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    if (!n || n >= buf.size()) throw std::runtime_error("Could not find the program folder.");
    return fs::path(std::wstring(buf.data(), n)).parent_path();
}

std::string duration(double ms) {
    long long sec = std::max(0LL, (long long)std::llround(ms / 1000.0));
    std::ostringstream o;
    if (sec >= 3600) o << sec / 3600 << "h " << (sec % 3600) / 60 << "m ";
    if (sec >= 60) o << (sec % 60) / 60 << "m ";
    o << sec % 60 << "s";
    return o.str();
}

struct Desktop {
    int x, y, w, h;
    bool operator!=(const Desktop& o) const { return x != o.x || y != o.y || w != o.w || h != o.h; }
};

Desktop desktop() {
    return {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

double distance(cd::Point a, cd::Point b) {
    return std::hypot(double(a.x) - b.x, double(a.y) - b.y);
}

LONG absolute(int p, int origin, int size) {
    // Aim at the center of the physical pixel.
    long long v = ((long long)(p - origin) * 65536LL + 32768LL) / size;
    return LONG(std::clamp(v, 0LL, 65535LL));
}


class Painter {
public:
    explicit Painter(cd::Speed speed) : speed(speed), t(cd::timing(speed)), screen(desktop()), pauseKey('P') {
        if (screen.w <= 0 || screen.h <= 0) throw std::runtime_error("Invalid desktop size.");
    }
    ~Painter() { releaseMouse(); }

    void check() {
        checkEscape();
        if (desktop() != screen) throw Abort("Display layout changed. Drawing stopped.");
        checkMouse();
        bool keyPause = pauseKey.pressed();
        if (pauseRequested.exchange(false) || keyPause) pause();
    }

    void draw(const cd::Drawing& d, cd::Point origin, bool doCountdown = true) {
        for (int i = doCountdown ? 3 : 0; i >= 1; --i) {
            countdown.store(i);
            wait(1000);
        }
        countdown.store(0);
        if (down(VK_LBUTTON) || down(VK_RBUTTON))
            throw Abort("A mouse button was already held down. Drawing stopped.");

        t = cd::drawingTiming(d, speed);
        bool layered = d.marker > 0;
        total = cd::estimateMs(d, speed);
        started = Clock::now();
        drawing = true;
        report(true);
        for (const auto& s : d.strokes) {
            if (s.empty()) continue;
            check();
            cd::Point start{origin.x + s.front().x, origin.y + s.front().y};
            move(start);
            tracking = true;
            wait(t.travelMs);

            // Make sure the cursor reached the canvas before pressing the button.
            double tolerance = layered ? 1.5 : 8.0;
            if (distance(cursor(), start) > tolerance) {
                move(start);
                wait(t.travelMs + 10);
                if (distance(cursor(), start) > tolerance) {
                    if (!layered || distance(cursor(), start) > 8)
                        throw Abort("The cursor did not reach the start of the stroke. Drawing stopped.");
                    // Tolerate a small remaining offset only after one more positioning attempt.
                    move(start);
                    wait(t.travelMs + 10);
                    if (distance(cursor(), start) > 8)
                        throw Abort("The cursor did not reach the start of the stroke. Drawing stopped.");
                }
            }
            press();
            wait(t.buttonMs);
            done += t.travelMs + t.buttonMs;

            // Some canvases paint only on pointer movement. Give isolated dots a tiny
            // movement while the button is held, staying inside the drawing area.
            if (layered && (s.size() == 1 || std::all_of(s.begin(), s.end(), [&](cd::Point p) { return p == s.front(); }))) {
                cd::Point q = start;
                if (s.front().x + 1 < d.areaW) q.x += 1;
                else if (s.front().x > 0) q.x -= 1;
                if (q != start && q.x >= screen.x && q.x < screen.x + screen.w) {
                    check();
                    move(q);
                    wait(t.stepMs);
                    check();
                    move(start);
                    wait(t.stepMs);
                }
            }

            for (size_t i = 1; i < s.size(); ++i) {
                cd::Point a{origin.x + s[i - 1].x, origin.y + s[i - 1].y};
                cd::Point b{origin.x + s[i].x, origin.y + s[i].y};
                for (cd::Point p : cd::interpolate(a, b, t.stepPx)) {
                    check();
                    move(p);
                    wait(t.stepMs);
                    done += t.stepMs;
                    report(false);
                }
            }
            check();
            if (layered) {
                cd::Point end{origin.x + s.back().x, origin.y + s.back().y};
                if (cursor() != end) move(end);
                wait(5);  // let the final movement register before releasing
                done += 5;
            }
            if (!releaseMouse()) throw std::runtime_error("Windows rejected the mouse release.");
            buttonDown = false;
            wait(t.buttonMs);
            done += t.buttonMs;
            report(false);
        }
        releaseMouse();
        tracking = false;
        done = total;
        report(true);
    }

private:
    cd::Speed speed;
    cd::Timing t;
    Desktop screen;
    Key pauseKey;
    bool tracking = false;
    bool buttonDown = false;
    bool drawing = false;
    cd::Point expected;
    struct Sample { cd::Point p; Clock::time_point at; };
    std::deque<Sample> history;
    Clock::time_point started = Clock::now();
    Clock::time_point lastTitle = Clock::now() - std::chrono::seconds(1);
    double pausedMs = 0, total = 0, done = 0;

    void report(bool force) {
        auto now = Clock::now();
        if (!force && now - lastTitle < std::chrono::milliseconds(250)) return;
        lastTitle = now;
        double frac = total > 0 ? std::clamp(done / total, 0.0, 1.0) : 1.0;
        double elapsed = std::chrono::duration<double, std::milli>(now - started).count() - pausedMs;
        double eta = frac > 0.01 ? elapsed * (1.0 - frac) / frac : total - done;
        progressValue.store(int(frac * 1000));
        etaMs.store(int(std::clamp(eta, 0.0, 2147483000.0)));
    }

    void checkMouse() {
        if (!tracking) return;
        cd::Point actual = cursor();
        constexpr double limit = 100.0;
        if (distance(actual, expected) <= limit) return;
        auto now = Clock::now();
        for (const auto& s : history)
            if (now - s.at <= std::chrono::milliseconds(120) && distance(actual, s.p) <= limit)
                return;
        releaseMouse();
        buttonDown = false;
        throw Abort("Mouse moved away from the drawing position. Drawing stopped.");
    }

    void move(cd::Point p) {
        if (p.x < screen.x || p.y < screen.y || p.x >= screen.x + screen.w || p.y >= screen.y + screen.h)
            throw Abort("A drawing point is outside the desktop.");
        auto now = Clock::now();
        while (!history.empty() && now - history.front().at > std::chrono::milliseconds(120))
            history.pop_front();
        if (tracking) history.push_back({expected, now});
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (stopped.load()) throw Abort("Aborted.");
            if (!sendMouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                           absolute(p.x, screen.x, screen.w), absolute(p.y, screen.y, screen.h)))
                throw std::runtime_error("Windows rejected mouse input. Make sure the drawing app is not running as administrator.");
        }
        expected = p;
    }

    void press() {
        POINT pt{expected.x, expected.y};
        HWND under = WindowFromPoint(pt);
        DWORD pid = 0;
        if (under) GetWindowThreadProcessId(under, &pid);
        if (pid == GetCurrentProcessId())
            throw Abort("StrawDraw is covering the drawing area. Move its window and try again.");
        std::lock_guard<std::mutex> lock(inputMutex);
        if (stopped.load() || down(VK_ESCAPE)) throw Abort("Aborted.");
        buttonDown = true;
        if (!sendMouse(MOUSEEVENTF_LEFTDOWN))
            throw std::runtime_error("Windows rejected mouse input.");
    }

    void wait(int ms) {
        while (ms > 0) {
            check();
            if (drawing) report(false);
            int chunk = std::min(ms, 10);
            Sleep(DWORD(chunk));
            ms -= chunk;
        }
        check();
    }

    void pause() {
        bool resumeButton = buttonDown;
        if (!releaseMouse()) throw std::runtime_error("Windows rejected the mouse release.");
        buttonDown = false;
        auto begin = Clock::now();
        isPaused.store(true);
        while (true) {
            checkEscape();
            if (desktop() != screen) throw Abort("Display layout changed. Drawing stopped.");
            bool keyPause = pauseKey.pressed();
            if (pauseRequested.exchange(false) || keyPause) break;
            Sleep(10);
        }
        isPaused.store(false);
        if (tracking) {
            cd::Point target = expected;
            tracking = false;
            move(target);
            Sleep(DWORD(t.travelMs));
            checkEscape();
            tracking = true;
            history.clear();
            checkMouse();
            if (distance(cursor(), target) > 8)
                throw Abort("The cursor did not return to the drawing position.");
            if (resumeButton) {
                press();
                Sleep(DWORD(t.buttonMs));
            }
        }
        pausedMs += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        if (drawing) report(true);
    }
};

// ---------------------------------------------------------------------------
// Input helpers for the layers edition: clicks, drags and typing.

struct ForegroundGuard {
    HWND root = nullptr;
    mutable bool allowColorPopup = false;
    void capture() {
        HWND f = GetForegroundWindow();
        root = f ? GetAncestor(f, GA_ROOT) : nullptr;
    }
    void captureUnder(cd::Point p) {
        HWND w = WindowFromPoint(POINT{p.x, p.y});
        root = w ? GetAncestor(w, GA_ROOT) : nullptr;
    }
    bool changed() const {
        if (!root) return false;
        HWND f = GetForegroundWindow();
        if (!f) return true;
        HWND fr = GetAncestor(f, GA_ROOT);
        if (fr == root) return false;
        if (allowColorPopup && fr) {
            // The browser's native color picker is a separate window of the same process.
            DWORD browserPid = 0, pid = 0;
            GetWindowThreadProcessId(root, &browserPid);
            GetWindowThreadProcessId(fr, &pid);
            if (browserPid && browserPid == pid) {
                HWND owner = GetWindow(fr, GW_OWNER);
                for (int i = 0; owner && i < 10; ++i, owner = GetWindow(owner, GW_OWNER))
                    if (owner == root || GetAncestor(owner, GA_ROOT) == root) return false;
                wchar_t cls[128]{};
                GetClassNameW(fr, cls, 127);
                LONG_PTR style = GetWindowLongPtrW(fr, GWL_STYLE);
                RECT r{};
                GetWindowRect(fr, &r);
                if (wcsncmp(cls, L"Chrome_WidgetWin_", 17) == 0 && (style & WS_POPUP) &&
                    GetWindowTextLengthW(fr) <= 24 && r.right - r.left <= 1000 && r.bottom - r.top <= 1000)
                    return false;
            }
        }
        return true;
    }
    // Brings the captured window (the browser) to the front. Needed when Start was
    // clicked in our own window, which stays active until something clicks the page.
    bool focus() const {
        if (!root || !changed()) return true;
        HWND f = GetForegroundWindow();
        DWORD fgThread = f ? GetWindowThreadProcessId(f, nullptr) : 0;
        DWORD self = GetCurrentThreadId();
        bool attached = fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE);
        if (IsIconic(root)) ShowWindow(root, SW_RESTORE);
        BringWindowToTop(root);
        SetForegroundWindow(root);
        if (attached) AttachThreadInput(self, fgThread, FALSE);
        for (int i = 0; i < 30 && changed(); ++i) Sleep(10);
        return !changed();
    }
    void captureAndFocus(cd::Point p) {
        captureUnder(p);
        if (!focus()) throw Abort("Couldn't bring the browser to the front. Click the browser once during the countdown and try again.");
    }
};

class Input {
public:
    Input() : screen(desktop()) {}

    void check() {
        checkEscape();
        if (desktop() != screen) throw Abort("Display layout changed. Drawing stopped.");
    }

    void wait(int ms) {
        while (ms > 0) {
            check();
            int chunk = std::min(ms, 10);
            Sleep(DWORD(chunk));
            ms -= chunk;
        }
        check();
    }

    void moveTo(cd::Point p) {
        check();
        if (p.x < screen.x || p.y < screen.y || p.x >= screen.x + screen.w || p.y >= screen.y + screen.h)
            throw Abort("A calibrated point is outside the desktop.");
        std::lock_guard<std::mutex> lock(inputMutex);
        if (stopped.load()) throw Abort("Stopped.");
        if (!sendMouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                       absolute(p.x, screen.x, screen.w), absolute(p.y, screen.y, screen.h)))
            throw std::runtime_error("Windows rejected mouse input.");
    }

    void ensureNotOurs(cd::Point p) {
        HWND under = WindowFromPoint(POINT{p.x, p.y});
        DWORD pid = 0;
        if (under) GetWindowThreadProcessId(under, &pid);
        if (pid == GetCurrentProcessId())
            throw Abort("StrawDraw Layers is covering a click point. Move its window and try again.");
    }

    void click(cd::Point p, int settleMs) {
        ensureNotOurs(p);
        moveTo(p);
        wait(std::max(30, settleMs / 2));
        if (distance(cursor(), p) > 6) {
            moveTo(p);
            wait(40);
        }
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (stopped.load()) throw Abort("Stopped.");
            if (!sendMouse(MOUSEEVENTF_LEFTDOWN)) throw std::runtime_error("Windows rejected mouse input.");
        }
        wait(40);
        if (!releaseMouse()) throw std::runtime_error("Windows rejected the mouse release.");
        wait(settleMs);
    }

    void drag(cd::Point a, cd::Point b, int stepMs) {
        ensureNotOurs(a);
        moveTo(a);
        wait(60);
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (stopped.load()) throw Abort("Stopped.");
            if (!sendMouse(MOUSEEVENTF_LEFTDOWN)) throw std::runtime_error("Windows rejected mouse input.");
        }
        wait(60);
        for (cd::Point p : cd::interpolate(a, b, 4)) {
            check();
            moveTo(p);
            wait(std::max(2, stepMs));
        }
        moveTo(b);
        wait(60);
        releaseMouse();
        wait(80);
    }

    static bool sendKey(WORD vk, bool up, bool unicode = false) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        if (unicode) {
            in.ki.wScan = vk;
            in.ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
        } else {
            in.ki.wVk = vk;
            in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        }
        return SendInput(1, &in, sizeof(in)) == 1;
    }

    void tap(WORD vk, int gapMs) {
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (stopped.load()) throw Abort("Stopped.");
            sendKey(vk, false);
            sendKey(vk, true);
        }
        wait(gapMs);
    }

    void ctrlA(int gapMs) {
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            if (stopped.load()) throw Abort("Stopped.");
            sendKey(VK_CONTROL, false);
            sendKey('A', false);
            sendKey('A', true);
            sendKey(VK_CONTROL, true);
        }
        wait(gapMs);
    }

    // Only digits are ever typed.
    void typeDigits(const std::string& digits, int gapMs) {
        for (char c : digits) {
            if (c < '0' || c > '9') throw std::runtime_error("Refusing to type a non-digit.");
            {
                std::lock_guard<std::mutex> lock(inputMutex);
                if (stopped.load()) throw Abort("Stopped.");
                sendKey(WORD(c), false, true);
                sendKey(WORD(c), true, true);
            }
            wait(gapMs);
        }
    }

    void sendEscape(int gapMs) {
        ignoreEscape.store(true);
        {
            std::lock_guard<std::mutex> lock(inputMutex);
            sendKey(VK_ESCAPE, false);
            sendKey(VK_ESCAPE, true);
        }
        Sleep(DWORD(std::max(60, gapMs)));
        // Wait until the injected key is released before watching Esc again.
        for (int i = 0; i < 50 && down(VK_ESCAPE); ++i) Sleep(10);
        ignoreEscape.store(false);
        wait(gapMs);
    }

    static void releaseHeldKeys() {
        std::lock_guard<std::mutex> lock(inputMutex);
        sendKey(VK_CONTROL, true);
        sendKey('A', true);
    }

private:
    Desktop screen;
};

enum class CloseMethod { ClickWheel = 0, PressEsc = 1, ClickPoint = 2 };
enum class CommitKey { Tab = 0, Enter = 1 };

struct ColorSetup {
    bool hasWheel = false, hasR = false, hasG = false, hasB = false, hasClose = false;
    cd::Point wheel, r, g, b, close;
    bool hasSizeL = false, hasSizeR = false;
    cd::Point sizeL, sizeR;
    CloseMethod closeMethod = CloseMethod::ClickWheel;
    CommitKey commit = CommitKey::Tab;
    int delayMs = 250;     // after opening/closing the picker
    int keyMs = 40;        // between keystrokes
    int markerMin = 2, markerMax = 12, markerStep = 2;
    bool complete() const { return hasWheel && hasR && hasG && hasB && (closeMethod != CloseMethod::ClickPoint || hasClose); }
};

struct ColorPopupScope {
    const ForegroundGuard& fg;
    bool previous;
    explicit ColorPopupScope(const ForegroundGuard& f) : fg(f), previous(f.allowColorPopup) { fg.allowColorPopup = true; }
    ~ColorPopupScope() { fg.allowColorPopup = previous; }
};

// Sets the site's color through the calibrated picker. Throws Abort on Esc or focus change.
inline void setSiteColor(Input& in, const ColorSetup& cs, int r, int g, int b, const ForegroundGuard& fg) {
    auto guard = [&] {
        in.check();
        if (fg.changed()) throw Abort("The active window changed during the color change. Drawing stopped.");
    };
    if (!cs.complete()) throw std::runtime_error("Color picker positions are not fully set.");
    guard();
    ColorPopupScope popupScope(fg);
    in.click(cs.wheel, cs.delayMs);
    const cd::Point boxes[3] = {cs.r, cs.g, cs.b};
    const int values[3] = {std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255)};
    for (int i = 0; i < 3; ++i) {
        guard();
        in.click(boxes[i], cs.keyMs * 2);
        guard();
        in.ctrlA(cs.keyMs);
        in.typeDigits(std::to_string(values[i]), cs.keyMs);
        guard();
        in.tap(cs.commit == CommitKey::Enter ? VK_RETURN : VK_TAB, cs.keyMs * 2);
    }
    guard();
    bool coveredByPopup = false;
    if (cs.closeMethod == CloseMethod::ClickWheel && fg.root) {
        HWND under = WindowFromPoint(POINT{cs.wheel.x, cs.wheel.y});
        HWND top = under ? GetAncestor(under, GA_ROOT) : nullptr;
        if (top && top != fg.root) {
            DWORD a = 0, b = 0;
            GetWindowThreadProcessId(fg.root, &a);
            GetWindowThreadProcessId(top, &b);
            coveredByPopup = a && a == b;
        }
    }
    if (coveredByPopup) in.sendEscape(cs.delayMs);
    else if (cs.closeMethod == CloseMethod::ClickWheel) in.click(cs.wheel, cs.delayMs);
    else if (cs.closeMethod == CloseMethod::PressEsc) in.sendEscape(cs.delayMs);
    else in.click(cs.close, cs.delayMs);
    guard();
}

inline void setSiteSize(Input& in, const ColorSetup& cs, int size, const ForegroundGuard& fg) {
    if (!cs.hasSizeL || !cs.hasSizeR) throw std::runtime_error("Marker size slider ends are not set.");
    auto guard = [&] {
        in.check();
        if (fg.changed()) throw Abort("The active window changed while setting the marker size. Drawing stopped.");
    };
    guard();
    cd::Point a = cs.sizeL, b = cs.sizeR;
    // Clicking only focuses the native range control. Real key events then set the value,
    // so the page receives the input and change events it uses to update its line width.
    cd::Point middle{(a.x + b.x) / 2, (a.y + b.y) / 2};
    in.wait(80);  // let the previous stroke's release land first (matters on Max)
    in.click(middle, std::max(150, cs.keyMs * 3));
    guard();

    auto key = [&](WORD vk) {
        guard();
        INPUT downIn{};
        downIn.type = INPUT_KEYBOARD;
        downIn.ki.wVk = vk;
        downIn.ki.wScan = WORD(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        downIn.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
        INPUT upIn = downIn;
        upIn.ki.dwFlags |= KEYEVENTF_KEYUP;
        if (SendInput(1, &downIn, sizeof(INPUT)) != 1)
            throw std::runtime_error("Windows rejected the marker size key.");
        Sleep(DWORD(std::max(15, cs.keyMs / 2)));
        UINT sent = SendInput(1, &upIn, sizeof(INPUT));
        if (sent != 1) sent = SendInput(1, &upIn, sizeof(INPUT));
        if (sent != 1) throw std::runtime_error("Windows rejected the marker size key release.");
        in.wait(std::max(20, cs.keyMs));
        guard();
    };
    int lo = std::min(cs.markerMin, cs.markerMax), hi = std::max(cs.markerMin, cs.markerMax);
    int step = std::max(1, cs.markerStep);
    int target = std::clamp(size, lo, hi);
    int presses = int(std::lround(double(target - lo) / step));
    // Walk to the minimum with Left presses instead of Home: if the click ever fails to
    // focus the slider, Home would scroll the page to the top and shift the drawing.
    int full = int(std::lround(double(hi - lo) / step));
    for (int i = 0; i < full; ++i) key(VK_LEFT);
    for (int i = 0; i < presses; ++i) key(VK_RIGHT);
    in.wait(60);
    guard();
    // The next press on the canvas returns focus to the canvas.
}

}  // namespace
