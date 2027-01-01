// Pure detection logic for StrawDraw Auto. No Windows dependencies, unit-tested on Linux.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace cda {

struct Box {
    int l = 0, t = 0, r = 0, b = 0;
    int w() const { return r - l; }
    int h() const { return b - t; }
    int cx() const { return (l + r) / 2; }
    int cy() const { return (t + b) / 2; }
    bool empty() const { return r <= l || b <= t; }
    bool contains(int x, int y) const { return x >= l && x < r && y >= t && y < b; }
    bool containsBox(const Box& o) const { return o.l >= l && o.t >= t && o.r <= r && o.b <= b; }
};

enum class Kind { Other, Slider, Button, Image, Custom, Group, Edit, Spinner, Text, Document, Pane };

struct Elem {
    int index = 0;        // index in the element list (also used to reach the live UIA element)
    Kind kind = Kind::Other;
    std::string name, automationId, className, tag;  // tag: HTML tag if known (e.g. "canvas")
    Box box;
    int parent = -1;      // index of parent in the list, -1 if unknown
    bool enabled = true;
    bool offscreen = false;
    int controlType = 0;
    int depth = 0;
};

constexpr int kMaxWalkDepth = 250;
constexpr int kMaxWalkElements = 60000;

inline std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool has(const std::string& hay, const char* needle) { return lower(hay).find(needle) != std::string::npos; }

// Gap between two boxes (0 if they touch or overlap).
inline double boxGap(const Box& a, const Box& b) {
    int dx = std::max({0, a.l - b.r, b.l - a.r});
    int dy = std::max({0, a.t - b.b, b.t - a.b});
    return std::sqrt(double(dx) * dx + double(dy) * dy);
}

inline bool isAncestor(const std::vector<Elem>& els, int ancestor, int node) {
    int guard = 0;
    for (int p = node >= 0 && node < int(els.size()) ? els[node].parent : -1; p >= 0 && guard < 300; p = els[p].parent, ++guard)
        if (p == ancestor) return true;
    return false;
}

// True if the element has a usable box and is on screen, or is flagged off-screen but
// lies inside the browser's client area (Chrome sometimes flags thin elements as off-screen).
inline bool usableInClient(const Elem& e, const Box& client) {
    if (e.box.empty()) return false;
    if (!e.offscreen) return true;
    return !client.empty() && client.contains(e.box.cx(), e.box.cy());
}

inline Box defaultClient(const std::vector<Elem>& els, const Box& client) {
    if (!client.empty()) return client;
    if (!els.empty() && els[0].parent < 0) return els[0].box;
    return {};
}

// 2 = Strawpage size control (itself or an ancestor has class canvSizing),
// 1 = parent is a toolbox, 0 = generic.
inline int sliderPriority(const std::vector<Elem>& els, int idx) {
    if (idx < 0 || idx >= int(els.size())) return 0;
    if (has(els[idx].className, "canvsizing")) return 2;
    int guard = 0;
    for (int p = els[idx].parent; p >= 0 && p < int(els.size()) && guard < 300; p = els[p].parent, ++guard)
        if (has(els[p].className, "canvsizing")) return 2;
    int p = els[idx].parent;
    if (p >= 0 && p < int(els.size()) && has(els[p].className, "toolbox")) return 1;
    if (has(els[idx].automationId, "canvsizing")) return 2;
    return 0;
}

