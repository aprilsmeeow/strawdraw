#pragma once
#include "core.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <vector>

namespace cd {

struct RgbImage {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // RGB, alpha already composited over white
};

struct SizeDrawing {
    int size = -1;       // marker size in Strawpage units
    Drawing drawing;
};

struct Layer {
    uint8_t r = 0, g = 0, b = 0;
    size_t pixels = 0;
    double percent = 0;       // share of the whole image, 0..100
    bool background = false;  // near-white, skipped by default
    int bandFrom = -1, bandTo = -1;  // brightness mode: the band's range
    Gray mask;                // 0 inside the layer, 255 elsewhere
    Drawing drawing;
    bool drawn = false;
    std::vector<SizeDrawing> fillParts;
    SizeDrawing outlinePart;
    int plannedOverride = -1;
    bool plannedBackground = false;
};

struct Band {
    int from = 0, to = 255;   // inclusive brightness range, 0..255
};

// Evenly spaced bands, lightest first. n is clamped to 2..8.
std::vector<Band> evenBands(int n);

struct LayerPlanOptions {
    double marker = 0;          // single-size fill diameter in screen pixels; 0 = legacy planning
    double outlineMarker = 0;
    int fillSize = 10;
    int outlineSize = 4;
    double scale = 1.0;
    int overlap = -1;           // -1 = auto (half the marker diameter), 0 = off, >0 = pixels
    std::vector<int> sizes;     // adaptive sizes in Strawpage units; empty = single size
    bool manualSpacing = false;
};

struct LayerOptions {
    bool brightness = false;  // false: color (auto), true: brightness ranges
    std::vector<Band> bands;  // brightness mode; empty = evenBands(bandCount)
    int bandCount = 4;        // used when bands is empty
    int colors = 6;           // 2..64
    bool skipWhite = true;
    int whiteLevel = 235;     // a color counts as near-white when every channel is at least this
    Options stroke;           // mode, thresholds, spacing, dither, speed
    LayerPlanOptions plan;
};

struct LayerSet {
    int areaW = 0, areaH = 0;
    std::vector<Layer> layers;  // palette order: lightest first
    int imageX = 0, imageY = 0, imageW = 0, imageH = 0;
    LayerOptions options;
};

RgbImage loadColorImage(const std::filesystem::path& path);
LayerSet splitLayers(const RgbImage& image, int areaW, int areaH, const LayerOptions& opt,
                     const std::function<void()>& check = {});
// Replans one layer, optionally with a fixed per-layer marker size or as a full-area background.
void planLayer(const LayerSet& set, Layer& layer, const LayerOptions& opt, int overrideSize = -1,
               bool fullBackground = false, const std::function<void()>& check = {});

// Largest and lightest first, darker details last. Returns indices into set.layers.
std::vector<int> defaultOrder(const LayerSet& set);
std::vector<uint32_t> compositePreview(const LayerSet& set, const std::vector<int>& layers, bool realColors, int brush = 2);
double layersEstimateMs(const LayerSet& set, const std::vector<int>& layers, Speed speed);

}  // namespace cd
