#include "core.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>

#include "image_loader.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace cd {
namespace {
constexpr size_t kMaxArea = 16u * 1024u * 1024u;

void run(const std::function<void()>& c) { if (c) c(); }

double dist2(Point a, Point b) {
    double x = double(a.x) - b.x, y = double(a.y) - b.y;
    return x * x + y * y;
}

double length(const Stroke& s) {
    double l = 0;
    for (size_t i = 1; i < s.size(); ++i) l += std::sqrt(dist2(s[i - 1], s[i]));
    return l;
}

struct Weights {
    struct Tap { int i; float w; };
    std::vector<std::vector<Tap>> v;
};

Weights weights(int src, int dst) {
    Weights out;
    out.v.resize(dst);
    for (int i = 0; i < dst; ++i) {
        if (src == dst) {
            out.v[i].push_back({i, 1.f});
        } else if (dst < src) {
            double a = double(i) * src / dst, b = double(i + 1) * src / dst;
            for (int j = int(std::floor(a)); j < src && j < b; ++j) {
                double overlap = std::min(b, double(j + 1)) - std::max(a, double(j));
                if (overlap > 1e-9) out.v[i].push_back({j, float(overlap / (b - a))});
            }
        } else {
            double f = (i + 0.5) * src / dst - 0.5;
            f = std::clamp(f, 0.0, double(src - 1));
            int j = int(std::floor(f));
            float t = float(f - j);
            out.v[i].push_back({j, 1.f - t});
            if (j + 1 < src && t > 0) out.v[i].push_back({j + 1, t});
        }
    }
    return out;
}

Gray blur(const Gray& g) {
    Gray o{g.w, g.h, std::vector<float>(g.p.size())};
    const int k[3] = {1, 2, 1};
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x) {
            float sum = 0;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                    sum += k[j + 1] * k[i + 1] * g.at(x + i, y + j);
            o.p[size_t(y) * g.w + x] = sum / 16.f;
        }
    return o;
}

const int dx8[8] = {0, 1, 1, 1, 0, -1, -1, -1};
const int dy8[8] = {-1, -1, 0, 1, 1, 1, 0, -1};

void thin(std::vector<uint8_t>& e, int w, int h, const std::function<void()>& check) {
    std::vector<int> active, remove;
    for (size_t i = 0; i < e.size(); ++i) if (e[i]) active.push_back(int(i));
    bool changed = true;
    while (changed) {
        changed = false;
        for (int pass = 0; pass < 2; ++pass) {
            run(check);
            remove.clear();
            size_t keep = 0;
            for (int idx : active) {
                if (!e[idx]) continue;
                active[keep++] = idx;
                int x = idx % w, y = idx / w;
                int n[8];
                int count = 0;
                for (int k = 0; k < 8; ++k) {
                    int nx = x + dx8[k], ny = y + dy8[k];
                    n[k] = (nx >= 0 && ny >= 0 && nx < w && ny < h) ? e[size_t(ny) * w + nx] : 0;
                    count += n[k];
                }
                if (count < 2 || count > 6) continue;
                int transitions = 0;
                for (int k = 0; k < 8; ++k) if (!n[k] && n[(k + 1) % 8]) ++transitions;
                if (transitions != 1) continue;
                bool del;
                if (pass == 0)
                    del = !(n[0] && n[2] && n[4]) && !(n[2] && n[4] && n[6]);
                else
                    del = !(n[0] && n[2] && n[6]) && !(n[0] && n[4] && n[6]);
                if (del) remove.push_back(idx);
            }
            active.resize(keep);
            for (int idx : remove) e[idx] = 0;
            if (!remove.empty()) changed = true;
        }
    }
}

