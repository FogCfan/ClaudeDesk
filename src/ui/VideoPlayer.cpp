#include "ui/VideoPlayer.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include <SDL3/SDL.h>

#include "util/Strings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// initguid.h : les identifiants de Media Foundation sont définis ici, sans dépendre d'une bibliothèque d'import.
#include <initguid.h>
#include <objbase.h>
#include <oleauto.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <wincodec.h>
#endif

namespace ui {

// ---------------------------------------------------------------------------------------------------------------------
// Partie commune
// ---------------------------------------------------------------------------------------------------------------------

void VideoPlayer::open(const std::string& path, int64_t stamp, bool autoplay) {
    if (path == path_ && stamp == stamp_) return;
    close();
    path_ = path;
    stamp_ = stamp;
    autoplay_ = autoplay;
    backend_ = createVideoBackend(path);
    state_ = backend_ ? State::Loading : State::Failed;
}

void VideoPlayer::close() {
    backend_.reset();
    if (tex_) SDL_DestroyTexture(tex_);
    tex_ = nullptr;
    path_.clear();
    stamp_ = 0;
    texW_ = texH_ = w_ = h_ = 0;
    duration_ = 0;
    seekTo_ = applied_ = -1;
    wakeUntil_ = 0;
    playing_ = autoplay_ = false;
    state_ = State::Failed;
}

void VideoPlayer::update(SDL_Renderer* renderer) {
    if (!backend_) return;
    const State was = state_;
    state_ = backend_->state();
    if (state_ != State::Ready) {
        playing_ = false;
        return;
    }
    if (const float v = muted ? 0.0f : volume; v != applied_) backend_->setVolume(applied_ = v);
    if (was != State::Ready) {
        wakeUntil_ = SDL_GetTicks() + 1000;
        if (autoplay_) backend_->play();
        autoplay_ = false;
    }
    duration_ = backend_->duration();
    playing_ = backend_->playing();
    backend_->size(w_, h_);
    backend_->frame([&](const void* pixels, int pitch, int w, int h) {
        if (!tex_ || texW_ != w || texH_ != h) {
            if (tex_) SDL_DestroyTexture(tex_);
            tex_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_STREAMING, w, h);
            texW_ = w, texH_ = h;
            if (tex_) SDL_SetTextureBlendMode(tex_, SDL_BLENDMODE_NONE);
        }
        if (tex_) SDL_UpdateTexture(tex_, nullptr, pixels, pitch);
        seekTo_ = -1;
    });
    if (SDL_GetTicks() > wakeUntil_) seekTo_ = -1;
}

double VideoPlayer::time() const {
    if (!backend_ || state_ != State::Ready) return 0;
    const double t = seekTo_ >= 0 ? seekTo_ : backend_->time();
    return duration_ > 0 ? std::clamp(t, 0.0, duration_) : std::max(0.0, t);
}

bool VideoPlayer::active() const {
    return backend_ && (state_ == State::Loading || playing_ || SDL_GetTicks() < wakeUntil_);
}

void VideoPlayer::toggle() {
    if (!backend_ || state_ != State::Ready) return;
    if (playing_) {
        backend_->pause();
    } else {
        if (backend_->ended()) backend_->seek(0, true);
        backend_->play();
    }
    playing_ = !playing_;
    wakeUntil_ = SDL_GetTicks() + 500;
}

void VideoPlayer::seek(double s, bool exact) {
    if (!backend_ || state_ != State::Ready) return;
    s = std::clamp(s, 0.0, duration_ > 0 ? duration_ : s);
    backend_->seek(s, exact);
    seekTo_ = s;  // affiché tout de suite, sans attendre l'image
    wakeUntil_ = SDL_GetTicks() + 700;
}

// ---------------------------------------------------------------------------------------------------------------------
// Windows : IMFMediaEngine en mode « serveur d'images », copie dans un bitmap WIC (pas de Direct3D à partager avec SDL)
// ---------------------------------------------------------------------------------------------------------------------
#ifdef _WIN32

