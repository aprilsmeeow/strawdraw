#include "layers.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <numeric>
#include <mutex>
#include <array>
#include <thread>
#include <atomic>
#include <exception>
#include <stdexcept>

#include "image_loader.h"

namespace cd {
namespace {

struct Lab { double L, a, b; };

double lin(double c) {
    c /= 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

Lab toLab(double r, double g, double b) {
    double R = lin(r), G = lin(g), B = lin(b);
    double x = (0.4124 * R + 0.3576 * G + 0.1805 * B) / 0.95047;
    double y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
    double z = (0.0193 * R + 0.1192 * G + 0.9505 * B) / 1.08883;
    auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    double fx = f(x), fy = f(y), fz = f(z);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

double dist2(const Lab& p, const Lab& q) {
    double dL = p.L - q.L, da = p.a - q.a, db = p.b - q.b;
    return dL * dL + da * da + db * db;
}

struct Sample {
    Lab lab;
    double r, g, b;
    double weight;
};

struct Box {
    size_t begin, end;  // range in the sample index array
};

double axisValue(const Sample& s, int axis) {
    return axis == 0 ? s.lab.L : axis == 1 ? s.lab.a : s.lab.b;
}

}  // namespace

RgbImage loadColorImage(const std::filesystem::path& path) {
    RgbaImage rgba = loadRGBA(path);
    const int w = rgba.w, h = rgba.h;
    RgbImage img{w, h, std::vector<uint8_t>(size_t(w) * h * 3)};
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        int a = rgba.px[4 * i + 3];
        for (int k = 0; k < 3; ++k) {
            int v = rgba.px[4 * i + k];
            img.px[3 * i + k] = uint8_t((v * a + 255 * (255 - a) + 127) / 255);
        }
    }
    return img;
}

namespace { LayerSet splitBrightness(const RgbImage&, int, int, const LayerOptions&, const std::function<void()>&); }

LayerSet splitLayers(const RgbImage& image, int areaW, int areaH, const LayerOptions& opt,
                     const std::function<void()>& check) {
    auto run = [&] { if (check) check(); };
    if (image.w <= 0 || image.h <= 0 || image.px.size() != size_t(image.w) * image.h * 3)
        throw std::runtime_error("Invalid image.");
    if (areaW <= 0 || areaH <= 0 || size_t(areaW) * size_t(areaH) > 16u * 1024u * 1024u)
        throw std::runtime_error("Invalid or too large drawing area (maximum 16 megapixels).");
    if (opt.brightness) return splitBrightness(image, areaW, areaH, opt, check);
    int colors = std::clamp(opt.colors, 2, 64);

    double scale = std::min(double(areaW) / image.w, double(areaH) / image.h);
    int iw = std::clamp(int(std::lround(image.w * scale)), 1, areaW);
    int ih = std::clamp(int(std::lround(image.h * scale)), 1, areaH);
    int ox = (areaW - iw) / 2, oy = (areaH - ih) / 2;
    run();
    size_t n = size_t(image.w) * image.h;

    // Unique colors of the source image with counts. Quantizing before resizing keeps
    // flat colors exact; resizing first would blend edges into extra colors.
    std::vector<Sample> samples;
    std::vector<int> pixelSample(n);
    {
        std::vector<uint32_t> keys(n);
        for (size_t i = 0; i < n; ++i)
            keys[i] = (uint32_t(image.px[3 * i]) << 16) | (uint32_t(image.px[3 * i + 1]) << 8) | image.px[3 * i + 2];
        std::vector<uint32_t> sorted = keys;
        std::sort(sorted.begin(), sorted.end());
        std::vector<uint32_t> uniq;
        std::vector<double> counts;
        for (size_t i = 0; i < sorted.size();) {
            size_t j = i;
            while (j < sorted.size() && sorted[j] == sorted[i]) ++j;
            uniq.push_back(sorted[i]);
            counts.push_back(double(j - i));
            i = j;
        }
        for (size_t u = 0; u < uniq.size(); ++u) {
            uint32_t k = uniq[u];
            double r = (k >> 16) & 255, g = (k >> 8) & 255, b = k & 255;
            samples.push_back({toLab(r, g, b), r, g, b, counts[u]});
        }
        for (size_t i = 0; i < n; ++i)
            pixelSample[i] = int(std::lower_bound(uniq.begin(), uniq.end(), keys[i]) - uniq.begin());
    }
    run();


    std::vector<int> order(samples.size());
    std::iota(order.begin(), order.end(), 0);
    std::vector<Box> boxes{{0, order.size()}};

    auto boxRange = [&](const Box& bx, int axis) {
        double lo = 1e9, hi = -1e9;
        for (size_t i = bx.begin; i < bx.end; ++i) {
            double v = axisValue(samples[order[i]], axis);
            lo = std::min(lo, v); hi = std::max(hi, v);
        }
        return hi - lo;
    };

    std::vector<std::array<double, 3>> ranges(1);
    auto measure = [&](const Box& bx) {
        std::array<double, 3> lo{1e9, 1e9, 1e9}, hi{-1e9, -1e9, -1e9};
        for (size_t i = bx.begin; i < bx.end; ++i) {
            const Sample& sm = samples[order[i]];
            const double v[3] = {sm.lab.L, sm.lab.a, sm.lab.b};
            for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[k]); hi[k] = std::max(hi[k], v[k]); }
        }
        return std::array<double, 3>{hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    };
    (void)boxRange;
    ranges[0] = measure(boxes[0]);