std::vector<Stroke> outlines(const Gray& g, const Options& opt, const std::function<void()>& check) {
    int w = g.w, h = g.h;
    size_t n = g.p.size();
    Gray b = blur(g);
    std::vector<float> mag(n), gx(n), gy(n);
    for (int y = 0; y < h; ++y) {
        if ((y & 63) == 0) run(check);
        for (int x = 0; x < w; ++x) {
            float xg = (b.at(x + 1, y - 1) + 2 * b.at(x + 1, y) + b.at(x + 1, y + 1)
                      - b.at(x - 1, y - 1) - 2 * b.at(x - 1, y) - b.at(x - 1, y + 1)) / 4.f;
            float yg = (b.at(x - 1, y + 1) + 2 * b.at(x, y + 1) + b.at(x + 1, y + 1)
                      - b.at(x - 1, y - 1) - 2 * b.at(x, y - 1) - b.at(x + 1, y - 1)) / 4.f;
            size_t i = size_t(y) * w + x;
            gx[i] = xg; gy[i] = yg;
            mag[i] = std::sqrt(xg * xg + yg * yg);
        }
    }
    auto M = [&](int x, int y) {
        x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1);
        return mag[size_t(y) * w + x];
    };
    std::vector<uint8_t> candidate(n), e(n);
    std::vector<int> stack;
    float hi = float(opt.edgeThreshold), lo = hi * 0.5f;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            size_t i = size_t(y) * w + x;
            float m = mag[i];
            if (m < lo || m <= 0.0001f) continue;
            float ax = std::abs(gx[i]), ay = std::abs(gy[i]);
            int dx = 1, dy = 0;
            if (ay > ax * 2.4142f) { dx = 0; dy = 1; }
            else if (ax > ay * 2.4142f) { dx = 1; dy = 0; }
            else { dx = 1; dy = (gx[i] * gy[i] >= 0) ? 1 : -1; }
            float a = M(x - dx, y - dy), c = M(x + dx, y + dy);
            // Asymmetric ties keep equal plateaus from becoming double lines.
            if (m >= a && m > c) {
                candidate[i] = 1;
                if (m >= hi) { e[i] = 1; stack.push_back(int(i)); }
            }
        }
    while (!stack.empty()) {
        int i = stack.back(); stack.pop_back();
        int x = i % w, y = i / w;
        for (int k = 0; k < 8; ++k) {
            int nx = x + dx8[k], ny = y + dy8[k];
            if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
            size_t j = size_t(ny) * w + nx;
            if (candidate[j] && !e[j]) { e[j] = 1; stack.push_back(int(j)); }
        }
    }
    thin(e, w, h, check);

    auto has = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < w && y < h && e[size_t(y) * w + x];
    };
    // Ignore diagonal shortcuts when an orthogonal path already connects the pixels.
    auto neighbors = [&](int i, std::array<int, 8>& out) {
        int x = i % w, y = i / w, count = 0;
        for (int k = 0; k < 8; ++k) {
            int dx = dx8[k], dy = dy8[k];
            if (!has(x + dx, y + dy)) continue;
            if (dx && dy && (has(x + dx, y) || has(x, y + dy))) continue;
            out[count++] = (y + dy) * w + (x + dx);
        }
        return count;
    };

    std::vector<uint8_t> seen(n);
    std::vector<Stroke> result;
    std::array<int, 8> nb{};
    int iteration = 0;

    auto walk = [&](int start) {
        if ((++iteration & 255) == 0) run(check);
        std::vector<int> path{start};
        seen[start] = 1;
        int prev = -1, cur = start;
        while (true) {
            int count = neighbors(cur, nb);
            int best = -1;
            double bestScore = -1e9;
            for (int k = 0; k < count; ++k) {
                int j = nb[k];
                if (seen[j]) continue;
                double score = 0;
                double vx = j % w - cur % w, vy = j / w - cur / w;
                if (prev >= 0) {
                    double px = cur % w - prev % w, py = cur / w - prev / w;
                    score = (vx * px + vy * py) / (std::hypot(vx, vy) * std::hypot(px, py));
                }
                if (vx != 0 && vy != 0) score -= 0.1;
                if (score > bestScore) { bestScore = score; best = j; }
            }
            if (best < 0) break;
            seen[best] = 1;
            path.push_back(best);
            prev = cur; cur = best;
        }
        int count = neighbors(cur, nb);
        if (path.size() >= 4 && std::find(nb.begin(), nb.begin() + count, start) != nb.begin() + count) {
            path.push_back(start);
        } else {
            // Join the end of a branch to the contour it meets.
            for (int k = 0; k < count; ++k) {
                int j = nb[k];
                if (j != prev && j != start) { path.push_back(j); break; }
            }
        }
        Stroke s;
        s.reserve(path.size());
        for (int i : path) s.push_back({i % w, i / w});
        int minX = s.front().x, maxX = minX, minY = s.front().y, maxY = minY;
        for (Point p : s) {
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        }
        int extent = std::max(maxX - minX, maxY - minY);
        if (s.size() >= 4 && length(s) >= 4.0 && extent > 2)
            result.push_back(simplify(s, 1.0));
    };

    for (size_t i = 0; i < n; ++i)
        if (e[i] && !seen[i] && neighbors(int(i), nb) == 1) walk(int(i));
    for (size_t i = 0; i < n; ++i)
        if (e[i] && !seen[i]) walk(int(i));
    return result;
}