namespace {

template <class T>
void drop(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

// Fonctions de mfplat.dll, chargées à la demande : un import direct empêcherait ClaudeDesk de démarrer là où elle manque.
struct MfApi {
    HRESULT(STDAPICALLTYPE* startup)(ULONG, DWORD) = nullptr;
    HRESULT(STDAPICALLTYPE* createAttributes)(IMFAttributes**, UINT32) = nullptr;
    HRESULT(STDAPICALLTYPE* createFile)(MF_FILE_ACCESSMODE, MF_FILE_OPENMODE, MF_FILE_FLAGS, LPCWSTR, IMFByteStream**) = nullptr;
    bool ok = false;
};
const MfApi& mf() {
    static const MfApi api = [] {
        MfApi a;
        HMODULE dll = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return a;
        auto get = [dll](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
            return fn != nullptr;
        };
        a.ok = get(a.startup, "MFStartup") && get(a.createAttributes, "MFCreateAttributes") && get(a.createFile, "MFCreateFile") &&
               SUCCEEDED(a.startup(MF_VERSION, MFSTARTUP_FULL));
        return a;
    }();
    return api;
}

// Événements du moteur, reçus sur un fil de Media Foundation : seulement des drapeaux.
class Notify final : public IMFMediaEngineNotify {
public:
    std::atomic<bool> ready{false}, failed{false};
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (IsEqualGUID(id, __uuidof(IMFMediaEngineNotify)) || IsEqualGUID(id, __uuidof(IUnknown))) {
            *out = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        if (event == MF_MEDIA_ENGINE_EVENT_LOADEDDATA || event == MF_MEDIA_ENGINE_EVENT_CANPLAY) ready = true;
        if (event == MF_MEDIA_ENGINE_EVENT_ERROR) failed = true;
        return S_OK;
    }

private:
    ~Notify() = default;  // détruit par Release()
    std::atomic<ULONG> refs_{1};
};

class WinVideo final : public VideoBackend {
public:
    ~WinVideo() override {
        if (engine_) engine_->Shutdown();
        drop(engine_);
        drop(notify_);
        drop(bitmap_);
        drop(wic_);
        if (co_) CoUninitialize();
    }
    bool open(const std::string& path) {
        co_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        if (!mf().ok) return false;
        std::wstring wp = util::widen(path);
        std::replace(wp.begin(), wp.end(), L'/', L'\\');
        IMFMediaEngineClassFactory* factory = nullptr;
        IMFAttributes* attrs = nullptr;
        IMFMediaEngineEx* ex = nullptr;
        IMFByteStream* stream = nullptr;
        notify_ = new Notify;
        bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_))) &&
                  SUCCEEDED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
                  SUCCEEDED(mf().createAttributes(&attrs, 2)) && SUCCEEDED(attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify_)) &&
                  SUCCEEDED(attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, 87 /* DXGI_FORMAT_B8G8R8A8_UNORM */)) &&
                  SUCCEEDED(factory->CreateInstance(0, attrs, &engine_)) && SUCCEEDED(engine_->QueryInterface(IID_PPV_ARGS(&ex))) &&
                  SUCCEEDED(mf().createFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, wp.c_str(), &stream));
        if (ok) {
            engine_->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
            BSTR url = SysAllocString(wp.c_str());  // n'indique que le type (extension) : le contenu vient du flux
            ok = SUCCEEDED(ex->SetSourceFromByteStream(stream, url));
            SysFreeString(url);
        }
        drop(stream);
        drop(ex);
        drop(attrs);
        drop(factory);
        return ok;
    }
    State state() override { return notify_->failed ? State::Failed : notify_->ready ? State::Ready : State::Loading; }
    void size(int& w, int& h) override {
        DWORD x = 0, y = 0;
        if (!engine_->HasVideo() || FAILED(engine_->GetNativeVideoSize(&x, &y))) x = y = 0;
        w = (int)x, h = (int)y;
    }
    double duration() override {
        const double d = engine_->GetDuration();
        return std::isfinite(d) && d > 0 ? d : 0;
    }
    double time() override { return engine_->GetCurrentTime(); }
    bool playing() override { return !engine_->IsPaused() && !engine_->IsEnded(); }
    bool ended() override { return engine_->IsEnded(); }
    void play() override { engine_->Play(); }
    void pause() override { engine_->Pause(); }
    void seek(double s, bool) override { engine_->SetCurrentTime(s); }
    void setVolume(float v) override { engine_->SetVolume(v); }
    bool frame(const std::function<void(const void*, int, int, int)>& use) override {
        LONGLONG pts = 0;
        int w = 0, h = 0;
        size(w, h);
        if (w <= 0 || h <= 0 || engine_->OnVideoStreamTick(&pts) != S_OK) return false;
        // 1920 px au plus : la visionneuse n'en montre pas davantage, et une vidéo 4K resterait fluide.
        const double k = std::min(1.0, 1920.0 / std::max(w, h));
        w = std::max(1, (int)(w * k)), h = std::max(1, (int)(h * k));
        if (!bitmap_ || bw_ != w || bh_ != h) {
            drop(bitmap_);
            if (FAILED(wic_->CreateBitmap((UINT)w, (UINT)h, GUID_WICPixelFormat32bppBGRA, WICBitmapCacheOnDemand, &bitmap_))) return false;
            bw_ = w, bh_ = h;
        }
        const RECT dst{0, 0, w, h};
        const MFARGB black{0, 0, 0, 255};
        if (FAILED(engine_->TransferVideoFrame(bitmap_, nullptr, &dst, &black))) return false;
        const WICRect all{0, 0, w, h};
        IWICBitmapLock* lock = nullptr;
        if (FAILED(bitmap_->Lock(&all, WICBitmapLockRead, &lock))) return false;
        UINT stride = 0, bytes = 0;
        BYTE* data = nullptr;
        const bool ok = SUCCEEDED(lock->GetStride(&stride)) && SUCCEEDED(lock->GetDataPointer(&bytes, &data)) && data;
        if (ok) use(data, (int)stride, w, h);
        lock->Release();
        return ok;
    }

private:
    bool co_ = false;
    IMFMediaEngine* engine_ = nullptr;
    Notify* notify_ = nullptr;
    IWICImagingFactory* wic_ = nullptr;
    IWICBitmap* bitmap_ = nullptr;
    int bw_ = 0, bh_ = 0;
};

}  // namespace

std::unique_ptr<VideoBackend> createVideoBackend(const std::string& path) {
    auto v = std::make_unique<WinVideo>();
    if (!v->open(path)) return nullptr;
    return v;
}

#elif !defined(__APPLE__)

std::unique_ptr<VideoBackend> createVideoBackend(const std::string&) { return nullptr; }

#endif

}  // namespace ui