// Picks the size slider: strongly prefers the Strawpage slider inside canvSizing/toolbox.
// If no slider is found, falls back to a div with class canvSizing.
inline int chooseSlider(const std::vector<Elem>& els, const Box& clientArea = {}) {
    Box client = defaultClient(els, clientArea);
    int best = -1;
    double bestScore = -1e18;
    int fallback = -1;
    double fallbackScore = -1e18;
    for (const Elem& e : els) {
        if (!usableInClient(e, client)) continue;
        if (e.kind == Kind::Slider) {
            int pri = sliderPriority(els, e.index);
            if (pri == 0 && e.box.w() < e.box.h()) continue;  // vertical slider
            double score = std::min(e.box.w(), 5000);
            if (pri == 2) score += 100000;
            else if (pri == 1) score += 50000;
            else if (has(e.name, "size")) score += 10000;
            if (!e.offscreen) score += 1;
            if (score > bestScore) { bestScore = score; best = e.index; }
        } else if (has(e.className, "canvsizing")) {
            double score = (!e.offscreen ? 100000 : 0);
            // Prefer the outermost canvSizing container only as a tie-breaker; first one wins mostly.
            if (fallback < 0 || score > fallbackScore) { fallback = e.index; fallbackScore = score; }
        }
    }
    if (best >= 0 && sliderPriority(els, best) > 0) return best;
    // A specific canvSizing container is better than an unrelated generic slider.
    if (fallback >= 0) return fallback;
    return best;
}

// The toolbox: nearest ancestor of the slider that also contains other controls, or the slider itself.
inline Box toolboxBox(const std::vector<Elem>& els, int slider) {
    if (slider < 0) return {};
    Box tb = els[slider].box;
    int p = els[slider].parent;
    for (int guard = 0; p >= 0 && guard < 6; ++guard, p = els[p].parent) {
        const Box& b = els[p].box;
        if (b.empty()) continue;
        // Stop climbing once the ancestor is much larger than a toolbox (the page/document).
        if (b.w() > std::max(600, tb.w() * 6) || b.h() > std::max(400, tb.h() * 12)) break;
        tb = b;
    }
    return tb;
}

struct CanvasChoice { int index = -1; double score = 0; };

inline bool classToken(const std::string& classes, const char* token) {
    std::string s = lower(classes);
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        if (s.substr(i, j - i) == token) return true;
        i = j;
    }
    return false;
}

inline bool excludedCanvasPart(const std::vector<Elem>& els, int idx) {
    for (int p = idx, guard = 0; p >= 0 && p < int(els.size()) && guard < 300; p = els[p].parent, ++guard) {
        const Elem& e = els[p];
        for (const std::string* v : {&e.className, &e.automationId})
            if (has(*v, "completioncasso") || has(*v, "sendpicasso")) return true;
    }
    return false;
}

inline int findToolboxIndex(const std::vector<Elem>& els, int slider) {
    if (slider >= 0 && slider < int(els.size())) {
        for (int p = slider, guard = 0; p >= 0 && p < int(els.size()) && guard < 300; p = els[p].parent, ++guard)
            if (has(els[p].className, "toolbox")) return p;
    } else {
        for (const Elem& e : els)
            if (has(e.className, "toolbox")) return e.index;
    }
    return -1;
}