    while (int(boxes.size()) < colors) {
        int best = -1, bestAxis = 0;
        double bestScore = 0;
        for (size_t bi = 0; bi < boxes.size(); ++bi) {
            if (boxes[bi].end - boxes[bi].begin < 2) continue;
            for (int axis = 0; axis < 3; ++axis) {
                double range = ranges[bi][axis];
                if (range > bestScore) { bestScore = range; best = int(bi); bestAxis = axis; }
            }
        }
        if (best < 0 || bestScore < 1e-6) break;
        Box bx = boxes[best];
        std::sort(order.begin() + bx.begin, order.begin() + bx.end, [&](int p, int q) {
            return axisValue(samples[p], bestAxis) < axisValue(samples[q], bestAxis);
        });
        double total = 0;
        for (size_t i = bx.begin; i < bx.end; ++i) total += samples[order[i]].weight;
        double acc = 0;
        size_t split = bx.begin;
        for (size_t i = bx.begin; i + 1 < bx.end; ++i) {
            acc += samples[order[i]].weight;
            split = i + 1;
            if (acc >= total / 2) break;
        }
        if (split <= bx.begin) split = bx.begin + 1;
        if (split >= bx.end) split = bx.end - 1;
        boxes[best] = {bx.begin, split};
        boxes.push_back({split, bx.end});
        ranges[best] = measure(boxes[best]);
        ranges.push_back(measure(boxes.back()));
        run();
    }

    struct Center { Lab lab; double r, g, b; };
    std::vector<Center> centers;
    for (const Box& bx : boxes) {
        double w = 0, L = 0, a = 0, b = 0, r = 0, g = 0, bl = 0;
        for (size_t i = bx.begin; i < bx.end; ++i) {
            const Sample& s = samples[order[i]];
            w += s.weight;
            L += s.lab.L * s.weight; a += s.lab.a * s.weight; b += s.lab.b * s.weight;
            r += s.r * s.weight; g += s.g * s.weight; bl += s.b * s.weight;
        }
        if (w <= 0) continue;
        centers.push_back({{L / w, a / w, b / w}, r / w, g / w, bl / w});
    }

    auto assignNearest = [&](std::vector<int>& out) {
        auto part = [&](size_t begin, size_t end) {
            int previous = 0;
            for (size_t i = begin; i < end; ++i) {
                double bestD = dist2(samples[i].lab, centers[previous].lab);
                int best = previous;
                for (size_t c = 0; c < centers.size(); ++c) {
                    const Lab& a = samples[i].lab;
                    const Lab& b = centers[c].lab;
                    double dL = a.L - b.L;
                    double d = dL * dL;
                    if (d > bestD || (d == bestD && int(c) >= best)) continue;
                    double da = a.a - b.a;
                    d += da * da;
                    if (d > bestD || (d == bestD && int(c) >= best)) continue;
                    double db = a.b - b.b;
                    d += db * db;
                    if (d < bestD || (d == bestD && int(c) < best)) { bestD = d; best = int(c); }
                }
                out[i] = best;
                previous = best;
            }
        };
        unsigned threads = 1;
        if (centers.size() > 16 && samples.size() >= 20000)
            threads = std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
        if (threads <= 1) { part(0, samples.size()); return; }
        std::vector<std::thread> pool;
        size_t chunk = (samples.size() + threads - 1) / threads;
        try {
            for (unsigned t = 1; t < threads; ++t) {
                size_t begin = std::min(samples.size(), size_t(t) * chunk);
                size_t end = std::min(samples.size(), begin + chunk);
                pool.emplace_back(part, begin, end);
            }
        } catch (...) {
            for (auto& t : pool) t.join();
            part(0, samples.size());
            return;
        }
        part(0, std::min(samples.size(), chunk));
        for (auto& t : pool) t.join();
    };

