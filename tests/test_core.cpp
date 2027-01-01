#include "../src/core.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(c) do { if (!(c)) throw std::runtime_error(std::string("Check failed at line ") + std::to_string(__LINE__) + ": " #c); } while (0)

namespace fs = std::filesystem;
using namespace cd;

Gray solid(int w, int h, float v) { return {w, h, std::vector<float>(size_t(w) * h, v)}; }

double travel(const std::vector<Stroke>& s) {
    double t = 0;
    for (size_t i = 1; i < s.size(); ++i)
        t += std::hypot(s[i].front().x - s[i-1].back().x, s[i].front().y - s[i-1].back().y);
    return t;
}

void bounds(const Drawing& d) {
    CHECK(d.imageW > 0 && d.imageH > 0);
    CHECK(d.offsetX == (d.areaW - d.imageW) / 2);
    CHECK(d.offsetY == (d.areaH - d.imageH) / 2);
    for (const auto& s : d.strokes) {
        CHECK(!s.empty());
        for (auto p : s) {
            CHECK(p.x >= d.offsetX && p.y >= d.offsetY);
            CHECK(p.x < d.offsetX + d.imageW && p.y < d.offsetY + d.imageH);
        }
    }
}

int main(int argc, char** argv) {
  try {
    fs::path in = argc > 1 ? argv[1] : "samples";
    fs::path out = argc > 2 ? argv[2] : "samples";
    fs::create_directories(out);

    const uint8_t rgba[] = {
        0, 0, 0, 0,
        0, 0, 0, 255,
        0, 0, 0, 128,
        255, 255, 255, 255,
        255, 0, 0, 255
    };
    Gray alpha = fromRGBA(rgba, 5, 1);
    CHECK(std::abs(alpha.p[0] - 255) < .01);
    CHECK(std::abs(alpha.p[1]) < .01);
    CHECK(std::abs(alpha.p[2] - 127) < .01);
    CHECK(std::abs(alpha.p[3] - 255) < .01);
    CHECK(std::abs(alpha.p[4] - 76.245f) < .01);

    Gray low{2, 1, {100, 150}};
    autoContrast(low);
    CHECK(low.p[0] == 0 && low.p[1] == 255);
    Gray uniform = solid(4, 4, 80);
    autoContrast(uniform);
    CHECK(uniform.p[0] == 80);

    Gray checker{2, 2, {0, 255, 255, 0}};
    CHECK(std::abs(resize(checker, 1, 1).p[0] - 127.5f) < .01);
    Gray up = resize(solid(2, 2, 77), 7, 9);
    for (float v : up.p) CHECK(std::abs(v - 77) < .01);

    Stroke line;
    for (int x = 0; x <= 20; ++x) line.push_back({x, 3});
    CHECK(simplify(line).size() == 2);
    Stroke loop{{0,0},{10,0},{20,0},{20,10},{20,20},{10,20},{0,20},{0,10},{0,0}};
    auto simple = simplify(loop);
    CHECK(simple.front() == simple.back() && simple.size() == 5);

    auto interp = interpolate({0,0}, {-21, 13}, 4);
    CHECK(interp.back() == (Point{-21, 13}));
    Point prev{0,0};
    for (auto p : interp) { CHECK(std::hypot(p.x-prev.x, p.y-prev.y) <= 4.75); prev = p; }

    for (int mode = 1; mode <= 3; ++mode) {
        Options o; o.mode = Mode(mode);
        CHECK(generate(solid(20, 20, 255), 100, 80, o).strokes.empty());
        for (auto size : {Point{1,1}, Point{1,20}, Point{20,1}, Point{2,2}}) {
            auto d = generate(solid(size.x, size.y, 0), 5, 5, o);
            bounds(d);
        }
    }

    Options fill; fill.mode = Mode::Fill; fill.spacing = 3;
    auto black = generate(solid(20, 10, 0), 40, 40, fill);
    CHECK(black.imageW == 40 && black.imageH == 20);
    CHECK(black.offsetY == 10 && black.offsetX == 0);
    bounds(black);
    CHECK(black.strokes.size() == 1);
    std::vector<int> rows;
    for (auto p : black.strokes[0]) if (rows.empty() || rows.back() != p.y) rows.push_back(p.y);
    CHECK(rows == (std::vector<int>{11,14,17,20,23,26,29}));
    for (const auto& s : black.strokes)
        for (auto p : s) CHECK((p.y - 11) % 3 == 0);

    Gray speck = solid(60, 60, 255);
    speck.p[5 * 60 + 5] = 0;
    for (int y = 15; y < 45; ++y)
        for (int x = 15; x < 45; ++x) speck.p[y * 60 + x] = 0;
    Options outline;
    auto edges = generate(speck, 60, 60, outline);
    CHECK(!edges.strokes.empty());
    CHECK(edges.strokes.size() <= 3);
    for (const auto& s : edges.strokes)
        for (auto p : s) CHECK(p.x >= 12 && p.y >= 12);

    auto dithered = fill;
    dithered.dither = true;
    dithered.spacing = 2;
    auto mid = generate(solid(100, 100, 128), 100, 100, dithered);
    CHECK(!mid.strokes.empty());
    CHECK(generate(solid(100, 100, 255), 100, 100, dithered).strokes.empty());

    std::vector<Stroke> unordered{
        {{0,0},{10,0}}, {{100,0},{110,0}}, {{20,0},{11,0}}, {{90,0},{80,0}}, {{30,0},{40,0}}
    };
    double before = travel(unordered);
    orderStrokes(unordered);
    CHECK(unordered.size() == 5);
    CHECK(travel(unordered) < before);

    bool threw = false;
    try { generate(solid(2,2,0), 0, 10, fill); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { generate(solid(20,20,0), 20, 20, fill, [] { throw std::runtime_error("cancel"); }); }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { loadImage(out / "does-not-exist.png"); } catch (const std::exception&) { threw = true; }
    CHECK(threw);

    struct Case { const char* file; const char* name; Mode mode; bool dither; bool contrast; };
    std::vector<Case> cases = {
        {"logo.png", "logo-outline.png", Mode::Outline, false, false},
        {"logo.png", "logo-fill.png", Mode::Fill, false, false},
        {"logo.png", "logo-both.png", Mode::Both, false, false},
        {"scene.jpg", "scene-outline.png", Mode::Outline, false, true},
        {"scene.jpg", "scene-dither.png", Mode::Fill, true, true},
        {"scene.jpg", "scene-both-dither.png", Mode::Both, true, true},
    };
    if (fs::exists(in / "photo.jpg")) {
        cases.push_back({"photo.jpg", "photo-outline.png", Mode::Outline, false, true});
        cases.push_back({"photo.jpg", "photo-dither.png", Mode::Fill, true, true});
    }
    for (const auto& c : cases) {
        Gray image = loadImage(in / c.file);
        Options o;
        o.mode = c.mode; o.dither = c.dither; o.autoContrast = c.contrast;
        auto start = std::chrono::steady_clock::now();
        Drawing d = generate(image, 640, 480, o);
        double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        bounds(d);
        CHECK(!d.strokes.empty());
        double sourceRatio = double(image.w) / image.h;
        CHECK(std::abs(double(d.imageW) - d.imageH * sourceRatio) <= std::max(1.0, sourceRatio));
        CHECK(d.imageW == d.areaW || d.imageH == d.areaH);
        savePreview(out / c.name, d, o.spacing);
        Gray saved = loadImage(out / c.name);
        auto rendered = renderPreview(d, o.spacing);
        CHECK(saved.w == d.areaW && saved.h == d.areaH);
        for (size_t i = 0; i < rendered.size(); ++i) CHECK(saved.p[i] == rendered[i]);
        std::cout << c.name << ": " << d.strokes.size() << " strokes, estimated "
                  << estimateMs(d, o.speed) / 1000 << " s, processing " << sec << " s\n";
    }
    // Decode the other supported formats.
    {
        for (const char* ext : {"bmp", "gif"}) {
            fs::path f = out / (std::string("format-test.") + ext);
            std::ofstream o(f, std::ios::binary);
            if (std::string(ext) == "bmp") {
                const uint8_t bmp[] = {
                    'B','M', 58,0,0,0, 0,0,0,0, 54,0,0,0,
                    40,0,0,0, 1,0,0,0, 1,0,0,0, 1,0, 24,0,
                    0,0,0,0, 4,0,0,0, 0,0,0,0, 0,0,0,0,
                    0,0,0,0, 0,0,0,0,
                    0,0,0,0
                };
                o.write(reinterpret_cast<const char*>(bmp), sizeof(bmp));
            } else {
                // 1x1 black GIF.
                const uint8_t gif[] = {
                    'G','I','F','8','9','a', 1,0,1,0, 0x80,0,0,
                    0,0,0, 255,255,255,
                    0x2c, 0,0,0,0, 1,0,1,0, 0,
                    2, 2, 0x44, 0x01, 0, 0x3b
                };
                o.write(reinterpret_cast<const char*>(gif), sizeof(gif));
            }
            o.close();
            Gray decoded = loadImage(f);
            CHECK(decoded.w == 1 && decoded.h == 1 && decoded.p[0] == 0);
            fs::remove(f);
        }
    }

    std::cout << "All tests passed.\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
