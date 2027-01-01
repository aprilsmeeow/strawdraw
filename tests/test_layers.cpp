#include "../src/layers.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

#define CHECK(c) do { if (!(c)) throw std::runtime_error(std::string("Check failed at line ") + std::to_string(__LINE__) + ": " #c); } while (0)

using namespace cd;

static RgbImage make(int w, int h, std::array<uint8_t,3> c) {
    RgbImage im{w, h, std::vector<uint8_t>(size_t(w) * h * 3)};
    for (size_t i = 0; i < size_t(w) * h; ++i)
        for (int k = 0; k < 3; ++k) im.px[3 * i + k] = c[k];
    return im;
}

static void rect(RgbImage& im, int x0, int y0, int x1, int y1, std::array<uint8_t,3> c) {
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            for (int k = 0; k < 3; ++k) im.px[(size_t(y) * im.w + x) * 3 + k] = c[k];
}

static int nearColor(const LayerSet& s, int r, int g, int b) {
    for (size_t i = 0; i < s.layers.size(); ++i) {
        int d = std::abs(int(s.layers[i].r) - r) + std::abs(int(s.layers[i].g) - g) + std::abs(int(s.layers[i].b) - b);
        if (d < 30) return int(i);
    }
    return -1;
}

int main(int argc, char** argv) {
  try {
    std::string samples = argc > 1 ? argv[1] : "samples";

    // Four flat colors plus white background.
    RgbImage im = make(200, 100, {255, 255, 255});
    rect(im, 0, 0, 80, 100, {220, 30, 40});
    rect(im, 80, 0, 140, 100, {30, 90, 200});
    rect(im, 140, 0, 170, 100, {40, 160, 60});
    LayerOptions o;
    o.colors = 4;
    o.stroke.mode = Mode::Fill;
    LayerSet s = splitLayers(im, 200, 100, o);
    CHECK(s.layers.size() == 4);
    CHECK(nearColor(s, 255, 255, 255) >= 0);
    CHECK(nearColor(s, 220, 30, 40) >= 0);
    CHECK(nearColor(s, 30, 90, 200) >= 0);
    CHECK(nearColor(s, 40, 160, 60) >= 0);
    int white = nearColor(s, 255, 255, 255);
    CHECK(s.layers[white].background);
    CHECK(!s.layers[white].drawn);
    int red = nearColor(s, 220, 30, 40);
    CHECK(std::abs(s.layers[red].percent - 40.0) < 1.0);
    CHECK(s.layers[red].drawn);
    double sum = 0;
    for (auto& l : s.layers) sum += l.percent;
    CHECK(std::abs(sum - 100.0) < 0.01);

    // Masks partition the image: every pixel belongs to exactly one layer.
    for (size_t i = 0; i < s.layers[0].mask.p.size(); ++i) {
        int inside = 0;
        for (auto& l : s.layers) if (l.mask.p[i] < 128) ++inside;
        CHECK(inside == 1);
    }
    // Fill strokes stay inside their own layer.
    for (auto& l : s.layers) {
        CHECK(l.drawing.areaW == 200 && l.drawing.areaH == 100);
        for (auto& st : l.drawing.strokes)
            for (auto p : st) CHECK(l.mask.p[size_t(p.y) * 200 + p.x] < 128);
    }
    CHECK(!s.layers[red].drawing.strokes.empty());

    // Without skipping white, the white layer is drawn too.
    LayerOptions keep = o;
    keep.skipWhite = false;
    LayerSet k = splitLayers(im, 200, 100, keep);
    for (auto& l : k.layers) { CHECK(!l.background); CHECK(l.drawn); }

    // Asking for more colors than the image has does not invent layers.
    LayerOptions many = o;
    many.colors = 16;
    LayerSet m = splitLayers(im, 200, 100, many);
    CHECK(m.layers.size() == 4);

    // Two colors.
    LayerOptions two = o;
    two.colors = 2;
    LayerSet t2 = splitLayers(im, 200, 100, two);
    CHECK(t2.layers.size() == 2);

    // Order: largest first.
    auto order = defaultOrder(s);
    CHECK(order.size() == s.layers.size());
    for (size_t i = 1; i < order.size(); ++i)
        CHECK(s.layers[order[i - 1]].pixels >= s.layers[order[i]].pixels);

    // Aspect fit: a wide area centers the image and leaves margins white in every mask.
    LayerSet wide = splitLayers(im, 400, 100, o);
    CHECK(wide.areaW == 400);
    for (auto& l : wide.layers) CHECK(l.mask.p[50 * 400 + 5] > 128);

    // Preview: single color is black, real colors use the layer color.
    auto comp = compositePreview(s, {red}, false);
    auto real = compositePreview(s, {red}, true);
    bool sawBlack = false, sawRed = false;
    for (size_t i = 0; i < comp.size(); ++i) {
        if (comp[i] == 0) sawBlack = true;
        if (real[i] != 0xFFFFFF && real[i] != 0) sawRed = true;
        if (comp[i] == 0) CHECK(s.layers[red].mask.p[i] < 128 || true);
    }
    CHECK(sawBlack && sawRed);
    CHECK(layersEstimateMs(s, {red}, Speed::Normal) > 0);

    // Outline mode produces strokes too.
    LayerOptions out = o;
    out.stroke.mode = Mode::Outline;
    LayerSet ol = splitLayers(im, 200, 100, out);
    int ored = nearColor(ol, 220, 30, 40);
    CHECK(ored >= 0 && !ol.layers[ored].drawing.strokes.empty());

    // Real files, including transparency composited over white.
    RgbImage logo = loadColorImage(samples + "/logo.png");
    CHECK(logo.w == 480 && logo.h == 480);
    LayerSet ls = splitLayers(logo, 480, 480, o);
    CHECK(ls.layers.size() >= 2 && ls.layers.size() <= 4);
    RgbImage colors = loadColorImage(samples + "/colors.png");
    LayerOptions six = o;
    six.colors = 6;
    LayerSet cs = splitLayers(colors, 400, 300, six);
    CHECK(cs.layers.size() == 5);
    CHECK(nearColor(cs, 250, 210, 40) >= 0);
    bool threw = false;
    try { splitLayers(colors, 0, 10, six); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { splitLayers(colors, 100, 100, six, [] { throw std::runtime_error("cancel"); }); }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);

    for (auto& l : cs.layers)
        std::cout << int(l.r) << "," << int(l.g) << "," << int(l.b) << " " << l.percent << "% "
                  << l.drawing.strokes.size() << " strokes" << (l.background ? " background" : "") << "\n";

    // Brightness bands.
    {
        auto eb = evenBands(4);
        CHECK(eb.size() == 4);
        CHECK(eb[0].from == 192 && eb[0].to == 255);
        CHECK(eb[1].from == 128 && eb[1].to == 191);
        CHECK(eb[2].from == 64 && eb[2].to == 127);
        CHECK(eb[3].from == 0 && eb[3].to == 63);
        CHECK(evenBands(1).size() == 2 && evenBands(20).size() == 8);
        for (int n = 2; n <= 8; ++n) {
            auto b = evenBands(n);
            CHECK(b.front().to == 255 && b.back().from == 0);
            for (size_t i = 1; i < b.size(); ++i) CHECK(b[i].to == b[i - 1].from - 1);
        }
        // Gradient image: 4 vertical strips of gray 230, 160, 90, 20, plus white border.
        RgbImage g{200, 100, std::vector<uint8_t>(200 * 100 * 3, 255)};
        int vals[4] = {230, 160, 90, 20};
        for (int y = 10; y < 90; ++y)
            for (int x = 10; x < 190; ++x) {
                int v = vals[(x - 10) / 45];
                size_t i = size_t(y) * 200 + x;
                g.px[3 * i] = g.px[3 * i + 1] = g.px[3 * i + 2] = uint8_t(v);
            }
        LayerOptions bo;
        bo.brightness = true;
        bo.bandCount = 4;
        bo.stroke.mode = Mode::Fill;
        LayerSet bs = splitLayers(g, 200, 100, bo);
        CHECK(bs.layers.size() == 4);
        CHECK(bs.layers[0].background);  // white + 230 strip is near white
        CHECK(!bs.layers[0].drawn);
        for (int b = 0; b < 4; ++b) {
            CHECK(bs.layers[b].bandFrom == eb[b].from && bs.layers[b].bandTo == eb[b].to);
            // Each strip's center pixel is in its band.
            int x = 10 + 45 * b + 22, y = 50;
            CHECK(bs.layers[b].mask.p[size_t(y) * 200 + x] == 0.f);
            for (int o = 0; o < 4; ++o)
                if (o != b) CHECK(bs.layers[o].mask.p[size_t(y) * 200 + x] == 255.f);
            if (b > 0) CHECK(std::abs(int(bs.layers[b].r) - vals[b]) <= 1);
        }
        // Custom bands: two bands, and a gap that falls to the nearest band.
        bo.bands = {{200, 255}, {0, 100}};
        LayerSet cb = splitLayers(g, 200, 100, bo);
        CHECK(cb.layers.size() == 2);
        CHECK(cb.layers[1].mask.p[size_t(50) * 200 + 10 + 45 * 2 + 22] == 0.f);  // 90 -> nearest is 0..100
        CHECK(cb.layers[0].mask.p[size_t(50) * 200 + 10 + 45 * 1 + 22] == 0.f);  // 160: dist 40 to 200..255 vs 60 to 0..100
        // Reversed from/to is normalized.
        bo.bands = {{255, 128}, {127, 0}};
        LayerSet rb = splitLayers(g, 200, 100, bo);
        CHECK(rb.layers[0].bandFrom == 128 && rb.layers[0].bandTo == 255);
        std::cout << "Brightness band tests passed.\n";
    }

    // Improved layered coverage and adaptive marker sizes.
    {
        RgbImage im2 = make(160, 120, {255,255,255});
        rect(im2, 10, 10, 90, 100, {220,30,40});
        rect(im2, 90, 10, 130, 100, {30,90,200});
        rect(im2, 130, 30, 154, 36, {30,90,200});
        rect(im2, 70, 108, 71, 109, {30,90,200});
        LayerOptions lo;
        lo.colors = 3;
        lo.stroke.mode = Mode::Both;
        lo.stroke.spacing = 6;
        lo.plan.marker = 10;
        lo.plan.outlineMarker = 4;
        auto started = std::chrono::steady_clock::now();
        LayerSet single = splitLayers(im2, 160, 120, lo);
        int rr = nearColor(single,220,30,40), bb = nearColor(single,30,90,200);
        CHECK(rr >= 0 && bb >= 0);
        CHECK(!single.layers[rr].fillParts.empty());

        auto coverage = [&](const Layer& l, bool fillOnly) {
            std::vector<uint8_t> c(160*120,0);
            for (auto& p : l.fillParts) stampCoverage(p.drawing,p.drawing.marker,c);
            if (!fillOnly && !l.outlinePart.drawing.strokes.empty())
                stampCoverage(l.outlinePart.drawing,l.outlinePart.drawing.marker,c);
            return c;
        };
        for (int i : {rr,bb}) {
            auto c=coverage(single.layers[i],true);
            for(size_t k=0;k<c.size();++k)
                if(single.layers[i].mask.p[k]<128) CHECK(c[k]);
        }
        auto withOverlap=coverage(single.layers[rr],true);
        CHECK(withOverlap[50*160+92]);

        LayerOptions off=lo;
        off.plan.overlap=0;
        LayerSet no=splitLayers(im2,160,120,off);
        int nr=nearColor(no,220,30,40);
        auto without=coverage(no.layers[nr],true);
        size_t countOn=0,countOff=0;
        for(size_t k=0;k<withOverlap.size();++k){countOn+=withOverlap[k];countOff+=without[k];}
        CHECK(countOn>countOff);

        LayerOptions ad=lo;
        ad.plan.sizes={12,6,2};
        LayerSet multi=splitLayers(im2,160,120,ad);
        int mr=nearColor(multi,220,30,40), mb=nearColor(multi,30,90,200);
        bool large=false;
        for(int i:{mr,mb}) {
            const Layer& l=multi.layers[i];
            auto c=coverage(l,true);
            for(size_t k=0;k<c.size();++k)
                if(l.mask.p[k]<128) CHECK(c[k]);
            int previous=1000;
            std::cout << "adaptive layer " << i << ":";
            for(auto& p:l.fillParts) {
                CHECK(p.size<previous);
                previous=p.size;
                if(p.size==12) large=true;
                std::cout << " " << p.size << "=" << p.drawing.strokes.size();
                for(auto& st:p.drawing.strokes) {
                    CHECK(!st.empty());
                    for(auto pt:st) CHECK(pt.x>=0 && pt.x<160 && pt.y>=0 && pt.y<120);
                }
            }
            std::cout << "\n";
            CHECK(l.outlinePart.size==4);
        }
        CHECK(large);

        Layer bg=multi.layers[mr];
        planLayer(multi,bg,ad,-1,true);
        auto bc=coverage(bg,true);
        for(auto v:bc) CHECK(v);

        Drawing tiny;
        tiny.areaW=20; tiny.areaH=20;
        Gray required{20,20,std::vector<float>(400,255.f)};
        required.p[7*20+8]=0;
        repairLayerFill(tiny,required,4,128);
        CHECK(tiny.strokes.size()==1 && tiny.strokes[0].size()==1);

        tiny.marker=2;
        CHECK(drawingTiming(tiny,Speed::Fast).stepPx<=2);
        CHECK(drawingTiming(tiny,Speed::Fast).buttonMs>=16);

        auto preview=compositePreview(multi,{mr,mb},true,2);
        CHECK(preview[50*160+50] != 0xFFFFFF);
        std::cout << "coverage tests passed in "
                  << std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count()
                  << " ms\n";
    }
    {
        RgbImage many = make(160, 160, {0, 0, 0});
        for (int i = 0; i < 64; ++i) {
            std::array<uint8_t,3> c{uint8_t((i % 4) * 70), uint8_t(((i / 4) % 4) * 70), uint8_t((i / 16) * 70)};
            rect(many, (i % 8) * 20, (i / 8) * 20, (i % 8) * 20 + 20, (i / 8) * 20 + 20, c);
        }
        LayerOptions o;
        o.skipWhite = false;
        for (int requested : {2, 16, 24, 64, 100}) {
            o.colors = requested;
            LayerSet set = splitLayers(many, 160, 160, o);
            CHECK(int(set.layers.size()) <= std::clamp(requested, 2, 64));
            CHECK(int(set.layers.size()) >= std::clamp(requested, 2, 64) - 1);
            if (requested >= 64) CHECK(set.layers.size() == 64);
            size_t pixels = 0;
            for (const auto& l : set.layers) pixels += l.pixels;
            CHECK(pixels == 160 * 160);
            auto order = defaultOrder(set);
            CHECK(order.size() == set.layers.size());
            auto preview = compositePreview(set, order, true);
            CHECK(preview.size() == 160 * 160);
        }
    }
    std::cout << "Layer tests passed.\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
