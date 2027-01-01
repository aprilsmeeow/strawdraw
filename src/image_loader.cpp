#include "image_loader.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <stdexcept>

#define STBI_MAX_DIMENSIONS 20000
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "libwebp/src/webp/decode.h"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#endif

namespace cd {
namespace {

constexpr uint64_t kMaxPixels = 64ull * 1024 * 1024;

std::string lowerExt(const std::filesystem::path& p) {
    std::string e = p.extension().string();
    for (auto& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (!e.empty() && e[0] == '.') e.erase(0, 1);
    return e;
}

bool starts(const std::vector<uint8_t>& d, size_t off, const char* s, size_t n) {
    return d.size() >= off + n && std::memcmp(d.data() + off, s, n) == 0;
}

int exifOrientation(const std::vector<uint8_t>& d);
bool isWebP(const std::vector<uint8_t>& d) {
    return starts(d, 0, "RIFF", 4) && starts(d, 8, "WEBP", 4);
}

void checkSize(int w, int h) {
    if (w <= 0 || h <= 0) throw std::runtime_error("Invalid image dimensions.");
    if (uint64_t(w) * uint64_t(h) > kMaxPixels)
        throw std::runtime_error("The image is too large (maximum 64 megapixels).");
}

// Applies an EXIF orientation value (1..8) in place.
void applyOrientation(RgbaImage& img, int o) {
    if (o < 2 || o > 8) return;
    const int w = img.w, h = img.h;
    const bool swap = (o >= 5);
    RgbaImage out;
    out.w = swap ? h : w;
    out.h = swap ? w : h;
    out.px.resize(img.px.size());
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int nx = x, ny = y;
            switch (o) {
                case 2: nx = w - 1 - x; ny = y; break;              // mirror horizontal
                case 3: nx = w - 1 - x; ny = h - 1 - y; break;      // rotate 180
                case 4: nx = x; ny = h - 1 - y; break;              // mirror vertical
                case 5: nx = y; ny = x; break;                      // transpose
                case 6: nx = h - 1 - y; ny = x; break;              // rotate 90 CW
                case 7: nx = h - 1 - y; ny = w - 1 - x; break;      // transverse
                case 8: nx = y; ny = w - 1 - x; break;              // rotate 90 CCW
            }
            std::memcpy(&out.px[(size_t(ny) * out.w + nx) * 4], &img.px[(size_t(y) * w + x) * 4], 4);
        }
    }
    img = std::move(out);
}

bool decodeWebP(const std::vector<uint8_t>& d, RgbaImage& out) {
    if (!isWebP(d)) return false;
    int w = 0, h = 0;
    if (!WebPGetInfo(d.data(), d.size(), &w, &h)) return false;
    checkSize(w, h);
    uint8_t* p = WebPDecodeRGBA(d.data(), d.size(), &w, &h);
    if (!p) return false;
    out.w = w;
    out.h = h;
    out.px.assign(p, p + size_t(w) * h * 4);
    WebPFree(p);
    return true;
}

bool decodeStb(const std::vector<uint8_t>& d, RgbaImage& out) {
    int w = 0, h = 0, c = 0;
    if (!stbi_info_from_memory(d.data(), int(d.size()), &w, &h, &c)) return false;
    checkSize(w, h);
    stbi_uc* p = stbi_load_from_memory(d.data(), int(d.size()), &w, &h, &c, 4);
    if (!p) return false;
    out.w = w;
    out.h = h;
    out.px.assign(p, p + size_t(w) * h * 4);
    stbi_image_free(p);
    return true;
}

#ifdef _WIN32
template <class T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** out() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

struct ComInit {
    bool uninit = false;
    ComInit() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
        uninit = SUCCEEDED(hr);  // S_FALSE also needs a matching CoUninitialize
    }
    ~ComInit() { if (uninit) CoUninitialize(); }
};

int readOrientation(IWICBitmapFrameDecode* frame) {
    Com<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(reader.out()))) return 1;
    static const wchar_t* queries[] = {
        L"/app1/ifd/{ushort=274}",          // JPEG
        L"/ifd/{ushort=274}",               // TIFF
        L"/app1/ifd/exif/{ushort=274}",
        L"/ifd/exif/{ushort=274}",
    };
    for (auto q : queries) {
        PROPVARIANT v;
        PropVariantInit(&v);
        HRESULT hr = reader->GetMetadataByName(q, &v);
        int o = 0;
        if (SUCCEEDED(hr)) {
            if (v.vt == VT_UI2) o = v.uiVal;
            else if (v.vt == VT_I2) o = v.iVal;
            else if (v.vt == VT_UI4) o = int(v.ulVal);
        }
        PropVariantClear(&v);
        if (o >= 1 && o <= 8) return o;
    }
    return 1;
}