    // A few k-means rounds in Lab to settle the palette.
    std::vector<int> assign(samples.size(), 0);
    for (int iter = 0; iter < 8 && centers.size() > 1; ++iter) {
        assignNearest(assign);
        std::vector<double> w(centers.size()), L(centers.size()), a(centers.size()), b(centers.size());
        std::vector<double> r(centers.size()), g(centers.size()), bl(centers.size());
        for (size_t i = 0; i < samples.size(); ++i) {
            int c = assign[i];
            double wt = samples[i].weight;
            w[c] += wt; L[c] += samples[i].lab.L * wt; a[c] += samples[i].lab.a * wt; b[c] += samples[i].lab.b * wt;
            r[c] += samples[i].r * wt; g[c] += samples[i].g * wt; bl[c] += samples[i].b * wt;
        }
        double change = 0;
        for (size_t c = 0; c < centers.size(); ++c) {
            if (w[c] <= 0) continue;
            Center nc{{L[c] / w[c], a[c] / w[c], b[c] / w[c]}, r[c] / w[c], g[c] / w[c], bl[c] / w[c]};
            change = std::max(change, dist2(nc.lab, centers[c].lab));
            centers[c] = nc;
        }
        run();
        if (change < 0.01) break;
    }

    // Assign every source color to the nearest center.
    std::vector<int> sampleLabel(samples.size(), 0);
    if (!centers.empty()) assignNearest(sampleLabel);
    run();

    // Nearest-neighbor scale of the label map into the fitted rectangle.
    std::vector<int> label(size_t(iw) * ih, 0);
    for (int y = 0; y < ih; ++y) {
        int sy = std::min(image.h - 1, int((y + 0.5) * image.h / ih));
        for (int x = 0; x < iw; ++x) {
            int sx = std::min(image.w - 1, int((x + 0.5) * image.w / iw));
            label[size_t(y) * iw + x] = sampleLabel[pixelSample[size_t(sy) * image.w + sx]];
        }
    }
    std::vector<size_t> counts(centers.size(), 0);
    for (int l : label) ++counts[l];
    n = label.size();

    LayerSet set;
    set.areaW = areaW;
    set.areaH = areaH;
    std::vector<int> remap(centers.size(), -1);
    for (size_t c = 0; c < centers.size(); ++c) {
        if (!counts[c]) continue;
        Layer layer;
        layer.r = uint8_t(std::clamp(int(std::lround(centers[c].r)), 0, 255));
        layer.g = uint8_t(std::clamp(int(std::lround(centers[c].g)), 0, 255));
        layer.b = uint8_t(std::clamp(int(std::lround(centers[c].b)), 0, 255));
        layer.pixels = counts[c];
        layer.percent = 100.0 * double(counts[c]) / double(n);
        layer.background = opt.skipWhite && layer.r >= opt.whiteLevel && layer.g >= opt.whiteLevel &&
                           layer.b >= opt.whiteLevel;
        layer.mask = Gray{areaW, areaH, std::vector<float>(size_t(areaW) * areaH, 255.f)};
        remap[c] = int(set.layers.size());
        set.layers.push_back(std::move(layer));
    }
    for (int y = 0; y < ih; ++y)
        for (int x = 0; x < iw; ++x) {
            int c = remap[label[size_t(y) * iw + x]];
            if (c >= 0) set.layers[c].mask.p[size_t(y + oy) * areaW + (x + ox)] = 0.f;
        }

    std::stable_sort(set.layers.begin(), set.layers.end(), [](const Layer& p, const Layer& q) {
        double lp = 0.2126 * p.r + 0.7152 * p.g + 0.0722 * p.b;
        double lq = 0.2126 * q.r + 0.7152 * q.g + 0.0722 * q.b;
        return lp > lq;
    });

