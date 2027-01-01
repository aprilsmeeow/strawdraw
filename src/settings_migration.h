#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

// First run under the new name: carry over the previous edition's settings.
inline std::filesystem::path strawSettings(const std::filesystem::path& dir, const wchar_t* suffix) {
    namespace fs = std::filesystem;
    std::wstring current = std::wstring(L"StrawDraw") + suffix;
    std::wstring previous = std::wstring(L"CursorDraw") + suffix;
    fs::path ini = dir / (current + L".ini");
    fs::path old = dir / (previous + L".ini");
    std::error_code ec;
    if (fs::exists(ini, ec) || !fs::exists(old, ec)) return ini;

    bool copied = CopyFileW(old.c_str(), ini.c_str(), TRUE) != 0;
    if (!copied) {
        // Read-only application folder: migrate into a temporary copy for reading.
        wchar_t tempDir[MAX_PATH]{}, tempFile[MAX_PATH]{};
        if (!GetTempPathW(MAX_PATH, tempDir) || !GetTempFileNameW(tempDir, L"sdw", 0, tempFile) ||
            !CopyFileW(old.c_str(), tempFile, FALSE)) return ini;
        ini = tempFile;
    }
    std::vector<wchar_t> section(32767, 0);
    DWORD n = GetPrivateProfileSectionW(previous.c_str(), section.data(), DWORD(section.size()), old.c_str());
    if (n > 0) {
        WritePrivateProfileSectionW(current.c_str(), section.data(), ini.c_str());
        WritePrivateProfileStringW(previous.c_str(), nullptr, nullptr, ini.c_str());
    }
    return ini;
}
