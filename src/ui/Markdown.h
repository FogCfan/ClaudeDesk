#pragma once
// Rendu Markdown minimal pour ImGui : titres, listes, citations, blocs de code
// (avec bouton Copier), tableaux, et dans le texte : **gras**, *italique*,
// `code`, [liens](url). Le texte est découpé mot à mot pour le retour à la ligne.
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct ImFont;
struct ImVec4;

namespace ui {

struct MdBlock {
    enum Type { Paragraph, Heading, Bullet, Numbered, Code, Quote, Rule, Table, Image } type = Paragraph;
    int level = 0;        // titre : 1..6 ; liste : niveau d'indentation
    std::string text;     // image : texte de remplacement
    std::string lang;     // bloc de code ; image : son adresse
    std::string number;   // liste numérotée
};

std::vector<MdBlock> parseMarkdown(std::string_view src);

struct MdStyle {
    ImFont* body = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
    bool wrapCode = false;
    ImFont* italic = nullptr;
    // Dessine une image seule sur sa ligne (« ![texte](adresse) ») ; faux : affichée comme un lien.
    const std::function<bool(const std::string& alt, const std::string& url)>* image = nullptr;
};

// Rend une liste de blocs. `idSeed` distingue les boutons de copie entre messages. Le texte est sélectionnable à la
// souris : dans la sélection de l'appelant (selBegin) s'il en a ouvert une, sinon dans un bloc à lui (SelScope).
void renderMarkdown(const std::vector<MdBlock>& blocks, const MdStyle& style, int idSeed);
// Rend une ligne avec mise en forme en ligne, retour à la ligne à `wrapRight` (x écran).
void renderRichText(std::string_view text, const MdStyle& style, float wrapRight);

// Bloc de texte sélectionnable (InputTextMultiline en lecture seule, hauteur auto).
void selectableText(const char* id, const std::string& text, float width, ImFont* font = nullptr);

// --- Sélection à la souris dans le texte rendu (comme une page web) -------------------------------------------
// Entre selBegin et selEnd, chaque morceau de texte dessiné par le Markdown (ou par selText) est mémorisé avec sa
// position : glisser sélectionne, double-clic = mot, triple-clic = paragraphe, Ctrl+A = tout le bloc, Ctrl+C copie,
// Échap ou un clic ailleurs efface. Une sélection appartient à un seul bloc (`owner`, ex. l'index du message).
struct TextSelection {
    int owner = -1;           // bloc sélectionné, -1 : aucun
    int aRun = 0, aOff = 0;   // ancre (morceau, octet)
    int bRun = 0, bOff = 0;   // point courant
    bool dragging = false;
    std::string text;         // texte sélectionné, recalculé à chaque image où le bloc est rendu
    bool active() const { return owner >= 0 && !text.empty(); }
    void clear() {
        owner = -1;
        dragging = false;
        text.clear();
    }
};
// Appelés dans la fenêtre qui fait défiler les blocs, sous un PushID propre au bloc.
void selBegin(TextSelection* sel, int owner);
bool selEnd();  // vrai : la sélection vient d'être copiée (Ctrl+C)
// TextUnformatted d'une seule ligne, mémorisé pour la sélection.
void selText(const char* b, const char* e = nullptr);
// Texte de plusieurs lignes, coupé à `wrapRight` (x écran ; FLT_MAX : pas de retour à la ligne), sélectionnable.
void selTextWrapped(std::string_view text, float wrapRight);
// Séparateur avant le prochain morceau dans le texte copié : 1 = retour à la ligne, 2 = tabulation (cellule).
void selBreak(int kind = 1);

// Même chose sans état à tenir : la sélection est commune à toute l'interface (une seule à la fois), le clic droit
// propose « Copier la sélection ». Sans effet à l'intérieur d'un bloc déjà ouvert. `seed` : stable d'une image à l'autre.
class SelScope {
public:
    explicit SelScope(const char* seed);
    explicit SelScope(int seed);
    ~SelScope();
    SelScope(const SelScope&) = delete;
    SelScope& operator=(const SelScope&) = delete;

private:
    void open(unsigned id);
    unsigned id_ = 0;  // 0 : bloc de l'appelant
};
// Texte simple sélectionnable, à la place de TextUnformatted / TextWrapped / TextColored pour tout ce qui se lit
// (compte rendu, erreur, chemin…) ; pas pour un libellé cliquable. Retour à la ligne selon PushTextWrapPos, sinon au bord du
// contenu ; `wrap` faux : jamais. Compte pour un seul élément (IsItemHovered, SameLine).
void plainText(std::string_view text, const ImVec4* color = nullptr, bool wrap = true);
void plainText(std::string_view text, const ImVec4& color);
const std::string& scopeSelection();  // texte sélectionné hors conversations (vide : aucun)
bool selTakeCopied();        // vrai une fois après une copie faite dans un SelScope
bool selHandlesEscape();     // une sélection affichée attend Échap : ne pas l'utiliser pour autre chose

}  // namespace ui