    set.imageX = ox; set.imageY = oy; set.imageW = iw; set.imageH = ih;
    set.options = opt;
    Options stroke = opt.stroke;
    stroke.autoContrast = false;
    auto plan = [&](Layer& layer) {
        run();
        // The mask is already at the drawing-area size, so generate keeps it 1:1.
        if (opt.plan.marker > 0) planLayer(set, layer, opt, -1, false, check);
        else layer.drawing = generate(layer.mask, areaW, areaH, stroke, check);
        layer.drawn = !layer.background;
    };
    unsigned threads = std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
    if (set.layers.size() > 16 && threads > 1) {
        std::atomic<size_t> next{0};
        std::exception_ptr error;
        std::mutex errorMutex;
        auto work = [&] {
            for (;;) {
                size_t i = next.fetch_add(1);
                if (i >= set.layers.size()) break;
                try { plan(set.layers[i]); }
                catch (...) {
                    std::lock_guard<std::mutex> lock(errorMutex);
                    if (!error) error = std::current_exception();
                    next.store(set.layers.size());
                    break;
                }
            }
        };
        std::vector<std::thread> pool;
        try {
            for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
        } catch (...) {
            // The main thread finishes any remaining layers.
        }
        work();
        for (auto& t : pool) t.join();
        if (error) std::rethrow_exception(error);
    } else {
        for (Layer& layer : set.layers) plan(layer);
    }
    return set;
}

std::vector<Band> evenBands(int n) {
    n = std::clamp(n, 2, 8);
    std::vector<Band> bands;
    for (int i = 0; i < n; ++i) {
        // Lightest first: band 0 ends at 255, band n-1 starts at 0.
        int hi = 255 - (i * 256) / n;
        int lo = 255 - ((i + 1) * 256) / n + 1;
        if (i == n - 1) lo = 0;
        bands.push_back({std::clamp(lo, 0, 255), std::clamp(hi, 0, 255)});
    }
    return bands;
}

namespace {
LayerSet splitBrightness(const RgbImage& image, int areaW, int areaH, const LayerOptions& opt,
                         const std::function<void()>& check) {
    auto run = [&] { if (check) check(); };
    std::vector<Band> bands = opt.bands.empty() ? evenBands(opt.bandCount) : opt.bands;
    if (bands.size() > 16) bands.resize(16);
    for (Band& b : bands) {
        b.from = std::clamp(b.from, 0, 255);
        b.to = std::clamp(b.to, 0, 255);
        if (b.from > b.to) std::swap(b.from, b.to);
    }
    double scale = std::min(double(areaW) / image.w, double(areaH) / image.h);
    int iw = std::clamp(int(std::lround(image.w * scale)), 1, areaW);
    int ih = std::clamp(int(std::lround(image.h * scale)), 1, areaH);
    int ox = (areaW - iw) / 2, oy = (areaH - ih) / 2;

    // Label every source pixel: first band (in list order) containing its brightness,
    // otherwise the nearest band. -1 only if there are no bands.
    auto lum = [&](size_t i) {
        return int(std::lround(0.299 * image.px[3 * i] + 0.587 * image.px[3 * i + 1] + 0.114 * image.px[3 * i + 2]));
    };
    int lut[256];
    for (int v = 0; v < 256; ++v) {
        int best = -1, bestD = 1 << 20;
        for (size_t b = 0; b < bands.size(); ++b) {
            if (v >= bands[b].from && v <= bands[b].to) { best = int(b); break; }
            int d = v < bands[b].from ? bands[b].from - v : v - bands[b].to;
            if (d < bestD) { bestD = d; best = int(b); }
        }
        lut[v] = best;
    }
    size_t n = size_t(image.w) * image.h;
    std::vector<int> srcLabel(n);
    for (size_t i = 0; i < n; ++i) srcLabel[i] = lut[lum(i)];
    run();

    LayerSet set;
    set.areaW = areaW;
    set.areaH = areaH;
    std::vector<int> remap(bands.size(), -1);
    std::vector<double> sr(bands.size()), sg(bands.size()), sb(bands.size());
    std::vector<size_t> counts(bands.size(), 0), srcCounts(bands.size(), 0);
    for (size_t i = 0; i < n; ++i) {
        int b = srcLabel[i];
        if (b < 0) continue;
        ++srcCounts[b];
        sr[b] += image.px[3 * i]; sg[b] += image.px[3 * i + 1]; sb[b] += image.px[3 * i + 2];
    }
    std::vector<int> label(size_t(iw) * ih, -1);
    for (int y = 0; y < ih; ++y) {
        int sy = std::min(image.h - 1, int((y + 0.5) * image.h / ih));
        for (int x = 0; x < iw; ++x) {
            int sx = std::min(image.w - 1, int((x + 0.5) * image.w / iw));
            int b = srcLabel[size_t(sy) * image.w + sx];
            label[size_t(y) * iw + x] = b;
            if (b >= 0) ++counts[b];
        }
    }
    for (size_t b = 0; b < bands.size(); ++b) {
        Layer layer;
        if (srcCounts[b]) {
            layer.r = uint8_t(std::lround(sr[b] / srcCounts[b]));
            layer.g = uint8_t(std::lround(sg[b] / srcCounts[b]));
            layer.b = uint8_t(std::lround(sb[b] / srcCounts[b]));
        } else {
            int mid = (bands[b].from + bands[b].to) / 2;
            layer.r = layer.g = layer.b = uint8_t(mid);
        }
        layer.pixels = counts[b];
        layer.percent = 100.0 * double(counts[b]) / double(label.size());
        layer.background = opt.skipWhite && srcCounts[b] && layer.r >= opt.whiteLevel &&
                           layer.g >= opt.whiteLevel && layer.b >= opt.whiteLevel;
        layer.bandFrom = bands[b].from;
        layer.bandTo = bands[b].to;
        layer.mask = Gray{areaW, areaH, std::vector<float>(size_t(areaW) * areaH, 255.f)};
        remap[b] = int(set.layers.size());
        set.layers.push_back(std::move(layer));
    }
    for (int y = 0; y < ih; ++y)
        for (int x = 0; x < iw; ++x) {
            int b = label[size_t(y) * iw + x];
            if (b >= 0) set.layers[remap[b]].mask.p[size_t(y + oy) * areaW + (x + ox)] = 0.f;
        }
    set.imageX = ox; set.imageY = oy; set.imageW = iw; set.imageH = ih;
    set.options = opt;
    Options stroke = opt.stroke;
    stroke.autoContrast = false;
    for (Layer& layer : set.layers) {
        run();
        if (opt.plan.marker > 0) planLayer(set, layer, opt, -1, false, check);
        else layer.drawing = generate(layer.mask, areaW, areaH, stroke, check);
        layer.drawn = !layer.background && layer.pixels > 0;
    }
    return set;
}
}  // namespace

namespace {
using Mask = std::vector<uint8_t>;

// Squared Euclidean distance to the nearest seed pixel (Felzenszwalb-Huttenlocher).
void distanceLine(const float* f, float* d, int n, std::vector<int>& v, std::vector<double>& z) {
    int k = 0;
    v[0] = 0;
    z[0] = -1e30;
    z[1] = 1e30;
    for (int q = 1; q < n; ++q) {
        double x;
        while (true) {
            int p = v[k];
            x = ((double(f[q]) + double(q) * q) - (double(f[p]) + double(p) * p)) / (2.0 * (q - p));
            if (k > 0 && x <= z[k]) --k;
            else break;
        }
        ++k;
        v[k] = q;
        z[k] = x;
        z[k + 1] = 1e30;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[k + 1] < q) ++k;
        double dx = q - v[k];
        d[q] = float(dx * dx + f[v[k]]);
    }
}

std::vector<float> distanceTo(const Mask& seed, int w, int h, const std::function<void()>& check) {
    const float inf = 1e12f;
    std::vector<float> tmp(seed.size()), out(seed.size());
    int m = std::max(w, h);
    std::vector<float> f(size_t(m), 0), d(size_t(m), 0);
    std::vector<int> v(size_t(m), 0);
    std::vector<double> z(size_t(m) + 1, 0);
    for (int y = 0; y < h; ++y) {
        if ((y & 127) == 0 && check) check();
        for (int x = 0; x < w; ++x) f[x] = seed[size_t(y) * w + x] ? 0.f : inf;
        distanceLine(f.data(), d.data(), w, v, z);
        std::copy(d.begin(), d.begin() + w, tmp.begin() + ptrdiff_t(size_t(y) * w));
    }
    for (int x = 0; x < w; ++x) {
        if ((x & 127) == 0 && check) check();
        for (int y = 0; y < h; ++y) f[y] = tmp[size_t(y) * w + x];
        distanceLine(f.data(), d.data(), h, v, z);
        for (int y = 0; y < h; ++y) out[size_t(y) * w + x] = d[y];
    }
    return out;
}

bool anySet(const Mask& m) {
    return std::any_of(m.begin(), m.end(), [](uint8_t v) { return v != 0; });
}

Mask dilateMask(const Mask& m, int w, int h, int radius, const std::function<void()>& check) {
    if (radius <= 0 || !anySet(m)) return m;
    auto d = distanceTo(m, w, h, check);
    Mask out(m.size(), 0);
    float r2 = float(radius) * float(radius);
    for (size_t i = 0; i < m.size(); ++i) out[i] = d[i] <= r2 ? 1 : 0;
    return out;
}

struct Bounds { int x, y, w, h; };

// Centers where a round marker of the given diameter stays inside the mask.
Mask erodeMask(const Mask& m, int w, int h, double diameter, Bounds bounds, const std::function<void()>& check) {
    Mask inverse(m.size(), 0);
    for (size_t i = 0; i < m.size(); ++i) inverse[i] = m[i] ? 0 : 1;
    std::vector<float> d;
    bool haveOutside = anySet(inverse);
    if (haveOutside) d = distanceTo(inverse, w, h, check);
    Mask out(m.size(), 0);
    double r = diameter / 2.0;
    for (int y = bounds.y; y < bounds.y + bounds.h; ++y)
        for (int x = bounds.x; x < bounds.x + bounds.w; ++x) {
            size_t i = size_t(y) * w + x;
            if (!m[i]) continue;
            // Distance in pixels to the boundary; allow half a pixel for rasterization.
            double edge = std::min({double(x - bounds.x) + 0.5, double(bounds.x + bounds.w - 1 - x) + 0.5,
                                    double(y - bounds.y) + 0.5, double(bounds.y + bounds.h - 1 - y) + 0.5});
            double inside = haveOutside ? std::sqrt(double(d[i])) - 0.5 : 1e12;
            if (std::min(edge, inside) + 0.5 >= r) out[i] = 1;
        }
    return out;
}

Gray grayMask(const Mask& m, int w, int h) {
    Gray g{w, h, std::vector<float>(m.size(), 255.f)};
    for (size_t i = 0; i < m.size(); ++i) if (m[i]) g.p[i] = 0.f;
    return g;
}

void clampDrawing(Drawing& d, Bounds b) {
    for (auto& s : d.strokes)
        for (auto& p : s) {
            p.x = std::clamp(p.x, b.x, b.x + b.w - 1);
            p.y = std::clamp(p.y, b.y, b.y + b.h - 1);
        }
}

int pitchFor(double diameter, const LayerPlanOptions& plan, const Options& stroke) {
    double pitch = 0.55 * diameter;
    if (plan.manualSpacing && plan.marker > 0) pitch = double(stroke.spacing) * diameter / plan.marker;
    return std::clamp(int(std::lround(pitch)), 1, 100);
}

Drawing makeFill(const Mask& m, int w, int h, Options o, double diameter, int spacing, bool extend,
                 Bounds bounds, const std::function<void()>& check) {
    Drawing d;
    d.areaW = w; d.areaH = h; d.imageW = w; d.imageH = h;
    d.marker = diameter;
    if (!anySet(m)) return d;
    o.mode = Mode::Fill;
    o.autoContrast = false;
    o.fillThreshold = 128;
    o.spacing = spacing;
    o.fillMarker = diameter;
    o.extendFillEnds = extend;
    d = generate(grayMask(m, w, h), w, h, o, check);
    d.marker = diameter;
    clampDrawing(d, bounds);
    return d;
}
}  // namespace