// Chooses the drawing canvas. Strawpage exposes its drawing area as class "picasso".
// Otherwise prefers a sibling or nearby descendant below the toolbox, then generic candidates.
inline CanvasChoice chooseCanvas(const std::vector<Elem>& els, int slider, const Box& window) {
    CanvasChoice best;
    best.score = -1e18;
    int toolbox = findToolboxIndex(els, slider);
    int container = toolbox >= 0 ? els[toolbox].parent : -1;
    if (container < 0 || container >= int(els.size())) container = -1;
    Box tb = toolbox >= 0 ? els[toolbox].box : (slider >= 0 ? toolboxBox(els, slider) : Box{});
    double winArea = window.empty() ? 0 : double(window.w()) * window.h();

    for (const Elem& e : els) {
        bool picasso = classToken(e.className, "picasso") || lower(e.automationId) == "picasso";
        bool canvasTag = lower(e.tag) == "canvas";
        bool drawbox = has(e.className, "drawbox") || has(e.automationId, "drawbox") || has(e.name, "drawbox");
        bool specific = picasso || canvasTag || drawbox;
        bool roleOk = e.kind == Kind::Image || e.kind == Kind::Custom || e.kind == Kind::Group || e.kind == Kind::Pane;
        if (!specific && !roleOk) continue;
        if (e.box.empty()) continue;
        if (e.offscreen && !picasso) continue;
        if (!specific && (e.box.w() < 80 || e.box.h() < 80)) continue;
        if (specific && (e.box.w() < 2 || e.box.h() < 2)) continue;
        if (excludedCanvasPart(els, e.index)) continue;
        if (toolbox >= 0 && (e.index == toolbox || isAncestor(els, toolbox, e.index))) continue;
        if (slider >= 0 && (e.index == slider || isAncestor(els, e.index, slider))) continue;
        if (!picasso && slider >= 0 && e.box.containsBox(els[slider].box)) continue;
        double area = double(e.box.w()) * e.box.h();
        if (!specific && winArea > 0 && area > winArea * 0.98) continue;
        double score = 0;
        if (picasso) score += 110000;
        else if (canvasTag || drawbox) score += 100000;
        if (e.offscreen) score -= 1000;

        if (toolbox >= 0 && container >= 0) {
            bool within = isAncestor(els, container, e.index);
            if (!within) score -= 50000;
            else {
                score += e.parent == container ? 12000 : 10000;
                bool horizontal = e.box.l < tb.r && e.box.r > tb.l;
                bool below = e.box.t >= tb.b - 8 && e.box.t - tb.b <= 80;
                if (below && horizontal) score += 5000;
                else if (e.box.cy() > tb.cy() && horizontal) score += 1500;
            }
        }

        if (slider >= 0 || toolbox >= 0) {
            double gap = boxGap(e.box, tb);
            score -= gap;
            score += std::min(area, 4e6) / 4000;
            bool overlapX = e.box.l < tb.r && e.box.r > tb.l;
            bool overlapY = e.box.t < tb.b && e.box.b > tb.t;
            if (overlapX || overlapY) score += 300;
        } else {
            score += std::min(area, 4e6) / 1000;
        }
        if (score > best.score) { best.score = score; best.index = e.index; }
    }
    return best;
}

inline bool validSliderRange(double mn, double mx, double step) {
    return std::isfinite(mn) && std::isfinite(mx) && std::isfinite(step) && mx > mn && step > 0;
}

struct WheelChoice { int index = -1; bool confident = false; };

inline bool colorHint(const Elem& e) {
    for (const std::string* s : {&e.name, &e.automationId, &e.className}) {
        if (has(*s, "color") || has(*s, "canvcol") || has(*s, "colour") || has(*s, "picker")) return true;
    }
    return false;
}

inline bool clickableKind(Kind k) { return k == Kind::Button || k == Kind::Image || k == Kind::Custom || k == Kind::Group; }