std::vector<Stroke> joinFills(const std::vector<Stroke>& input, const Gray& g, const Options& opt,
                              const std::function<void()>& check) {
    struct Run { int l, r, y; bool used = false; };
    std::vector<Run> runs;
    std::vector<std::vector<int>> rows(g.h);
    for (const auto& s : input) {
        Run q{std::min(s.front().x, s.back().x), std::max(s.front().x, s.back().x), s.front().y};
        rows[q.y].push_back(int(runs.size()));
        runs.push_back(q);
    }
    for (auto& row : rows)
        std::sort(row.begin(), row.end(), [&](int a, int b) { return runs[a].l < runs[b].l; });

    int sp = opt.spacing;
    int reach = opt.dither ? sp : std::max(3, sp * 2);

    auto findNext = [&](Point p, bool& reverse) -> int {
        int y = p.y + sp;
        if (y >= g.h) return -1;
        const auto& row = rows[y];
        int best = -1, bestDistance = reach + 1;
        auto it = std::lower_bound(row.begin(), row.end(), p.x - reach,
            [&](int id, int x) { return runs[id].r < x; });
        for (; it != row.end(); ++it) {
            const Run& q = runs[*it];
            if (q.l > p.x + reach) break;
            if (q.used) continue;
            for (int e = 0; e < 2; ++e) {
                int x = e ? q.r : q.l;
                int dd = std::abs(x - p.x);
                if (dd > reach || dd >= bestDistance) continue;
                Point target{x, y};
                bool inside = true;
                for (Point z : interpolate(p, target, 1)) {
                    if (z == target) continue;
                    if (opt.dither) {
                        // Only bridge immediately neighboring dither marks.
                        if (dd > sp) inside = false;
                    } else if (g.p[size_t(z.y) * g.w + z.x] >= opt.fillThreshold) {
                        inside = false;
                    }
                    if (!inside) break;
                }
                if (inside) {
                    best = *it; bestDistance = dd; reverse = e != 0;
                }
            }
        }
        return best;
    };

    auto traverse = [&](Stroke& s, int id, bool reverse) {
        Run& q = runs[id];
        q.used = true;
        Point a{reverse ? q.r : q.l, q.y};
        Point b{reverse ? q.l : q.r, q.y};
        if (s.empty() || s.back() != a) s.push_back(a);
        if (a != b) s.push_back(b);
    };

    std::vector<Stroke> out;
    for (size_t i = 0; i < runs.size(); ++i) {
        if ((i & 255) == 0) run(check);
        if (runs[i].used) continue;
        bool reverse = input[i].front().x > input[i].back().x;
        bool unused = false;
        Point end = reverse ? Point{runs[i].l, runs[i].y} : Point{runs[i].r, runs[i].y};
        Point other = reverse ? Point{runs[i].r, runs[i].y} : Point{runs[i].l, runs[i].y};
        runs[i].used = true;
        if (findNext(end, unused) < 0 && findNext(other, unused) >= 0) reverse = !reverse;
        Stroke s;
        traverse(s, int(i), reverse);
        while (true) {
            bool rev = false;
            int next = findNext(s.back(), rev);
            if (next < 0) break;
            traverse(s, next, rev);
        }
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<Stroke> fills(const Gray& g, const Options& opt, const std::function<void()>& check) {
    int w = g.w, h = g.h, sp = opt.spacing;
    std::vector<Stroke> result;
    int first = std::min(h - 1, sp / 2);

    auto appendLine = [&](std::vector<Stroke>& line, int row) {
        if (row % 2) {
            std::reverse(line.begin(), line.end());
            for (auto& s : line) std::reverse(s.begin(), s.end());
        }
        for (auto& s : line) result.push_back(std::move(s));
    };

    if (!opt.dither) {
        int row = 0;
        for (int y = first; y < h; y += sp, ++row) {
            run(check);
            std::vector<Stroke> line;
            for (int x = 0; x < w;) {
                if (g.p[size_t(y) * w + x] < opt.fillThreshold) {
                    int start = x;
                    while (x < w && g.p[size_t(y) * w + x] < opt.fillThreshold) ++x;
                    if (x - 1 == start) line.push_back({{start, y}});
                    else line.push_back({{start, y}, {x - 1, y}});
                } else ++x;
            }
            appendLine(line, row);
        }
        return result;
    }

    // Dither into short horizontal dashes to reduce the number of separate strokes.
    int cw = sp * 3;
    int cols = (w + cw - 1) / cw;
    std::vector<float> cur(cols), next(cols);
    auto loadRow = [&](int y, std::vector<float>& out) {
        std::fill(out.begin(), out.end(), 0.f);
        if (y >= h) return;
        int y0 = std::max(0, y - sp / 2), y1 = std::min(h, y0 + sp);
        for (int c = 0; c < cols; ++c) {
            int x0 = c * cw, x1 = std::min(w, x0 + cw);
            float sum = 0;
            for (int yy = y0; yy < y1; ++yy)
                for (int x = x0; x < x1; ++x) sum += g.p[size_t(yy) * w + x];
            float v = sum / float((y1 - y0) * (x1 - x0));
            float t = float(opt.fillThreshold);
            if (t != 128.f)
                v = v < t ? 127.5f * v / t : 127.5f + 127.5f * (v - t) / (255.f - t);
            out[c] = v;
        }
    };
    loadRow(first, cur);
    int row = 0;
    for (int y = first; y < h; y += sp, ++row) {
        run(check);
        loadRow(y + sp, next);
        std::vector<uint8_t> black(cols);
        int dir = (row % 2) ? -1 : 1;
        for (int q = 0; q < cols; ++q) {
            int c = dir > 0 ? q : cols - 1 - q;
            float old = cur[c];
            float now = old < 127.5f ? 0.f : 255.f;
            black[c] = now == 0.f;
            float err = old - now;
            auto add = [&](std::vector<float>& dst, int cc, float f) {
                if (cc >= 0 && cc < cols) dst[cc] += err * f;
            };
            add(cur, c + dir, 7.f / 16.f);
            add(next, c - dir, 3.f / 16.f);
            add(next, c, 5.f / 16.f);
            add(next, c + dir, 1.f / 16.f);
        }
        std::vector<Stroke> line;
        for (int c = 0; c < cols;) {
            if (!black[c]) { ++c; continue; }
            int start = c;
            while (c < cols && black[c]) ++c;
            int left = start * cw;
            int right = std::min(w, c * cw) - 1;
            int a = left + sp / 2;
            int b = right - (sp - 1 - sp / 2);
            if (a > b) a = b = (left + right) / 2;
            if (a == b) line.push_back({{a, y}});
            else line.push_back({{a, y}, {b, y}});
        }
        appendLine(line, row);
        cur.swap(next);
    }
    return result;
}

double segmentDistance(Point p, Point a, Point b) {
    double vx = double(b.x) - a.x, vy = double(b.y) - a.y;
    double l = vx * vx + vy * vy;
    double t = l == 0 ? 0 : ((double(p.x) - a.x) * vx + (double(p.y) - a.y) * vy) / l;
    t = std::clamp(t, 0.0, 1.0);
    return std::hypot(p.x - (a.x + t * vx), p.y - (a.y + t * vy));
}
}  // namespace

float Gray::at(int x, int y) const {
    x = std::clamp(x, 0, w - 1);
    y = std::clamp(y, 0, h - 1);
    return p[size_t(y) * w + x];
}

Gray fromRGBA(const uint8_t* d, int w, int h) {
    if (w <= 0 || h <= 0) throw std::runtime_error("Invalid image dimensions.");
    Gray g{w, h, std::vector<float>(size_t(w) * h)};
    for (size_t i = 0; i < g.p.size(); ++i) {
        float lum = 0.299f * d[4 * i] + 0.587f * d[4 * i + 1] + 0.114f * d[4 * i + 2];
        float a = d[4 * i + 3] / 255.f;
        g.p[i] = lum * a + 255.f * (1.f - a);
    }
    return g;
}

Gray loadImage(const std::filesystem::path& path) {
    RgbaImage img = loadRGBA(path);
    return fromRGBA(img.px.data(), img.w, img.h);
}

void autoContrast(Gray& g) {
    std::array<size_t, 256> hist{};
    for (float v : g.p) ++hist[size_t(std::clamp(int(std::lround(v)), 0, 255))];
    size_t cut = g.p.size() / 100;
    size_t sum = 0;
    int lo = 0, hi = 255;
    for (int i = 0; i < 256; ++i) { sum += hist[i]; if (sum > cut) { lo = i; break; } }
    sum = 0;
    for (int i = 255; i >= 0; --i) { sum += hist[i]; if (sum > cut) { hi = i; break; } }
    if (hi - lo < 2) return;
    for (float& v : g.p) v = std::clamp((v - lo) * 255.f / float(hi - lo), 0.f, 255.f);
}

Gray resize(const Gray& src, int w, int h) {
    if (w <= 0 || h <= 0 || src.w <= 0 || src.h <= 0)
        throw std::runtime_error("Invalid resize dimensions.");
    if (src.w == w && src.h == h) return src;
    Weights wx = weights(src.w, w), wy = weights(src.h, h);
    Gray out{w, h, std::vector<float>(size_t(w) * h, 0.f)};
    if (size_t(src.w) * h <= size_t(w) * src.h) {
        Gray mid{src.w, h, std::vector<float>(size_t(src.w) * h, 0.f)};
        for (int y = 0; y < h; ++y)
            for (auto t : wy.v[y])
                for (int x = 0; x < src.w; ++x)
                    mid.p[size_t(y) * src.w + x] += src.p[size_t(t.i) * src.w + x] * t.w;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float s = 0;
                for (auto t : wx.v[x]) s += mid.p[size_t(y) * src.w + t.i] * t.w;
                out.p[size_t(y) * w + x] = s;
            }
    } else {
        Gray mid{w, src.h, std::vector<float>(size_t(w) * src.h, 0.f)};
        for (int y = 0; y < src.h; ++y)
            for (int x = 0; x < w; ++x) {
                float s = 0;
                for (auto t : wx.v[x]) s += src.p[size_t(y) * src.w + t.i] * t.w;
                mid.p[size_t(y) * w + x] = s;
            }
        for (int y = 0; y < h; ++y)
            for (auto t : wy.v[y])
                for (int x = 0; x < w; ++x)
                    out.p[size_t(y) * w + x] += mid.p[size_t(t.i) * w + x] * t.w;
    }
    return out;
}

