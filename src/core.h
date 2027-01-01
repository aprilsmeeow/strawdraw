#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace cd {

struct Point {
    int x = 0, y = 0;
    bool operator==(const Point& o) const { return x == o.x && y == o.y; }
    bool operator!=(const Point& o) const { return !(*this == o); }
};
using Stroke = std::vector<Point>;

struct Gray {
    int w = 0, h = 0;
    std::vector<float> p;
    float at(int x, int y) const;
};

// Inclusive screen coordinates.
struct Rect {
    Point a, b;
    int width() const { return b.x - a.x + 1; }
    int height() const { return b.y - a.y + 1; }
};

enum class Mode { Outline = 1, Fill = 2, Both = 3 };
enum class Speed { Slow = 1, Normal = 2, Fast = 3, Faster = 4, Turbo = 5, Max = 6 };
constexpr int kSpeedCount = 6;

struct Options {
    Mode mode = Mode::Outline;
    int edgeThreshold = 40;   // Sobel magnitude, 1..255; lower keeps fainter edges.
    int fillThreshold = 128;  // 1..255
    int spacing = 2;
    bool dither = false;
    bool autoContrast = false;
    Speed speed = Speed::Normal;
    double fillMarker = 0;     // layered fill: marker diameter in screen px; 0 keeps the basic behavior
    bool extendFillEnds = true;
};

struct Timing {
    int stepPx;
    int stepMs;
    int travelMs;
    int buttonMs;
};

struct Drawing {
    int areaW = 0, areaH = 0;
    int offsetX = 0, offsetY = 0;
    int imageW = 0, imageH = 0;
    std::vector<Stroke> strokes;  // relative to the selected rectangle
    double marker = 0;            // layered drawing: marker diameter for preview and input timing
};

Gray loadImage(const std::filesystem::path& path);
Gray fromRGBA(const uint8_t* data, int w, int h);
void autoContrast(Gray& g);
Gray resize(const Gray& src, int w, int h);
Drawing generate(const Gray& image, int areaW, int areaH, const Options& opt,
                 const std::function<void()>& check = {});
Stroke simplify(const Stroke& s, double tolerance = 1.0);
Stroke interpolate(Point a, Point b, int step);
void orderStrokes(std::vector<Stroke>& strokes, const std::function<void()>& check = {});
// Marks pixels covered by round marker stamps along the strokes.
void stampCoverage(const Drawing& d, double diameter, std::vector<uint8_t>& covered);
// Adds strokes for mask pixels that the existing fill does not cover.
void repairLayerFill(Drawing& d, const Gray& required, double diameter, int threshold,
                     const std::function<void()>& check = {});
Timing timing(Speed s);
Timing drawingTiming(const Drawing& d, Speed s);
double strokeCostMs(const Stroke& s, const Timing& t);
double estimateMs(const Drawing& d, Speed s);
std::vector<uint8_t> renderPreview(const Drawing& d, int brush);
void savePreview(const std::filesystem::path& path, const Drawing& d, int brush);

}  // namespace cd