// Color wheel button: searches the whole snapshot, preferring class canvCol, then colpick,
// then other color hints, even if the slider was not found. Heuristic fallback: the nearest small,
// roughly square clickable element to the right of the slider. confident=false when heuristic.
inline WheelChoice chooseWheel(const std::vector<Elem>& els, int slider, const Box& clientArea = {}) {
    WheelChoice out;
    Box client = defaultClient(els, clientArea);
    bool haveSlider = slider >= 0 && slider < int(els.size());

    auto distanceToSlider = [&](const Elem& e) {
        if (!haveSlider) return 0.0;
        const Box& sb = els[slider].box;
        double dx = e.box.cx() - sb.cx(), dy = e.box.cy() - sb.cy();
        return std::sqrt(dx * dx + dy * dy);
    };

    for (int tier = 0; tier < 3; ++tier) {
        int best = -1;
        double bestScore = 1e18;
        for (const Elem& e : els) {
            if (e.index == slider || e.box.empty()) continue;
            bool match = false;
            if (tier == 0) match = has(e.className, "canvcol");
            else if (tier == 1) match = has(e.automationId, "colpick");
            else match = colorHint(e);
            if (!match) continue;

            double score = distanceToSlider(e);
            if (tier < 2) {
                // Exact Strawpage matches: any role (Text, Group, Custom, Button, Edit, ...).
                if (e.offscreen && !client.empty() && !client.contains(e.box.cx(), e.box.cy())) score += 100000;
                if (e.offscreen && client.empty()) score += 100000;
                score += std::min(double(e.box.w()) * e.box.h(), 1000000.0) / 100000.0;
            } else {
                if (!usableInClient(e, client) || !e.enabled) continue;
                if (haveSlider && isAncestor(els, slider, e.index)) continue;
                // Skip large page containers that merely have a matching name.
                if (e.box.w() > 300 || e.box.h() > 300) continue;
                if (e.kind == Kind::Document) continue;
                if (!haveSlider) {
                    score = double(e.box.w()) * e.box.h();
                    if (!clickableKind(e.kind) && e.kind != Kind::Edit) score += 10000;
                }
                if (e.offscreen) score += 100000;
            }
            if (score < bestScore) { bestScore = score; best = e.index; }
        }
        if (best >= 0) { out.index = best; out.confident = true; return out; }
    }

    if (!haveSlider) return out;
    const Box& sb = els[slider].box;
    Box tb = toolboxBox(els, slider);
    Box zone{tb.l - 40, tb.t - 80, tb.r + 400, tb.b + 80};
    int nearBest = -1;
    double nearDist = 1e18;
    for (const Elem& e : els) {
        if (e.index == slider || !usableInClient(e, client) || !e.enabled) continue;
        if (isAncestor(els, slider, e.index)) continue;
        if (!zone.contains(e.box.cx(), e.box.cy())) continue;
        if (!clickableKind(e.kind)) continue;
        if (e.box.cx() <= sb.r - 2) continue;  // must be to the right of the slider
        int w = e.box.w(), h = e.box.h();
        if (w < 8 || h < 8 || w > 80 || h > 80) continue;
        double ratio = double(w) / h;
        if (ratio < 0.5 || ratio > 2.0) continue;
        if (std::abs(e.box.cy() - sb.cy()) > std::max(60, sb.h() * 3)) continue;
        double d = distanceToSlider(e);
        if (d < nearDist) { nearDist = d; nearBest = e.index; }
    }
    if (nearBest >= 0) { out.index = nearBest; out.confident = false; }
    return out;
}

// Finds the R, G, B input boxes among edits/spinners. Uses the element's own name/id, or a nearby
// text element "R"/"G"/"B". out[0..2] = indices or -1.
inline void findRgbBoxes(const std::vector<Elem>& els, int out[3]) {
    out[0] = out[1] = out[2] = -1;
    const char* letters[3] = {"r", "g", "b"};
    auto labelOf = [&](const Elem& e) -> int {
        for (int k = 0; k < 3; ++k) {
            std::string n = lower(e.name), a = lower(e.automationId);
            auto trim = [](std::string s) {
                while (!s.empty() && (s.back() == ':' || s.back() == ' ')) s.pop_back();
                while (!s.empty() && s.front() == ' ') s.erase(s.begin());
                return s;
            };
            n = trim(n); a = trim(a);
            if (n == letters[k] || a == letters[k]) return k;
            std::string full[3] = {"red", "green", "blue"};
            if (n == full[k]) return k;
        }
        return -1;
    };
    std::vector<const Elem*> inputs;
    for (const Elem& e : els)
        if ((e.kind == Kind::Edit || e.kind == Kind::Spinner) && !e.offscreen && !e.box.empty()) inputs.push_back(&e);
    for (const Elem* e : inputs) {
        int k = labelOf(*e);
        if (k >= 0 && out[k] < 0) out[k] = e->index;
    }
    // Neighboring text labels: the input directly to the right of, or below, a "R"/"G"/"B" text.
    for (const Elem& t : els) {
        if (t.kind != Kind::Text || t.offscreen) continue;
        int k = -1;
        std::string n = lower(t.name);
        while (!n.empty() && (n.back() == ':' || n.back() == ' ')) n.pop_back();
        for (int i = 0; i < 3; ++i) if (n == letters[i]) k = i;
        if (k < 0 || out[k] >= 0) continue;
        const Elem* best = nullptr;
        double bestD = 1e18;
        for (const Elem* e : inputs) {
            double dx = e->box.cx() - t.box.cx(), dy = e->box.cy() - t.box.cy();
            bool right = dx > 0 && std::abs(dy) <= std::max(t.box.h(), e->box.h());
            bool below = dy > 0 && std::abs(dx) <= std::max(t.box.w(), e->box.w());
            if (!right && !below) continue;
            double d = std::sqrt(dx * dx + dy * dy);
            if (d < bestD && d < 120) { bestD = d; best = e; }
        }
        if (best) out[k] = best->index;
    }
}