void planLayer(const LayerSet& set, Layer& layer, const LayerOptions& opt, int overrideSize, bool fullBackground,
               const std::function<void()>& check) {
    const auto& pl = opt.plan;
    int w = set.areaW, h = set.areaH;
    size_t n = size_t(w) * h;
    Options o = opt.stroke;
    o.autoContrast = false;
    double scale = std::max(0.05, pl.scale);

    Bounds image{set.imageX, set.imageY, set.imageW > 0 ? set.imageW : w, set.imageH > 0 ? set.imageH : h};
    Bounds bounds = fullBackground ? Bounds{0, 0, w, h} : image;

    int fillSize = overrideSize >= 0 ? overrideSize : pl.fillSize;
    double diameter = overrideSize >= 0 ? overrideSize / scale : pl.marker;
    std::vector<int> sizes;
    if (overrideSize < 0 && !o.dither) sizes = pl.sizes;
    std::sort(sizes.begin(), sizes.end(), std::greater<int>());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    sizes.erase(std::remove_if(sizes.begin(), sizes.end(), [](int v) { return v <= 0; }), sizes.end());
    if (sizes.size() == 1) {
        fillSize = sizes.front();
        diameter = fillSize / scale;
        sizes.clear();
    }

    layer.fillParts.clear();
    layer.outlinePart = SizeDrawing{};
    layer.plannedOverride = overrideSize;
    layer.plannedBackground = fullBackground;
    layer.drawing = Drawing{};
    layer.drawing.areaW = w; layer.drawing.areaH = h;
    layer.drawing.imageW = w; layer.drawing.imageH = h;

    Mask original(n, 0);
    for (size_t i = 0; i < n; ++i)
        original[i] = fullBackground || layer.mask.p[i] < o.fillThreshold ? 1 : 0;

    if (o.mode == Mode::Fill || o.mode == Mode::Both || fullBackground) {
        // Adaptive fills use the smallest marker for automatic overlap, preserving fine edges.
        double base = sizes.empty() ? diameter : sizes.back() / scale;
        int overlap = pl.overlap < 0 ? (base > 0 ? std::max(1, int(std::lround(base / 2.0))) : 0) : pl.overlap;
        overlap = std::clamp(overlap, 0, 200);
        Mask expanded = fullBackground ? original : dilateMask(original, w, h, overlap, check);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (x < bounds.x || x >= bounds.x + bounds.w || y < bounds.y || y >= bounds.y + bounds.h)
                    expanded[size_t(y) * w + x] = 0;

        Options fillOpt = o;
        if (fullBackground) fillOpt.dither = false;

        if (sizes.empty()) {
            int spacing = o.spacing;
            if (overrideSize >= 0 || !pl.sizes.empty()) spacing = pitchFor(diameter, pl, o);
            Drawing d = makeFill(expanded, w, h, fillOpt, diameter, spacing, true, bounds, check);
            if (!fillOpt.dither && anySet(original)) {
                repairLayerFill(d, grayMask(original, w, h), diameter, 128, check);
                clampDrawing(d, bounds);
            }
            layer.fillParts.push_back({fillSize, std::move(d)});
        } else {
            Mask covered(n, 0);
            Mask full = expanded;
            for (size_t k = 0; k < sizes.size(); ++k) {
                if (check) check();
                int size = sizes[k];
                double dia = size / scale;
                bool last = k + 1 == sizes.size();
                Mask remaining(n, 0);
                bool anyRemaining = false;
                for (size_t i = 0; i < n; ++i) {
                    // Later passes must cover the layer itself; the overlap area may also be covered.
                    if (original[i] && !covered[i]) { remaining[i] = 1; anyRemaining = true; }
                }
                if (!anyRemaining) break;

                Drawing d;
                if (!last) {
                    Mask centers = erodeMask(full, w, h, dia, bounds, check);
                    if (k > 0) {
                        Mask near = dilateMask(remaining, w, h, std::max(1, int(std::lround(dia / 2.0))), check);
                        for (size_t i = 0; i < n; ++i) centers[i] = centers[i] && near[i] ? 1 : 0;
                    }
                    d = makeFill(centers, w, h, fillOpt, dia, pitchFor(dia, pl, o), false, bounds, check);
                } else {
                    // Use the expanded mask near the remaining pixels so the last pass also
                    // covers seams, while avoiding redrawing the already filled interior.
                    Mask target = remaining;
                    if (overlap > 0 && !fullBackground) {
                        Mask near = dilateMask(remaining, w, h, std::max(1, int(std::lround(dia / 2.0))), check);
                        for (size_t i = 0; i < n; ++i)
                            if (!covered[i] && full[i] && near[i]) target[i] = 1;
                    }
                    d = makeFill(target, w, h, fillOpt, dia, pitchFor(dia, pl, o), true, bounds, check);
                    // Repair gaps using all coverage accumulated so far.
                    Mask missing(n, 0);
                    Mask passCovered(n, 0);
                    stampCoverage(d, dia, passCovered);
                    bool anyMissing = false;
                    for (size_t i = 0; i < n; ++i)
                        if (original[i] && !covered[i] && !passCovered[i]) { missing[i] = 1; anyMissing = true; }
                    if (anyMissing) {
                        Drawing previous;
                        previous.areaW = w; previous.areaH = h;
                        // Start from the current pass; pixels covered by earlier passes are excluded
                        // from the required mask.
                        repairLayerFill(d, grayMask(missing, w, h), dia, 128, check);
                        clampDrawing(d, bounds);
                    }
                }
                stampCoverage(d, dia, covered);
                if (!d.strokes.empty()) layer.fillParts.push_back({size, std::move(d)});
            }
        }
    }

    if (!fullBackground && (o.mode == Mode::Outline || o.mode == Mode::Both)) {
        Options outOpt = o;
        outOpt.mode = Mode::Outline;
        outOpt.fillMarker = 0;
        Drawing d = generate(layer.mask, w, h, outOpt, check);
        int size = overrideSize >= 0 ? overrideSize : pl.outlineSize;
        d.marker = overrideSize >= 0 ? overrideSize / scale : (pl.outlineMarker > 0 ? pl.outlineMarker : pl.marker);
        layer.outlinePart = {size, std::move(d)};
    }

    for (const auto& part : layer.fillParts)
        layer.drawing.strokes.insert(layer.drawing.strokes.end(), part.drawing.strokes.begin(), part.drawing.strokes.end());
    if (!layer.outlinePart.drawing.strokes.empty())
        layer.drawing.strokes.insert(layer.drawing.strokes.end(), layer.outlinePart.drawing.strokes.begin(),
                                     layer.outlinePart.drawing.strokes.end());
}

