#pragma once
#include <string>
#include <string_view>

namespace util {

// Les raccourcis sont écrits « Ctrl+… » dans le code et dans les textes (convention Windows et ImGui).
// Sous macOS, ImGui échange Cmd et Ctrl (io.ConfigMacOSXBehaviors) : la touche réelle est Cmd, et les
// déplacements ou suppressions par mot se font avec Option (« Ctrl+← », « Ctrl+Retour arrière »).
// `mac` choisit la plateforme ; la version sans argument prend celle de la compilation.
// Le résultat est une nouvelle chaîne : ne pas garder de c_str() d'un temporaire au-delà de l'appel.
std::string shortcutText(std::string_view text, bool mac);
std::string shortcutText(std::string_view text);

}  // namespace util
