#include "ui/ClipboardImage.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <SDL3/SDL.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ui {

namespace {

// Surface → PNG en mémoire.
bool encodePng(SDL_Surface* s, std::vector<uint8_t>& out) {
    SDL_IOStream* io = SDL_IOFromDynamicMem();
    if (!io) return false;
    bool ok = SDL_SavePNG_IO(s, io, false);
    if (ok) {
        Sint64 n = SDL_GetIOSize(io);
        SDL_PropertiesID props = SDL_GetIOProperties(io);
        auto* mem = (const uint8_t*)SDL_GetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
        ok = mem && n > 0;
        if (ok) out.assign(mem, mem + n);
    }
    SDL_CloseIO(io);
    return ok;
}

// Réduit (paliers successifs) jusqu'à tenir dans maxBytes. `png` peut déjà être l'encodage de `s`.
bool fitPng(SDL_Surface* s, size_t maxBytes, ClipboardImage& out, std::string& error) {
    out.srcWidth = s->w;
    out.srcHeight = s->h;
    if (out.png.empty() && !encodePng(s, out.png)) {
        error = std::string("encodage PNG impossible : ") + SDL_GetError();
        return false;
    }
    out.width = s->w;
    out.height = s->h;
    for (int i = 0; i < 6 && out.png.size() > maxBytes; ++i) {
        double k = std::sqrt((double)maxBytes / (double)out.png.size()) * 0.9;
        int w = std::max(1, (int)(out.width * k)), h = std::max(1, (int)(out.height * k));
        SDL_Surface* small = SDL_ScaleSurface(s, w, h, SDL_SCALEMODE_LINEAR);
        if (!small) break;
        std::vector<uint8_t> png;
        bool ok = encodePng(small, png);
        SDL_DestroySurface(small);
        if (!ok) break;
        out.png = std::move(png);
        out.width = w;
        out.height = h;
    }
    if (out.png.size() > maxBytes) {
        error = "image trop lourde, même réduite";
        return false;
    }
    return true;
}

#ifdef _WIN32
UINT pngFormat() {
    static UINT f = RegisterClipboardFormatW(L"PNG");
    return f;
}

std::vector<uint8_t> globalBytes(UINT fmt) {
    std::vector<uint8_t> v;
    HANDLE h = GetClipboardData(fmt);
    if (!h) return v;
    SIZE_T n = GlobalSize(h);
    const void* p = GlobalLock(h);
    if (p && n > 0) v.assign((const uint8_t*)p, (const uint8_t*)p + n);
    if (p) GlobalUnlock(h);
    return v;
}

// CF_DIB (BITMAPINFO + pixels) → fichier BMP complet, lisible par SDL_LoadBMP_IO.
std::vector<uint8_t> dibToBmp(const std::vector<uint8_t>& dib) {
    if (dib.size() < sizeof(BITMAPINFOHEADER)) return {};
    BITMAPINFOHEADER bi;
    std::memcpy(&bi, dib.data(), sizeof bi);
    if (bi.biSize < sizeof(BITMAPINFOHEADER) || bi.biSize > dib.size()) return {};
    size_t colors = bi.biClrUsed ? bi.biClrUsed : (bi.biBitCount <= 8 ? (size_t)1 << bi.biBitCount : 0);
    size_t masks = (bi.biSize == sizeof(BITMAPINFOHEADER) && bi.biCompression == BI_BITFIELDS) ? 12 : 0;
    size_t offset = 14 + bi.biSize + masks + colors * 4;
    std::vector<uint8_t> bmp(14 + dib.size());
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;  // « BM »
    fh.bfSize = (DWORD)bmp.size();
    fh.bfOffBits = (DWORD)offset;
    std::memcpy(bmp.data(), &fh, 14);
    std::memcpy(bmp.data() + 14, dib.data(), dib.size());
    return bmp;
}

// Lecture native : le format « PNG » (outil Capture, navigateurs) garde la transparence ; sinon le bitmap (CF_DIB,
// Impr. écran, Win+Maj+S) converti en PNG.
bool readWindows(ClipboardImage& out, size_t maxBytes, std::string& error, bool& found) {
    found = false;
    if (!OpenClipboard(nullptr)) return false;
    std::vector<uint8_t> png, bmp;
    if (IsClipboardFormatAvailable(pngFormat())) png = globalBytes(pngFormat());
    if (IsClipboardFormatAvailable(CF_DIB)) bmp = dibToBmp(globalBytes(CF_DIB));
    CloseClipboard();
    if (png.empty() && bmp.empty()) return false;
    found = true;
    SDL_Surface* s = decodePng(png);
    if (s && png.size() <= maxBytes) {
        out.png = std::move(png);
        out.width = out.srcWidth = s->w;
        out.height = out.srcHeight = s->h;
        SDL_DestroySurface(s);
        return true;
    }
    if (!s && !bmp.empty()) {  // PNG absent ou illisible par SDL : le bitmap
        SDL_IOStream* io = SDL_IOFromConstMem(bmp.data(), bmp.size());
        SDL_Surface* raw = io ? SDL_LoadBMP_IO(io, true) : nullptr;
        if (raw) {
            // Un bitmap 32 bits du presse-papiers a souvent un canal alpha à 0 : on l'ignore (capture opaque).
            s = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGB24);
            SDL_DestroySurface(raw);
        }
    }
    if (!s) {
        error = std::string("image du presse-papiers illisible : ") + SDL_GetError();
        return false;
    }
    bool ok = fitPng(s, maxBytes, out, error);
    SDL_DestroySurface(s);
    return ok;
}
#endif

}  // namespace

SDL_Surface* decodePng(const std::vector<uint8_t>& png) {
    if (png.empty()) return nullptr;
    SDL_IOStream* io = SDL_IOFromConstMem(png.data(), png.size());
    return io ? SDL_LoadPNG_IO(io, true) : nullptr;
}

bool clipboardHasImage() {
#ifdef _WIN32
    if (IsClipboardFormatAvailable(pngFormat()) || IsClipboardFormatAvailable(CF_DIB)) return true;
#endif
    return SDL_HasClipboardData("image/png");
}

bool readClipboardImage(ClipboardImage& out, size_t maxBytes, std::string& error) {
    out = {};
    error.clear();
#ifdef _WIN32
    bool found = false;
    if (readWindows(out, maxBytes, error, found)) return true;
    if (found) return false;
#endif
    if (!SDL_HasClipboardData("image/png")) return false;
    size_t n = 0;
    void* data = SDL_GetClipboardData("image/png", &n);
    if (!data || n == 0) {
        SDL_free(data);
        return false;
    }
    out.png.assign((const uint8_t*)data, (const uint8_t*)data + n);
    SDL_free(data);
    SDL_Surface* s = decodePng(out.png);
    if (!s) {
        error = std::string("image du presse-papiers illisible : ") + SDL_GetError();
        out = {};
        return false;
    }
    if (out.png.size() > maxBytes) out.png.clear();  // réencodée réduite
    bool ok = fitPng(s, maxBytes, out, error);
    SDL_DestroySurface(s);
    return ok;
}

}  // namespace ui