// True if the edits look like a non-RGB format (hex or HSL) and no R/G/B boxes were found.
inline bool looksNonRgb(const std::vector<Elem>& els) {
    for (const Elem& e : els) {
        if (e.offscreen) continue;
        for (const std::string* s : {&e.name, &e.automationId}) {
            std::string n = lower(*s);
            if (n == "hex" || n == "h" || n == "s" || n == "l" || n == "hue" || n == "saturation" || n == "lightness" ||
                n.find("hex") != std::string::npos || n.find("hsl") != std::string::npos)
                return true;
        }
    }
    return false;
}

// Finds a format toggle (the ⇕ button) in the picker: name/id containing "toggle", "format", "switch", or ⇕.
inline int findFormatToggle(const std::vector<Elem>& els) {
    for (const Elem& e : els) {
        if (e.offscreen) continue;
        if (has(e.name, "toggle") || has(e.name, "format") || has(e.name, "switch") || e.name.find("⇕") != std::string::npos ||
            e.name.find("⇅") != std::string::npos ||
            has(e.automationId, "toggle") || has(e.className, "toggle"))
            return e.index;
    }
    return -1;
}

// Native Chromium picker: the format button may itself be labelled HEX, RGB or HSL.
inline int findPopupFormatToggle(const std::vector<Elem>& els) {
    int t = findFormatToggle(els);
    if (t >= 0) return t;
    for (const Elem& e : els) {
        if (e.offscreen || e.box.empty()) continue;
        if (e.kind != Kind::Button && e.kind != Kind::Custom) continue;
        std::string n = lower(e.name);
        if (n == "hex" || n == "rgb" || n == "hsl" || n == "hsla" || n == "hsv" || n == "hwb" ||
            has(n, "color space") || has(n, "color mode"))
            return e.index;
    }
    return -1;
}

// Diagnostics: the most relevant controls come first so they survive the line limit.
inline const char* kindName(Kind k) {
    switch (k) {
        case Kind::Slider: return "Slider";
        case Kind::Button: return "Button";
        case Kind::Image: return "Image";
        case Kind::Custom: return "Custom";
        case Kind::Group: return "Group";
        case Kind::Edit: return "Edit";
        case Kind::Spinner: return "Spinner";
        case Kind::Text: return "Text";
        case Kind::Document: return "Document";
        case Kind::Pane: return "Pane";
        default: return "Other";
    }
}

inline std::string diagClean(std::string s) {
    for (char& c : s)
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    if (s.size() > 500) {
        size_t n = 500;
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        s.resize(n);
        s += "...";
    }
    return s;
}

inline std::string diagBox(const Box& b) {
    return "[" + std::to_string(b.l) + "," + std::to_string(b.t) + "," + std::to_string(b.r) + "," +
           std::to_string(b.b) + "] (" + std::to_string(b.w()) + "x" + std::to_string(b.h()) + ")";
}

