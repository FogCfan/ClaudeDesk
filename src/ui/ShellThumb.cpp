// Vignettes du système et navigateur pour les aperçus (voir Preview.h). Tout le code propre à une plateforme est ici.
#include "ui/Preview.h"

#include <cstdlib>
#include <filesystem>

#include "util/Paths.h"
#include "util/Strings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#endif

namespace ui {

#ifdef _WIN32

bool shellThumbnail(const std::string& path, int size, std::vector<uint8_t>& rgba, int& w, int& h) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    std::wstring wp = util::widen(path);
    for (auto& c : wp)
        if (c == L'/') c = L'\\';
    IShellItemImageFactory* factory = nullptr;
    HBITMAP bmp = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(wp.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
        SIZE sz{size, size};
        // Vraie vignette seulement : l'icône du type de fichier n'apprend rien.
        if (SUCCEEDED(factory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp)) && bmp) {
            BITMAP info{};
            if (GetObjectW(bmp, sizeof info, &info) && info.bmWidth > 0 && info.bmHeight > 0 && info.bmWidth <= 8192 &&
                info.bmHeight <= 8192) {
                w = info.bmWidth;
                h = info.bmHeight;
                rgba.assign((size_t)w * (size_t)h * 4, 0);
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = w;
                bi.bmiHeader.biHeight = -h;  // de haut en bas
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                HDC dc = GetDC(nullptr);
                ok = GetDIBits(dc, bmp, 0, (UINT)h, rgba.data(), &bi, DIB_RGB_COLORS) == h;
                ReleaseDC(nullptr, dc);
                bool anyAlpha = false;
                for (size_t i = 3; i < rgba.size(); i += 4) anyAlpha = anyAlpha || rgba[i] != 0;
                for (size_t i = 0; i < rgba.size(); i += 4) {
                    std::swap(rgba[i], rgba[i + 2]);         // BGRA → RGBA
                    if (!anyAlpha) rgba[i + 3] = 255;        // vignette sans couche alpha
                }
            }
            DeleteObject(bmp);
        }
        factory->Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

std::string findHeadlessBrowser() {
    for (const char* var : {"ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"}) {
        const wchar_t* base = _wgetenv(util::widen(var).c_str());
        if (!base) continue;
        for (const wchar_t* rel : {L"Microsoft\\Edge\\Application\\msedge.exe", L"Google\\Chrome\\Application\\chrome.exe",
                                   L"Chromium\\Application\\chrome.exe"}) {
            fs::path p = fs::path(base) / rel;
            std::error_code ec;
            if (fs::exists(p, ec)) return util::pathToUtf8(p);
        }
    }
    return {};
}

#else

bool shellThumbnail(const std::string&, int, std::vector<uint8_t>&, int&, int&) { return false; }

std::string findHeadlessBrowser() {
    std::error_code ec;
#ifdef __APPLE__
    for (const char* app : {"Google Chrome", "Microsoft Edge", "Chromium", "Brave Browser"})
        for (const fs::path& root : {fs::path("/Applications"), util::homeDir() / "Applications"}) {
            fs::path p = root / (std::string(app) + ".app") / "Contents/MacOS" / app;
            if (fs::exists(p, ec)) return p.string();
        }
#else
    for (const char* p : {"/usr/bin/google-chrome", "/usr/bin/chromium", "/usr/bin/chromium-browser", "/usr/bin/microsoft-edge"})
        if (fs::exists(p, ec)) return p;
#endif
    return {};
}

#endif

}  // namespace ui
