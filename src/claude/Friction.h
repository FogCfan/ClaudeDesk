#pragma once
// Journal des frictions : ce qui gêne l'orchestration (directive refusée, réponse sans directive, conflit…), une ligne
// JSON par événement dans « _frictions.jsonl », à côté de « _orchestrateur.json ». Aucun appel à un modèle.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace claude {

extern const char* const kFrictionFile;  // « _frictions.jsonl »
constexpr size_t kFrictionMaxBytes = 256 * 1024;
constexpr size_t kFrictionTextChars = 160;  // raison et extrait, en caractères

struct Friction {
    int64_t time = 0;     // secondes Unix
    std::string type;     // directive, sans_directive, compte_rendu, conflit, verification, contexte, worktree, outil_refuse
    std::string actor;    // « cerveau » ou nom de l'agent
    std::string target;   // directive ou outil concerné ("" si aucun)
    std::string reason;   // formule courte et stable : les résumés regroupent dessus
    std::string excerpt;  // détail, sur une ligne
};

// Outil ou commande refusé à une conversation (type « outil_refuse »).
struct ToolRefusal {
    std::string tool;     // « Bash », « Write »…
    std::string reason;   // « règle du projet », « mode automatique », « lecture seule », « refus de l'utilisateur »…
    std::string excerpt;  // début de la commande ou chemin, secrets masqués
};

// Motif d'un résultat d'outil en erreur quand il commence par une formule de refus du CLI ; "" sinon (échec ordinaire).
std::string refusalReason(std::string_view resultText, std::string_view permissionMode);
// Premiers mots d'une commande, ce qui ressemble à un jeton, une clé ou un mot de passe remplacé par « *** ».
std::string commandExcerpt(const std::string& command);

// Ligne JSON (sans saut de ligne) ; raison et extrait ramenés à une ligne de kFrictionTextChars caractères au plus.
std::string frictionLine(const Friction& f);
// Ajoute la ligne ; au-delà de maxBytes, les plus anciennes partent. Le dossier doit exister (jamais créé).
// Ne lève pas : faux si rien n'a été écrit.
bool appendFriction(const std::filesystem::path& file, const Friction& f, size_t maxBytes = kFrictionMaxBytes);

// Lignes abîmées (JSON invalide, date ou type absents) ignorées.
std::vector<Friction> parseFrictions(std::string_view text);
std::vector<Friction> readFrictions(const std::filesystem::path& file);

struct FrictionSummary {
    int total = 0;
    std::map<std::string, int> byType, byActor;
};
// Événements datés dans [from, to] ; 0 = sans borne de ce côté.
FrictionSummary summarizeFrictions(const std::vector<Friction>& list, int64_t from = 0, int64_t to = 0);

}  // namespace claude
