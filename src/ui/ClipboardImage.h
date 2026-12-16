#pragma once
// Image du presse-papiers (capture Win+Maj+S, Impr. écran, « Copier l'image » d'un navigateur…) encodée en PNG,
// pour la joindre à un message par Ctrl+V.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Surface;

namespace ui {

struct ClipboardImage {
    std::vector<uint8_t> png;
    int width = 0, height = 0;   // dimensions envoyées (après réduction éventuelle)
    int srcWidth = 0, srcHeight = 0;
};

// Vrai si le presse-papiers contient une image (sans la lire).
bool clipboardHasImage();
// Lit l'image du presse-papiers en PNG d'au plus maxBytes (réduite par paliers si besoin). Faux : aucune image
// lisible ; `error` dit pourquoi quand une image était là mais n'a pas pu être convertie.
bool readClipboardImage(ClipboardImage& out, size_t maxBytes, std::string& error);
// PNG → surface (vignettes). nullptr si illisible. À libérer avec SDL_DestroySurface.
SDL_Surface* decodePng(const std::vector<uint8_t>& png);

}  // namespace ui
