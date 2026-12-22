#pragma once
// Lecture d'une vidéo ou d'un son dans la visionneuse, par le décodeur du système (aucune bibliothèque à livrer) :
//   macOS   AVFoundation (VideoPlayer_mac.mm) ;
//   Windows Media Foundation, chargé à la demande : absent des éditions « N » (VideoPlayer.cpp) ;
//   ailleurs : non disponible, le fichier s'ouvre dans le lecteur du système.
// Tout se passe sur le fil de l'interface ; le décodage et le son ont leurs propres fils, gérés par le système.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct SDL_Renderer;
struct SDL_Texture;

namespace ui {

// Moteur d'une plateforme.
class VideoBackend {
public:
    enum class State { Loading, Ready, Failed };
    virtual ~VideoBackend() = default;
    virtual State state() = 0;
    virtual void size(int& w, int& h) = 0;  // 0 × 0 : son seul
    virtual double duration() = 0;          // 0 : inconnue
    virtual double time() = 0;
    virtual bool playing() = 0;
    virtual bool ended() = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void seek(double seconds, bool exact) = 0;
    virtual void setVolume(float volume) = 0;  // 0 à 1
    // Nouvelle image, s'il y en a une : pixels BGRA, `pitch` octets par ligne. Faux sinon.
    virtual bool frame(const std::function<void(const void* pixels, int pitch, int w, int h)>& use) = 0;
};
// nullptr : pas de lecteur sur cette machine.
std::unique_ptr<VideoBackend> createVideoBackend(const std::string& path);

class VideoPlayer {
public:
    using State = VideoBackend::State;
    ~VideoPlayer() { close(); }
    // Sans effet si ce fichier (même date) est déjà ouvert.
    void open(const std::string& path, int64_t stamp, bool autoplay);
    void close();  // avant SDL_DestroyRenderer
    bool isOpen() const { return !path_.empty(); }

    void update(SDL_Renderer* renderer);  // une fois par image dessinée
    State state() const { return state_; }
    SDL_Texture* texture() const { return tex_; }
    int width() const { return w_; }
    int height() const { return h_; }
    double duration() const { return duration_; }
    double time() const;
    bool playing() const { return playing_; }
    bool active() const;  // il faut continuer à dessiner

    void toggle();  // lire / pause ; à la fin : reprend au début
    void seek(double seconds, bool exact);
    float volume = 0.8f;
    bool muted = false;

private:
    std::unique_ptr<VideoBackend> backend_;
    std::string path_;
    int64_t stamp_ = 0;
    State state_ = State::Failed;
    SDL_Texture* tex_ = nullptr;
    int texW_ = 0, texH_ = 0, w_ = 0, h_ = 0;
    double duration_ = 0, seekTo_ = -1;
    uint64_t wakeUntil_ = 0;  // après un déplacement, l'image arrive un peu plus tard
    bool playing_ = false, autoplay_ = false;
    float applied_ = -1;
};

}  // namespace ui
