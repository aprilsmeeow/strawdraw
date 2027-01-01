#pragma once
#include "auto_logic.h"
#include <string>

namespace cda {

struct Item {
    bool found = false;
    Box box;             // screen pixels
    std::wstring label;  // short description
    bool confident = true;
};

struct Detection {
    bool uiaOk = false;          // UIA itself worked
    std::wstring message;        // status / error
    std::wstring browser;        // browser name
    void* hwnd = nullptr;        // browser top-level window
    Box windowRect;              // its rect at detection time
    Item canvas;                 // canvas rect (before inset)
    Item slider;
    bool haveRange = false;
    double rangeMin = 0, rangeMax = 0, rangeStep = 0, rangeValue = 0;
    bool rangeSettable = false;
    Item wheel;
    Item rgb[3];
    bool rgbValueSettable = false;
    std::wstring rgbNote;
    int inset = 4;
    std::vector<std::string> diagHeader;
    std::vector<std::string> diagElements;
    size_t diagTotal = 0;
    std::vector<std::string> diagPopup;
    bool rangeFallback = false;
    std::wstring rangeNote;
};

// True if the window belongs to a supported browser; name receives "Chrome", "Edge", ...
bool isSupportedBrowser(void* hwnd, std::wstring& name);

// Runs detection on the given top-level browser window. If probePicker is true, clicks the color
// wheel to open the picker, looks for the R/G/B boxes, and closes it again.
Detection detect(void* hwnd, bool probePicker, int closeMethod, int delayMs);

// Reads the current slider value through RangeValuePattern (read-only). Returns false if not possible.
bool getSliderValue(void* hwnd, double& value);

// Tries to set the R/G/B edits through ValuePattern (opens the picker with a click first if needed).
// Returns false if not possible; the caller then falls back to click+type.
bool setRgbValues(void* hwnd, const Box wheel, int r, int g, int b, int closeMethod, int delayMs);

// Re-reads the browser window rect.
bool windowRect(void* hwnd, Box& out);

}  // namespace cda