Stroke simplify(const Stroke& s, double tolerance) {
    if (s.size() <= 2) return s;
    std::vector<uint8_t> keep(s.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> stack{{0, s.size() - 1}};
    while (!stack.empty()) {
        auto [a, b] = stack.back(); stack.pop_back();
        double best = tolerance;
        size_t index = a;
        for (size_t i = a + 1; i < b; ++i) {
            double d = segmentDistance(s[i], s[a], s[b]);
            if (d > best) { best = d; index = i; }
        }
        if (index != a) {
            keep[index] = 1;
            stack.push_back({a, index});
            stack.push_back({index, b});
        }
    }
    Stroke out;
    for (size_t i = 0; i < s.size(); ++i) if (keep[i]) out.push_back(s[i]);
    return out;
}

Stroke interpolate(Point a, Point b, int step) {
    Stroke out;
    if (a == b) return out;
    step = std::max(1, step);
    int n = std::max(1, int(std::ceil(std::sqrt(dist2(a, b)) / step)));
    out.reserve(n);
    Point prev = a;
    for (int i = 1; i <= n; ++i) {
        double t = double(i) / n;
        Point p{int(std::lround(a.x + (double(b.x) - a.x) * t)),
                int(std::lround(a.y + (double(b.y) - a.y) * t))};
        if (p != prev) { out.push_back(p); prev = p; }
    }
    return out;
}

void orderStrokes(std::vector<Stroke>& strokes, const std::function<void()>& check) {
    if (strokes.size() < 2) return;
    int minX = std::numeric_limits<int>::max(), minY = minX;
    int maxX = std::numeric_limits<int>::min(), maxY = maxX;
    for (const auto& s : strokes)
        for (Point p : {s.front(), s.back()}) {
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        }
    int cell = 16;
    while (size_t((maxX - minX) / cell + 1) * size_t((maxY - minY) / cell + 1) > 1000000) cell *= 2;
    int gw = (maxX - minX) / cell + 1, gh = (maxY - minY) / cell + 1;
    struct Entry { int stroke; bool end; Point p; };
    std::vector<std::vector<Entry>> grid(size_t(gw) * gh);
    for (size_t i = 0; i < strokes.size(); ++i) {
        for (int e = 0; e < 2; ++e) {
            Point p = e ? strokes[i].back() : strokes[i].front();
            grid[size_t((p.y - minY) / cell) * gw + (p.x - minX) / cell].push_back({int(i), e != 0, p});
            if (strokes[i].front() == strokes[i].back()) break;
        }
    }
    std::vector<uint8_t> used(strokes.size(), 0);
    std::vector<Stroke> out;
    out.reserve(strokes.size());
    used[0] = 1;
    out.push_back(std::move(strokes[0]));
    while (out.size() < strokes.size()) {
        if ((out.size() & 127) == 0) run(check);
        Point cur = out.back().back();
        int cx = (cur.x - minX) / cell, cy = (cur.y - minY) / cell;
        double best = std::numeric_limits<double>::infinity();
        int bestIndex = -1;
        bool reverse = false;
        auto inspect = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= gw || y >= gh) return;
            auto& bucket = grid[size_t(y) * gw + x];
            size_t keep = 0;
            for (const auto& e : bucket) {
                if (used[e.stroke]) continue;
                bucket[keep++] = e;
                double d = dist2(cur, e.p);
                if (d < best || (d == best && (e.stroke < bestIndex ||
                    (e.stroke == bestIndex && !e.end && reverse)))) {
                    best = d; bestIndex = e.stroke; reverse = e.end;
                }
            }
            bucket.resize(keep);
        };
        int maxR = std::max({cx, cy, gw - 1 - cx, gh - 1 - cy});
        for (int r = 0; r <= maxR; ++r) {
            if (r == 0) inspect(cx, cy);
            else {
                for (int x = cx - r; x <= cx + r; ++x) {
                    inspect(x, cy - r);
                    inspect(x, cy + r);
                }
                for (int y = cy - r + 1; y <= cy + r - 1; ++y) {
                    inspect(cx - r, y);
                    inspect(cx + r, y);
                }
            }
            if (bestIndex >= 0) {
                double bound = std::numeric_limits<double>::infinity();
                if (cx - r > 0) bound = std::min(bound, double(cur.x - (minX + (cx - r) * cell) + 1));
                if (cx + r < gw - 1) bound = std::min(bound, double(minX + (cx + r + 1) * cell - cur.x));
                if (cy - r > 0) bound = std::min(bound, double(minY + (cy - r) * cell + 0));
                if (cy + r < gh - 1) bound = std::min(bound, double(minY + (cy + r + 1) * cell - cur.y));
                if (best < bound * bound || std::isinf(bound)) break;
            }
        }
        if (bestIndex < 0) throw std::runtime_error("Internal error while ordering strokes.");
        used[bestIndex] = 1;
        Stroke s = std::move(strokes[bestIndex]);
        if (reverse) std::reverse(s.begin(), s.end());
        out.push_back(std::move(s));
    }
    strokes.swap(out);
}