inline std::string diagElement(const Elem& e) {
    return "#" + std::to_string(e.index) + " parent=" + std::to_string(e.parent) +
           " depth=" + std::to_string(e.depth) + " kind=" + kindName(e.kind) +
           " controlType=" + std::to_string(e.controlType) + " name=\"" + diagClean(e.name) +
           "\" automationId=\"" + diagClean(e.automationId) + "\" className=\"" + diagClean(e.className) +
           "\" ariaRole=\"" + diagClean(e.tag) + "\" box=" + diagBox(e.box) +
           " offscreen=" + (e.offscreen ? "true" : "false") + " enabled=" + (e.enabled ? "true" : "false");
}

inline bool diagPriority(const Elem& e) {
    std::string text = lower(e.className + " " + e.name + " " + e.automationId);
    for (const char* k : {"canvsizing", "toolbox", "canvcol", "colpick", "range", "slider", "color", "drawbox"})
        if (text.find(k) != std::string::npos) return true;
    return false;
}

constexpr size_t kMaxDiagnosticLines = 5000;

inline std::vector<std::string> diagnosticElements(const std::vector<Elem>& els, size_t limit = kMaxDiagnosticLines) {
    std::vector<std::string> out;
    for (int pass = 0; pass < 2; ++pass) {
        for (const Elem& e : els) {
            if (out.size() >= limit) return out;
            if (diagPriority(e) == (pass == 0)) out.push_back(diagElement(e));
        }
    }
    return out;
}

inline std::string joinDiagnostics(const std::vector<std::string>& header, const std::vector<std::string>& elements,
                                   size_t totalElements) {
    std::string out;
    size_t count = 0;
    for (const auto& l : header) {
        if (count >= kMaxDiagnosticLines - 2) break;
        out += l + "\r\n";
        ++count;
    }
    out += "Elements (relevant controls first):\r\n";
    ++count;
    size_t room = kMaxDiagnosticLines - count;
    size_t take = elements.size();
    bool truncated = totalElements > take || take > room;
    if (truncated && room > 0) take = std::min(take, room - 1);
    for (size_t i = 0; i < take; ++i) out += elements[i] + "\r\n";
    if (truncated) out += "... truncated: wrote " + std::to_string(take) + " of " + std::to_string(totalElements) + " elements.\r\n";
    return out;
}

// Slider geometry: the track runs horizontally; the thumb centre at min/max is inset by about the
// thumb radius, estimated as half the slider height.
inline void sliderTrackEnds(const Box& s, int& lx, int& rx, int& y) {
    int radius = std::min(std::max(0, s.h() / 2), std::max(0, s.w() / 6));
    lx = s.l + radius;
    rx = s.r - radius;
    if (rx <= lx) { lx = s.l; rx = s.r; }
    y = s.cy();
}

// Position (0..1) of a size along the slider.
inline double sizeToFraction(double size, double mn, double mx) {
    if (mx <= mn) return 0;
    return std::clamp((size - mn) / (mx - mn), 0.0, 1.0);
}

inline int fractionToX(int lx, int rx, double f) { return int(std::lround(lx + (rx - lx) * std::clamp(f, 0.0, 1.0))); }

// Snaps a slider step reported by UIA (SmallChange) to a usable integer step.
inline int stepFromSmallChange(double smallChange) {
    if (!std::isfinite(smallChange) || smallChange <= 0) return 1;
    return std::max(1, int(std::lround(smallChange)));
}

// Insets a canvas rect so strokes do not spill.
inline Box insetBox(const Box& b, int inset) {
    Box o = b;
    inset = std::max(0, inset);
    if (b.w() > 2 * inset + 2 && b.h() > 2 * inset + 2) {
        o.l += inset; o.t += inset; o.r -= inset; o.b -= inset;
    }
    return o;
}

}  // namespace cda
