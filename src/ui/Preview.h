#pragma once
// Aperçus de fichiers (images, GIF animés, SVG, pages HTML, PDF, vidéos, documents), préparés en arrière-plan.
// Le fil d'interface demande un aperçu à chaque image ; il reçoit tout de suite l'état connu (en cours, prêt, aucun).
//
// Décodage : stb_image (PNG, JPEG, GIF, BMP). Le reste est converti en PNG par ce que la machine fournit déjà :
//   macOS   sips (SVG, WebP, TIFF, HEIC) et qlmanage (PDF, vidéo, Office) ;
//   Windows vignettes de l'Explorateur (IShellItemImageFactory) ;
//   partout Chrome, Edge ou Chromium sans fenêtre pour HTML (et SVG sous Windows), SANS accès au réseau.
// Conversions gardées dans <données>/apercus (purge après 14 jours). Rien n'est modifié à côté des fichiers.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "claude/Artifacts.h"
#include "ui/Markdown.h"
#include "util/DocText.h"

struct SDL_Renderer;
struct SDL_Texture;

namespace ui {

enum class PreviewState { Loading, Ready, None };

struct PreviewImage {
    PreviewState state = PreviewState::Loading;
    SDL_Texture* tex = nullptr;   // image courante (animation comprise)
    int w = 0, h = 0;             // dimensions de la texture
    int srcW = 0, srcH = 0;       // dimensions d'origine
    int frames = 1;
    bool alpha = false;           // a des zones transparentes : poser un fond clair dessous
};

struct PreviewText {
    PreviewState state = PreviewState::Loading;
    std::string text;             // source ou texte extrait
    std::vector<MdBlock> blocks;  // Markdown, Word, PowerPoint, notebook
    util::TableRows table;        // CSV, Excel
    std::string dir;              // dossier du fichier (images relatives d'un Markdown)
    bool truncated = false;
};

class PreviewStore {
public:
    PreviewStore();
    ~PreviewStore();
    void init(SDL_Renderer* renderer, const std::string& cacheDir);
    void shutdown();  // arrête les fils et libère les textures : avant SDL_DestroyRenderer
    bool webPages = true;  // aperçu des pages HTML par un navigateur sans fenêtre

    // `large` : version de la visionneuse (4096 px au plus) au lieu de la vignette (900 px). `play` : faire avancer un GIF.
    const PreviewImage& image(const std::string& path, claude::ArtifactKind kind, bool large, double now, bool play = true);
    const PreviewText& text(const std::string& path, claude::ArtifactKind kind, double now);
    // Une fois par image, avant tout dessin : récupère les résultats, libère ce qui ne sert plus.
    void pump(double now);
    bool loading() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Vignette d'un fichier par le système (Windows) : pixels RGBA. Faux ailleurs ou sans vignette.
bool shellThumbnail(const std::string& path, int size, std::vector<uint8_t>& rgba, int& w, int& h);
// Chrome, Edge ou Chromium installé sur cette machine ; "" sinon.
std::string findHeadlessBrowser();

}  // namespace ui