namespace {
void extendLayerEnds(std::vector<Stroke>& strokes, double marker, int w) {
    int ext = std::max(1, int(std::lround(marker / 2.0)));
    for (auto& s : strokes) {
        Stroke out;
        out.reserve(s.size());
        auto push = [&](Point p) {
            if (out.empty() || out.back() != p) out.push_back(p);
        };
        for (size_t i = 0; i < s.size();) {
            size_t j = i + 1;
            while (j < s.size() && s[j].y == s[i].y) ++j;
            if (j == i + 1) {
                push(s[i]);
            } else {
                Point a = s[i], b = s[j - 1];
                if (a.x < b.x) {
                    a.x = std::max(0, a.x - ext);
                    b.x = std::min(w - 1, b.x + ext);
                } else {
                    a.x = std::min(w - 1, a.x + ext);
                    b.x = std::max(0, b.x - ext);
                }
                push(a);
                push(b);
            }
            i = j;
        }
        s.swap(out);
    }
}

}  // namespace

Drawing generate(const Gray& image, int areaW, int areaH, const Options& opt,
                 const std::function<void()>& check) {
    if (image.w <= 0 || image.h <= 0 || image.p.size() != size_t(image.w) * image.h)
        throw std::runtime_error("Invalid image.");
    if (areaW <= 0 || areaH <= 0 || size_t(areaW) * size_t(areaH) > kMaxArea)
        throw std::runtime_error("Invalid or too large drawing area (maximum 16 megapixels).");
    if (opt.spacing < 1 || opt.spacing > 100 || opt.edgeThreshold < 1 || opt.edgeThreshold > 255 ||
        opt.fillThreshold < 1 || opt.fillThreshold > 255)
        throw std::runtime_error("Invalid drawing settings.");

    Drawing d;
    d.areaW = areaW; d.areaH = areaH;
    double scale = std::min(double(areaW) / image.w, double(areaH) / image.h);
    d.imageW = std::clamp(int(std::lround(image.w * scale)), 1, areaW);
    d.imageH = std::clamp(int(std::lround(image.h * scale)), 1, areaH);
    d.offsetX = (areaW - d.imageW) / 2;
    d.offsetY = (areaH - d.imageH) / 2;
    Gray g = resize(image, d.imageW, d.imageH);
    if (opt.autoContrast) autoContrast(g);
    run(check);
    if (opt.mode == Mode::Fill || opt.mode == Mode::Both) {
        bool emptyLayer = false;
        if (opt.fillMarker > 0) {
            emptyLayer = true;
            for (float v : g.p) if (v < opt.fillThreshold) { emptyLayer = false; break; }
        }
        if (!emptyLayer) d.strokes = fills(g, opt, check);
        if (!opt.dither) d.strokes = joinFills(d.strokes, g, opt, check);
        if (opt.fillMarker > 0 && !opt.dither && opt.extendFillEnds)
            extendLayerEnds(d.strokes, opt.fillMarker, g.w);
        orderStrokes(d.strokes, check);
    }
    if (opt.mode == Mode::Outline || opt.mode == Mode::Both) {
        auto o = outlines(g, opt, check);
        orderStrokes(o, check);
        for (auto& s : o) d.strokes.push_back(std::move(s));
    }
    for (auto& s : d.strokes)
        for (auto& p : s) { p.x += d.offsetX; p.y += d.offsetY; }
    return d;
}

