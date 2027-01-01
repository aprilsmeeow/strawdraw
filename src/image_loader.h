#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace cd {

// Decoded image, 8-bit RGBA, top-down, EXIF orientation already applied.
struct RgbaImage {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // 4 bytes per pixel
};

// Shared loader for StrawDraw and StrawDraw Layers.
// Windows: WIC first (PNG, JPEG, BMP, GIF, TIFF, ICO, JPEG XR, DDS and, when the
// Windows codec is installed, WebP, HEIC/HEIF, AVIF, JPEG XL), then the bundled
// libwebp decoder for WebP, then stb_image (TGA, PSD, PNM/PPM/PGM/PBM, HDR, ...).
// Linux: libwebp for WebP, then stb_image.
// Throws std::runtime_error with a user-readable message on failure.
RgbaImage loadRGBA(const std::filesystem::path& path);

// Name of the format guessed from the file's contents/extension ("HEIC", "WebP", ...), or "".
std::string guessFormat(const std::vector<uint8_t>& data, const std::filesystem::path& path);

}  // namespace cd