bool decodeWIC(const std::vector<uint8_t>& d, RgbaImage& out) {
    ComInit com;
    Com<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.out()))))
        return false;
    Com<IWICStream> stream;
    if (FAILED(factory->CreateStream(stream.out()))) return false;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(d.data()), DWORD(d.size())))) return false;
    Com<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.p, nullptr, WICDecodeMetadataCacheOnDemand, decoder.out())))
        return false;
    Com<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.out()))) return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h))) return false;
    checkSize(int(w), int(h));
    Com<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(conv.out()))) return false;
    if (FAILED(conv->Initialize(frame.p, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    out.w = int(w);
    out.h = int(h);
    out.px.resize(size_t(w) * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(out.px.size()), out.px.data()))) {
        out = RgbaImage{};
        return false;
    }
    int o = readOrientation(frame.p);
    if (o == 1) o = exifOrientation(d);
    applyOrientation(out, o);
    return true;
}
#endif

// Minimal EXIF orientation reader for JPEG (APP1) and TIFF files. Returns 1..8, or 1 if absent.
int exifOrientation(const std::vector<uint8_t>& d) {
    auto u16 = [&](size_t o, bool le) -> int { return le ? d[o] | (d[o + 1] << 8) : (d[o] << 8) | d[o + 1]; };
    auto u32 = [&](size_t o, bool le) -> uint32_t {
        return le ? uint32_t(d[o]) | (uint32_t(d[o + 1]) << 8) | (uint32_t(d[o + 2]) << 16) | (uint32_t(d[o + 3]) << 24)
                  : (uint32_t(d[o]) << 24) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 8) | uint32_t(d[o + 3]);
    };
    size_t tiff = SIZE_MAX;
    if (d.size() > 4 && d[0] == 0xFF && d[1] == 0xD8) {
        size_t p = 2;
        while (p + 4 <= d.size()) {
            if (d[p] != 0xFF) break;
            uint8_t marker = d[p + 1];
            if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { p += 2; continue; }
            if (marker == 0xDA || marker == 0xD9) break;
            size_t len = size_t(d[p + 2]) << 8 | d[p + 3];
            if (len < 2 || p + 2 + len > d.size()) break;
            if (marker == 0xE1 && len >= 8 && starts(d, p + 4, "Exif\0\0", 6)) { tiff = p + 10; break; }
            p += 2 + len;
        }
    } else if (starts(d, 0, "II*\0", 4) || starts(d, 0, "MM\0*", 4)) {
        tiff = 0;
    }
    if (tiff == SIZE_MAX || tiff + 8 > d.size()) return 1;
    bool le;
    if (d[tiff] == 'I' && d[tiff + 1] == 'I') le = true;
    else if (d[tiff] == 'M' && d[tiff + 1] == 'M') le = false;
    else return 1;
    uint32_t ifd = u32(tiff + 4, le);
    if (ifd > d.size() || tiff + ifd + 2 > d.size()) return 1;
    size_t base = tiff + ifd;
    int count = u16(base, le);
    for (int i = 0; i < count; ++i) {
        size_t e = base + 2 + size_t(i) * 12;
        if (e + 12 > d.size()) break;
        if (u16(e, le) == 0x0112) {
            int type = u16(e + 2, le);
            int v = type == 3 ? u16(e + 8, le) : int(u32(e + 8, le));
            return (v >= 1 && v <= 8) ? v : 1;
        }
    }
    return 1;
}

std::string codecHint(const std::string& fmt) {
    if (fmt == "HEIC" || fmt == "HEIF")
        return "HEIC/HEIF needs the HEIF Image Extensions from the Microsoft Store (plus HEVC Video Extensions on some PCs).";
    if (fmt == "AVIF")
        return "AVIF needs the AV1 Video Extension from the Microsoft Store.";
    if (fmt == "JPEG XL")
        return "JPEG XL needs the JPEG XL Image Extension from the Microsoft Store (Windows 11 24H2 or later).";
    if (fmt == "WebP")
        return "The bundled WebP decoder could not read this file; it may be damaged.";
    if (fmt == "JPEG 2000")
        return "JPEG 2000 is not supported; convert it to PNG or JPEG first.";
    if (fmt == "SVG")
        return "SVG is a vector format and is not supported; export it as PNG first.";
    return "If this is a HEIC, AVIF or JPEG XL file, install the matching codec (for example HEIF/AVIF Image Extensions from the Microsoft Store).";
}

}  // namespace