void stampCoverage(const Drawing& d, double diameter, std::vector<uint8_t>& covered) {
    int w = d.areaW, h = d.areaH;
    if (w <= 0 || h <= 0) return;
    covered.resize(size_t(w) * h, 0);
    double radius = std::max(1.0, diameter) / 2.0;
    int ext = int(std::ceil(radius)) + 1;
    std::vector<int> half(size_t(2 * ext + 1), -1);
    for (int dy = -ext; dy <= ext; ++dy) {
        double rest = radius * radius + 0.25 - double(dy) * dy;
        if (diameter <= 1.0) { half[size_t(dy + ext)] = dy == 0 ? 0 : -1; continue; }
        if (dy == 0) {
            int dx = 0;
            while (dx + 1 <= ext && double(dx + 1) * (dx + 1) < rest) ++dx;
            half[size_t(dy + ext)] = dx;
        } else if (rest > 0) {
            int dx = 0;
            while (dx + 1 <= ext && double(dx + 1) * (dx + 1) < rest) ++dx;
            half[size_t(dy + ext)] = dx;
        }
    }
    auto span = [&](int l, int r, int y) {
        for (int dy = -ext; dy <= ext; ++dy) {
            int yy = y + dy;
            int q = half[size_t(dy + ext)];
            if (yy < 0 || yy >= h || q < 0) continue;
            int x0 = std::max(0, l - q), x1 = std::min(w - 1, r + q);
            if (x0 <= x1) std::fill(covered.begin() + ptrdiff_t(size_t(yy) * w + x0),
                                    covered.begin() + ptrdiff_t(size_t(yy) * w + x1 + 1), uint8_t(1));
        }
    };
    for (const auto& s : d.strokes) {
        if (s.empty()) continue;
        span(s.front().x, s.front().x, s.front().y);
        for (size_t i = 1; i < s.size(); ++i) {
            Point a = s[i - 1], b = s[i];
            if (a.y == b.y) {
                span(std::min(a.x, b.x), std::max(a.x, b.x), a.y);
            } else {
                for (Point p : interpolate(a, b, 1)) span(p.x, p.x, p.y);
            }
        }
    }
}