std::vector<int> defaultOrder(const LayerSet& set) {
    std::vector<int> idx(set.layers.size());
    std::iota(idx.begin(), idx.end(), 0);
    std::stable_sort(idx.begin(), idx.end(), [&](int p, int q) {
        const Layer& a = set.layers[p];
        const Layer& b = set.layers[q];
        if (a.pixels != b.pixels) return a.pixels > b.pixels;
        double la = 0.2126 * a.r + 0.7152 * a.g + 0.0722 * a.b;
        double lb = 0.2126 * b.r + 0.7152 * b.g + 0.0722 * b.b;
        return la > lb;
    });
    return idx;
}

std::vector<uint32_t> compositePreview(const LayerSet& set, const std::vector<int>& layers, bool realColors, int brush) {
    std::vector<uint32_t> out(size_t(set.areaW) * set.areaH, 0x00FFFFFF);
    for (int li : layers) {
        if (li < 0 || li >= int(set.layers.size())) continue;
        const Layer& layer = set.layers[li];
        if (!layer.drawing.areaW) continue;
        uint32_t color = realColors ? (uint32_t(layer.r) << 16) | (uint32_t(layer.g) << 8) | layer.b : 0;
        if (!layer.fillParts.empty() || !layer.outlinePart.drawing.strokes.empty()) {
            std::vector<uint8_t> covered(out.size(), 0);
            for (const auto& part : layer.fillParts)
                stampCoverage(part.drawing, part.drawing.marker, covered);
            if (!layer.outlinePart.drawing.strokes.empty())
                stampCoverage(layer.outlinePart.drawing, layer.outlinePart.drawing.marker, covered);
            for (size_t i = 0; i < out.size(); ++i)
                if (covered[i]) out[i] = color;
            continue;
        }
        auto mask = renderPreview(layer.drawing, std::max(1, brush));
        for (size_t i = 0; i < mask.size() && i < out.size(); ++i)
            if (mask[i] < 128) out[i] = color;
    }
    return out;
}

double layersEstimateMs(const LayerSet& set, const std::vector<int>& layers, Speed speed) {
    double ms = 0;
    for (int li : layers)
        if (li >= 0 && li < int(set.layers.size())) {
            const Layer& l = set.layers[li];
            if (!l.fillParts.empty() || !l.outlinePart.drawing.strokes.empty()) {
                for (const auto& part : l.fillParts)
                    ms += estimateMs(part.drawing, speed) + 5.0 * part.drawing.strokes.size();
                ms += estimateMs(l.outlinePart.drawing, speed) + 5.0 * l.outlinePart.drawing.strokes.size();
            } else ms += estimateMs(l.drawing, speed);
        }
    return ms;
}

}  // namespace cd