std::string guessFormat(const std::vector<uint8_t>& d, const std::filesystem::path& path) {
    if (starts(d, 0, "\x89PNG", 4)) return "PNG";
    if (d.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return "JPEG";
    if (starts(d, 0, "GIF8", 4)) return "GIF";
    if (starts(d, 0, "BM", 2)) return "BMP";
    if (isWebP(d)) return "WebP";
    if (starts(d, 0, "II*\0", 4) || starts(d, 0, "MM\0*", 4)) return "TIFF";
    if (starts(d, 0, "\0\0\1\0", 4)) return "ICO";
    if (starts(d, 0, "DDS ", 4)) return "DDS";
    if (starts(d, 4, "ftyp", 4) && d.size() >= 12) {
        std::string brand(reinterpret_cast<const char*>(d.data() + 8), 4);
        if (brand == "avif" || brand == "avis") return "AVIF";
        if (brand == "heic" || brand == "heix" || brand == "hevc" || brand == "hevx" || brand == "mif1" ||
            brand == "msf1" || brand == "heim" || brand == "heis")
            return "HEIC";
        return "HEIF";
    }
    if (starts(d, 0, "\0\0\0\fJXL \r\n\x87\n", 12) || starts(d, 0, "\xff\n", 2)) return "JPEG XL";
    if (starts(d, 0, "\0\0\0\f\0\0\0\0", 4) || starts(d, 0, "\xff\x4f\xff\x51", 4)) return "JPEG 2000";
    if (starts(d, 0, "#?RADIANCE", 10) || starts(d, 0, "#?RGBE", 6)) return "HDR";
    if (starts(d, 0, "8BPS", 4)) return "PSD";
    if (d.size() >= 2 && d[0] == 'P' && d[1] >= '1' && d[1] <= '6') return "PNM";
    if (starts(d, 0, "<svg", 4) || starts(d, 0, "<?xml", 5)) return "SVG";
    std::string e = lowerExt(path);
    if (e == "tga") return "TGA";
    if (e == "heic" || e == "heif") return "HEIC";
    if (e == "avif") return "AVIF";
    if (e == "jxl") return "JPEG XL";
    if (e == "webp") return "WebP";
    if (e == "svg") return "SVG";
    if (e == "jp2" || e == "j2k") return "JPEG 2000";
    if (!e.empty()) {
        for (auto& c : e) c = char(std::toupper(static_cast<unsigned char>(c)));
        return e;
    }
    return "";
}

RgbaImage loadRGBA(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("Could not open the image file.");
    auto size = f.tellg();
    if (size <= 0 || size > std::streamoff(128 * 1024 * 1024))
        throw std::runtime_error("The image file is empty or larger than 128 MB.");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(data.data()), size))
        throw std::runtime_error("Could not read the image file.");

    RgbaImage img;
    bool ok = false;
    bool decodedByWic = false;
    (void)decodedByWic;
#ifdef _WIN32
    ok = decodeWIC(data, img);
    decodedByWic = ok;  // WIC path applies the orientation itself (with the EXIF fallback)
#endif
    if (!ok) ok = decodeWebP(data, img);
    if (!ok) ok = decodeStb(data, img);
#ifdef _WIN32
    if (ok && !decodedByWic) applyOrientation(img, exifOrientation(data));
#else
    if (ok) applyOrientation(img, exifOrientation(data));
#endif
    if (!ok) {
        std::string fmt = guessFormat(data, path);
        std::string name = path.filename().string();
        std::string msg = "Could not decode ";
        msg += fmt.empty() ? "this file" : ("this " + fmt + " image");
        msg += ". ";
#ifdef _WIN32
        msg += codecHint(fmt);
#else
        (void)codecHint;
        msg += "The file may be damaged or in an unsupported format.";
#endif
        throw std::runtime_error(msg);
    }
    return img;
}

}  // namespace cd