void repairLayerFill(Drawing& d, const Gray& required, double diameter, int threshold,
                     const std::function<void()>& check) {
    int w = d.areaW, h = d.areaH;
    if (required.w != w || required.h != h) return;
    std::vector<uint8_t> covered(size_t(w) * h, 0);
    stampCoverage(d, diameter, covered);
    Drawing extra;
    extra.areaW = w; extra.areaH = h;
    int maxRun = std::max(1, int(std::lround(diameter)));
    for (int y = 0; y < h; ++y) {
        if ((y & 31) == 0 && check) check();
        for (int x = 0; x < w; ++x) {
            size_t i = size_t(y) * w + x;
            if (covered[i] || required.p[i] >= threshold) continue;
            int end = x + 1;
            while (end < w && end - x < maxRun && !covered[size_t(y) * w + end] &&
                   required.p[size_t(y) * w + end] < threshold) ++end;
            Point c{(x + end - 1) / 2, y};
            Drawing dot;
            dot.areaW = w; dot.areaH = h;
            dot.strokes.push_back({c});
            stampCoverage(dot, diameter, covered);
            extra.strokes.push_back({c});
        }
    }
    for (auto& s : extra.strokes) d.strokes.push_back(std::move(s));
}

Timing timing(Speed s) {
    switch (s) {
        case Speed::Slow: return {3, 4, 30, 25};
        case Speed::Fast: return {7, 1, 8, 6};
        case Speed::Faster: return {10, 1, 6, 5};
        case Speed::Turbo: return {14, 1, 4, 3};
        case Speed::Max: return {24, 0, 2, 2};
        default: return {4, 2, 15, 12};
    }
}

