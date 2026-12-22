#pragma once
// Contenu lisible de documents, pour leur aperçu : Word, PowerPoint et notebooks en Markdown, Excel et CSV en tableau.
// Lecture seule et volontairement simple (texte, titres, listes, tableaux) : la mise en page exacte reste au logiciel
// d'origine.
#include <filesystem>
#include <string>
#include <vector>

namespace util {

using TableRows = std::vector<std::vector<std::string>>;

// Vides si le fichier est illisible.
std::string docxToMarkdown(const std::filesystem::path& p, size_t maxBytes = 400 * 1024);
std::string pptxToMarkdown(const std::filesystem::path& p, size_t maxBytes = 400 * 1024);
TableRows xlsxToTable(const std::filesystem::path& p, size_t maxRows = 1000, size_t maxCols = 50);  // première feuille
std::string notebookToMarkdown(const std::string& jsonText);

// Séparateur deviné sur la première ligne (« , », « ; », tabulation, « | ») si `sep` vaut 0.
TableRows parseCsv(const std::string& text, size_t maxRows = 1000, size_t maxCols = 50, char sep = 0);

// SVG redimensionné : la balise racine reçoit une largeur et une hauteur telles que le plus grand côté fasse `maxDim`
// (et un viewBox s'il manquait), pour une conversion nette. Vide si le texte n'est pas un SVG.
std::string svgScaledTo(const std::string& svg, int maxDim, int* width = nullptr, int* height = nullptr);

// Nombre d'images d'un GIF et taille de l'écran logique (parcours des blocs, sans décoder). 0 si illisible.
int gifFrameCount(const unsigned char* data, size_t size, int* width = nullptr, int* height = nullptr);

}  // namespace util
