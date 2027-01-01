#include "../src/auto_logic.h"
#include "opera_picasso_fixture.h"
#include <iostream>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "Check failed at line " << __LINE__ << ": " #c "\n"; ++failures; } } while (0)

using namespace cda;

static Elem mk(int i, Kind k, Box b, int parent = -1) {
    Elem e; e.index = i; e.kind = k; e.box = b; e.parent = parent; return e;
}

int main() {
    // Synthetic Strawpage-like page: document > canvas + toolbox(slider, wheel button).
    std::vector<Elem> els;
    els.push_back(mk(0, Kind::Document, {0, 80, 1600, 1000}));
    Elem canvas = mk(1, Kind::Custom, {100, 150, 1100, 900}, 0); canvas.tag = "canvas";
    els.push_back(canvas);
    els.push_back(mk(2, Kind::Group, {1150, 150, 1500, 400}, 0));        // toolbox
    els.push_back(mk(3, Kind::Slider, {1170, 200, 1370, 220}, 2));
    els.push_back(mk(4, Kind::Button, {1400, 195, 1430, 225}, 2));       // color wheel, no hints
    els.push_back(mk(5, Kind::Button, {1170, 260, 1260, 290}, 2));       // some other button left/below
    els.push_back(mk(6, Kind::Image, {1200, 500, 1260, 560}, 0));        // small image, not a canvas
    Elem other = mk(7, Kind::Custom, {100, 920, 700, 990}, 0);           // wide but short -> excluded
    els.push_back(other);
    Box win{0, 0, 1600, 1000};

    int s = chooseSlider(els);
    CHECK(s == 3);
    auto c = chooseCanvas(els, s, win);
    CHECK(c.index == 1);
    auto w = chooseWheel(els, s);
    CHECK(w.index == 4);
    CHECK(!w.confident);

    // Hint wins even if farther away.
    els[5].className = "canvCol";
    w = chooseWheel(els, s);
    CHECK(w.index == 5 && w.confident);
    els[5].className = "";

    // Two canvases: the one closer to the toolbox wins when neither is tagged.
    {
        std::vector<Elem> e2;
        e2.push_back(mk(0, Kind::Document, {0, 0, 1600, 1000}));
        e2.push_back(mk(1, Kind::Image, {20, 600, 300, 900}, 0));
        e2.push_back(mk(2, Kind::Image, {400, 100, 1100, 800}, 0));
        e2.push_back(mk(3, Kind::Group, {1150, 150, 1500, 400}, 0));
        e2.push_back(mk(4, Kind::Slider, {1170, 200, 1370, 220}, 3));
        auto cc = chooseCanvas(e2, 4, win);
        CHECK(cc.index == 2);
    }

    // Vertical slider ignored; no slider -> largest canvas-like element.
    {
        std::vector<Elem> e3;
        e3.push_back(mk(0, Kind::Slider, {10, 10, 30, 300}));
        CHECK(chooseSlider(e3) == -1);
        e3.push_back(mk(1, Kind::Image, {100, 100, 500, 500}));
        e3.push_back(mk(2, Kind::Image, {600, 100, 700, 200}));
        CHECK(chooseCanvas(e3, -1, win).index == 1);
    }

    // RGB boxes by name, and by neighboring text labels.
    {
        std::vector<Elem> p;
        Elem r = mk(0, Kind::Edit, {50, 10, 100, 30}); r.name = "R";
        Elem g = mk(1, Kind::Edit, {50, 40, 100, 60}); g.automationId = "g";
        Elem b = mk(2, Kind::Spinner, {50, 70, 100, 90}); b.name = "Blue";
        p = {r, g, b};
        int out[3];
        findRgbBoxes(p, out);
        CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2);

        std::vector<Elem> q;
        Elem tr = mk(0, Kind::Text, {10, 10, 20, 30}); tr.name = "R";
        Elem tg = mk(1, Kind::Text, {10, 40, 20, 60}); tg.name = "G:";
        Elem tb = mk(2, Kind::Text, {10, 70, 20, 90}); tb.name = "B";
        q = {tr, tg, tb, mk(3, Kind::Edit, {30, 10, 90, 30}), mk(4, Kind::Edit, {30, 40, 90, 60}), mk(5, Kind::Edit, {30, 70, 90, 90})};
        findRgbBoxes(q, out);
        CHECK(out[0] == 3 && out[1] == 4 && out[2] == 5);

        std::vector<Elem> hx;
        Elem hex = mk(0, Kind::Edit, {30, 10, 90, 30}); hex.name = "Hex";
        hx = {hex};
        findRgbBoxes(hx, out);
        CHECK(out[0] == -1 && looksNonRgb(hx));
    }

    // Slider mapping.
    CHECK(std::abs(sizeToFraction(2, 2, 12)) < 1e-9);
    CHECK(std::abs(sizeToFraction(12, 2, 12) - 1) < 1e-9);
    CHECK(std::abs(sizeToFraction(4, 2, 12) - 0.2) < 1e-9);
    CHECK(std::abs(sizeToFraction(8, 2, 12) - 0.6) < 1e-9);
    CHECK(sizeToFraction(0, 2, 12) == 0 && sizeToFraction(20, 2, 12) == 1);
    int lx, rx, y;
    sliderTrackEnds({100, 200, 300, 220}, lx, rx, y);
    CHECK(lx == 110 && rx == 290 && y == 210);
    CHECK(fractionToX(lx, rx, 0.2) == 146);
    CHECK(stepFromSmallChange(2) == 2 && stepFromSmallChange(0) == 1);
    Box in = insetBox({100, 150, 1100, 900}, 4);
    CHECK(in.l == 104 && in.t == 154 && in.r == 1096 && in.b == 896);
    Box tiny = insetBox({0, 0, 5, 5}, 4);
    CHECK(tiny.l == 0 && tiny.r == 5);


    // April's real Strawpage DOM: thin off-screen-flagged range input and a span color button,
    // nested deeper than the old limit of 60.
    {
        Box client{0, 80, 1600, 1000};
        std::vector<Elem> page;
        auto add = [&](Kind k, Box b, int parent, const char* cls = "", const char* id = "") {
            Elem e = mk(int(page.size()), k, b, parent);
            e.className = cls;
            e.automationId = id;
            e.depth = parent >= 0 ? page[parent].depth + 1 : 0;
            page.push_back(e);
            return e.index;
        };
        int root = add(Kind::Pane, {0, 0, 1600, 1000}, -1, "Chrome_WidgetWin_1");
        int other = add(Kind::Slider, {100, 920, 1000, 940}, root);
        page[other].name = "size";
        int color = add(Kind::Button, {1400, 900, 1440, 930}, root, "other-color");
        int parent = root;
        for (; page[parent].depth < 120;) parent = add(Kind::Group, {50, 100, 1500, 980}, parent);

        int content = add(Kind::Group, {50, 100, 1500, 980}, parent, "content");
        int element = add(Kind::Group, {100, 120, 1400, 960}, content, "element");
        int inner = add(Kind::Group, {100, 120, 1400, 960}, element, "innerCanvas");
        int toolbox = add(Kind::Group, {600, 278, 800, 302}, inner, "toolbox");
        add(Kind::Image, {617, 282, 648, 299}, toolbox, "fas fa-undo");
        int sizing = add(Kind::Group, {649, 288, 705, 293}, toolbox, "canvSizing");
        // Additional nesting between the container and the input.
        int wrapper = add(Kind::Group, {657, 288, 697, 293}, sizing);
        int range = add(Kind::Slider, {657, 288, 697, 293}, wrapper);
        page[range].offscreen = true;
        page[range].tag = "slider";
        page[range].controlType = 50015;
        int colpick = add(Kind::Edit, {711, 282, 728, 299}, toolbox, "", "colpick");
        page[colpick].offscreen = true;
        int canvCol = add(Kind::Text, {711, 282, 728, 299}, toolbox, "canvCol");
        page[canvCol].offscreen = true;

        CHECK(page[range].depth > 60 && page[range].depth < kMaxWalkDepth);
        CHECK(isAncestor(page, root, range));
        CHECK(chooseSlider(page, client) == range);

        // Wheel is independent of the slider; canvCol wins over colpick.
        for (int sl : {range, -1}) {
            auto ch = chooseWheel(page, sl, client);
            CHECK(ch.index == canvCol && ch.confident);
        }
        for (Kind k : {Kind::Text, Kind::Group, Kind::Custom, Kind::Other}) {
            page[canvCol].kind = k;
            CHECK(chooseWheel(page, -1, client).index == canvCol);
        }

        // Without canvCol, use colpick regardless of its role.
        page[canvCol].className = "";
        for (Kind k : {Kind::Edit, Kind::Button, Kind::Custom}) {
            page[colpick].kind = k;
            for (int sl : {range, -1}) {
                auto ch = chooseWheel(page, sl, client);
                CHECK(ch.index == colpick && ch.confident);
            }
        }
        page[colpick].automationId = "";
        CHECK(chooseWheel(page, -1, client).index == color);
        CHECK(chooseWheel(page, range, client).index == color);
        page[canvCol].className = "canvCol";
        page[colpick].automationId = "colpick";

        // A slider is preferred when it is a direct child of the toolbox.
        {
            auto q = page;
            q[sizing].className = "";
            q[range].parent = toolbox;
            CHECK(chooseSlider(q, client) == range);
        }

        // Fallback to the canvSizing container when there is no Slider role.
        {
            auto q = page;
            q[range].kind = Kind::Edit;
            q[other].kind = Kind::Other;
            int f = chooseSlider(q, client);
            CHECK(f == sizing);
            if (f >= 0) CHECK(q[f].box.l == 649 && q[f].box.r == 705);
            q[other].kind = Kind::Slider;
            CHECK(chooseSlider(q, client) == sizing);  // better than an unrelated slider
        }

        // Off-screen elements outside the client area are still ignored.
        {
            std::vector<Elem> q{mk(0, Kind::Slider, {1700, 288, 1740, 293})};
            q[0].offscreen = true;
            CHECK(chooseSlider(q, client) == -1);
            q[0].box = {657, 288, 697, 293};
            CHECK(chooseSlider(q, client) == 0);
        }

        int a, b, c;
        sliderTrackEnds(page[range].box, a, b, c);
        CHECK(a == 659 && b == 695 && c == 290);
        for (int width = 2; width <= 40; ++width) {
            for (int height : {1, 5, 17, 30, 100}) {
                sliderTrackEnds({10, 20, 10 + width, 20 + height}, a, b, c);
                CHECK(a < b && a >= 10 && b <= 10 + width);
            }
        }

        // Diagnostics put relevant elements first and cap the total output.
        auto q = page;
        for (int i = 0; i < 5100; ++i) q.push_back(mk(int(q.size()), Kind::Text, {1, 1, 5, 5}, 0));
        auto lines = diagnosticElements(q);
        CHECK(!lines.empty() && lines[0].find(R"(className="other-color")") != std::string::npos);
        std::string log = joinDiagnostics({"Chosen size slider: " + diagElement(page[range])}, lines, q.size());
        size_t count = size_t(std::count(log.begin(), log.end(), '\n'));
        CHECK(count <= kMaxDiagnosticLines && count > 4900);
        CHECK(log.rfind("Chosen size slider:", 0) == 0);
        CHECK(log.find("truncated") != std::string::npos);
        std::string small = joinDiagnostics({"Chosen canvas: not found"}, diagnosticElements(page), page.size());
        CHECK(small.find("controlType=50015") != std::string::npos);
        CHECK(small.find("offscreen=true enabled=true") != std::string::npos);
        CHECK(small.find("automationId=\"colpick\"") != std::string::npos);
        CHECK(small.find("ariaRole=\"slider\"") != std::string::npos);
        CHECK(small.find("truncated") == std::string::npos);
    }

    // April's Opera GX detection log: picasso is the drawing area, not the image block #251.
    {
        auto page = operaPicassoLog();
        Box window{-8, -8, 1928, 1040};
        Box client{0, 0, 1920, 1032};
        int sl = chooseSlider(page, client);
        CHECK(sl == 239);
        CHECK(chooseWheel(page, sl, client).index == 240);
        CHECK(page[241].parent == 235 && page[236].parent == 235);
        auto cc = chooseCanvas(page, sl, window);
        CHECK(cc.index == 241);
        if (cc.index >= 0) {
            Box area = insetBox(page[cc.index].box, 4);
            CHECK(area.l == 970 && area.t == 426 && area.r == 1259 && area.b == 633);
        }

        // Without the picasso class, its position below the toolbox still identifies it.
        auto generic = page;
        generic[241].className = "";
        CHECK(chooseCanvas(generic, sl, window).index == 241);

        for (const char* alternative : {"drawbox", "canvas"}) {
            auto q = page;
            q[241].className = alternative;
            if (std::string(alternative) == "canvas") {
                q[241].className = "";
                q[241].tag = "canvas";
            }
            CHECK(chooseCanvas(q, sl, window).index == 241);
        }

        // Overlays and the send controls are never drawing areas, even if made large
        // or given an otherwise favored tag.
        auto excluded = page;
        excluded[241].className = "";
        excluded[242].className = "completionCasso";
        excluded[242].tag = "canvas";
        excluded[244].className = "sendPicasso";
        excluded[244].box = {966, 424, 1263, 681};
        excluded[244].tag = "canvas";
        CHECK(chooseCanvas(excluded, sl, window).index == 241);
        excluded[242].className = "completionCasso picasso";
        excluded[244].className = "sendPicasso picasso";
        CHECK(chooseCanvas(excluded, sl, window).index == 241);
        excluded[241].box = {};
        int otherChoice = chooseCanvas(excluded, sl, window).index;
        CHECK(otherChoice != 242 && otherChoice != 243 && otherChoice != 244 && otherChoice != 245);

        CHECK(!validSliderRange(0, 0, 0));
        CHECK(!validSliderRange(12, 2, 2));
        CHECK(!validSliderRange(2, 12, 0));
        CHECK(!validSliderRange(2, 12, -1));
        CHECK(validSliderRange(2, 12, 2));

        std::vector<Elem> popup;
        popup.push_back(mk(0, Kind::Pane, {1170, 410, 1430, 720}));
        Elem toggle = mk(1, Kind::Button, {1380, 680, 1410, 710}, 0);
        toggle.name = "HEX";
        popup.push_back(toggle);
        CHECK(findPopupFormatToggle(popup) == 1);
        popup[1].name = "";
        popup[1].automationId = "toggle";
        CHECK(findPopupFormatToggle(popup) == 1);
        const char* channels[3] = {"Red", "Green", "Blue"};
        for (int k = 0; k < 3; ++k) {
            Elem e = mk(int(popup.size()), Kind::Spinner, {1190 + k * 60, 680, 1235 + k * 60, 710}, 0);
            e.name = channels[k];
            popup.push_back(e);
        }
        int rgb[3];
        findRgbBoxes(popup, rgb);
        CHECK(rgb[0] == 2 && rgb[1] == 3 && rgb[2] == 4);
    }

    if (failures) { std::cerr << failures << " failures\n"; return 1; }
    std::cout << "Auto detection tests passed.\n";
    return 0;
}