double strokeCostMs(const Stroke& s, const Timing& t) {
    size_t steps = 0;
    for (size_t i = 1; i < s.size(); ++i)
        steps += size_t(std::ceil(std::sqrt(dist2(s[i - 1], s[i])) / t.stepPx));
    return t.travelMs + 2 * t.buttonMs + double(steps) * std::max(0.05, double(t.stepMs));
}

Timing drawingTiming(const Drawing& d, Speed speed) {
    Timing t = timing(speed);
    if (d.marker > 0) {
        bool quick = int(speed) >= int(Speed::Faster);
        // Keep the press/release settle that Fast uses: shortening it made Chrome miss the
        // start of strokes (stray dots). Faster modes only move in longer hops.
        double hop = speed == Speed::Max ? 2.0 : quick ? 1.5 : 1.0;
        int cap = std::max(1, int(std::floor(d.marker * hop + 1e-6)));
        t.stepPx = std::max(1, std::min(t.stepPx, cap));
        t.travelMs = std::max(t.travelMs, speed == Speed::Max ? 10 : quick ? 12 : 16);
        t.buttonMs = std::max(t.buttonMs, 16);
        t.stepMs = speed == Speed::Max ? 0 : std::max(t.stepMs, quick ? 1 : 2);
    }
    return t;
}

double estimateMs(const Drawing& d, Speed speed) {
    Timing t = drawingTiming(d, speed);
    double sum = 0;
    for (const auto& s : d.strokes) sum += strokeCostMs(s, t);
    return sum;
}

std::vector<uint8_t> renderPreview(const Drawing& d, int brush) {
    std::vector<uint8_t> img(size_t(d.areaW) * d.areaH, 255);
    brush = std::max(1, brush);
    double radius = brush / 2.0;
    int ext = int(std::ceil(radius)) + 1;
    auto dot = [&](Point c) {
        img[size_t(c.y) * d.areaW + c.x] = 0;
        if (brush <= 1) return;
        for (int y = std::max(0, c.y - ext); y <= std::min(d.areaH - 1, c.y + ext); ++y)
            for (int x = std::max(0, c.x - ext); x <= std::min(d.areaW - 1, c.x + ext); ++x) {
                double dx = x - c.x, dy = y - c.y;
                if (dx * dx + dy * dy < radius * radius + 0.25) img[size_t(y) * d.areaW + x] = 0;
            }
    };
    for (const auto& s : d.strokes) {
        if (s.empty()) continue;
        dot(s.front());
        for (size_t i = 1; i < s.size(); ++i) {
            Point a = s[i - 1], b = s[i];
            int dx = std::abs(b.x - a.x), sx = a.x < b.x ? 1 : -1;
            int dy = -std::abs(b.y - a.y), sy = a.y < b.y ? 1 : -1;
            int err = dx + dy;
            Point p = a;
            while (p != b) {
                int e2 = 2 * err;
                if (e2 >= dy) { err += dy; p.x += sx; }
                if (e2 <= dx) { err += dx; p.y += sy; }
                dot(p);
            }
        }
    }
    return img;
}

void savePreview(const std::filesystem::path& path, const Drawing& d, int brush) {
    auto img = renderPreview(d, brush);
    std::vector<uint8_t> png;
    auto cb = [](void* context, void* data, int size) {
        auto* v = static_cast<std::vector<uint8_t>*>(context);
        auto* p = static_cast<uint8_t*>(data);
        v->insert(v->end(), p, p + size);
    };
    if (!stbi_write_png_to_func(cb, &png, d.areaW, d.areaH, 1, img.data(), d.areaW))
        throw std::runtime_error("Could not encode the preview PNG.");
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f || !f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size())))
        throw std::runtime_error("Could not save the preview PNG next to StrawDraw.exe.");
    f.close();
    if (!f) throw std::runtime_error("Could not finish writing the preview PNG.");
}

}  // namespace cd
