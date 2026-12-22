#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace util {

fs::path homeDir();          // %USERPROFILE% (Windows), $HOME ailleurs
fs::path appDataDir();       // %APPDATA%\ClaudeDesk, ~/Library/Application Support/ClaudeDesk (macOS), créé si absent
fs::path documentsDir();     // %USERPROFILE%\Documents
fs::path claudeConfigDir();  // %USERPROFILE%\.claude

// Lecture / écriture de fichiers texte entiers (UTF-8). L'écriture passe par un
// fichier temporaire puis un renommage, pour ne jamais laisser un JSON à moitié écrit.
bool readFile(const fs::path& p, std::string& out);
bool writeFileAtomic(const fs::path& p, const std::string& content);
bool readBinary(const fs::path& p, std::vector<unsigned char>& out);

// Chemin UTF-8 <-> fs::path sans dépendre de la page de code ANSI.
fs::path pathFromUtf8(const std::string& s);
std::string pathToUtf8(const fs::path& p);

// Lien de dossier `link` → `target` (jonction NTFS sous Windows, sans droit particulier ; lien symbolique ailleurs).
// `link` ne doit pas exister ; son dossier parent, si. Faux en cas d'échec (`error` dit pourquoi).
bool linkDirectory(const fs::path& target, const fs::path& link, std::string* error = nullptr);
// `p` est-il un lien de dossier (jonction ou lien symbolique) ?
bool isDirectoryLink(const fs::path& p);

// Ouvre un dossier/fichier dans l'Explorateur ou une URL dans le navigateur.
void openInShell(const std::string& target);
// Montre un fichier, sélectionné, dans l'Explorateur ou le Finder.
void revealInShell(const std::string& path);

// Relance l'exécutable courant avec les mêmes arguments (l'appelant doit ensuite quitter).
bool relaunchSelf();

// Mémorise argc/argv (utilisés par relaunchSelf hors Windows). À appeler depuis main().
void setLaunchArgs(int argc, char** argv);

// macOS / Linux : remplace le PATH minimal hérité du Finder par celui du shell de connexion
// (Homebrew, node, ~/.local/bin…), pour trouver `claude` et ce qu'il lance. Sans effet sous Windows.
void importLoginShellPath();

}  // namespace util
