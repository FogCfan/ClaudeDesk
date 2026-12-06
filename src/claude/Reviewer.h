#pragma once
// Relecture d'une tentative par Claude (docs/local-modes/01-plan.md, lot B7).
//
// Après une vérification verte (compilation, tests figés, tests cachés), un appel ponctuel à Claude (Haiku par défaut,
// sans outils) relit le diff : conformité à la spécification et à l'interface, cas oubliés, code fragile. Un verdict
// « request_changes » compte comme une tentative échouée. Le modèle local ne relit JAMAIS son propre travail.
#include <memory>
#include <string>
#include <vector>

namespace claude {

struct FileChange {
    std::string path;
    std::string before;  // vide = fichier créé
    std::string after;
};

// Diff unifié (contexte de `context` lignes) entre deux versions d'un fichier ; vide si identiques.
std::string unifiedDiff(const std::string& path, const std::string& before, const std::string& after, int context = 3);
// Diffs de toutes les modifications, coupés à `maxChars` (au dernier fichier complet si possible).
std::string changesDiff(const std::vector<FileChange>& changes, size_t maxChars = 60000);

struct ReviewVerdict {
    bool valid = false;  // réponse comprise
    bool approve = false;
    std::vector<std::string> issues;
    std::string error;   // si !valid
};

// Le relecteur peut-il être ce modèle ? Refuse le fournisseur local et les modèles inconnus de Claude.
bool reviewerAllowed(const std::string& reviewer, std::string& why);
// Prompt de relecture : spécification, interface, diff ; demande un JSON strict.
std::string reviewPrompt(const std::string& goal, const std::string& interfaceText, const std::string& diff);
// Analyse la réponse (JSON nu, ou dans un bloc ```json, ou au milieu d'un texte).
ReviewVerdict parseReview(const std::string& text);
// Résumé d'un refus pour la tentative suivante.
std::string reviewFailureText(const ReviewVerdict& v);

// --- Appel ponctuel de Claude (interface pour tester la voie locale sans lancer la CLI) ----------------------------
struct ClaudeCallResult {
    bool ok = false;
    std::string text;
    std::string error;
    double costUsd = 0;
};

class ClaudeCaller {
public:
    virtual ~ClaudeCaller() = default;
    virtual int start(const std::string& model, const std::string& prompt, const std::string& cwd) = 0;
    virtual bool poll(int id, ClaudeCallResult& out) = 0;
    virtual void cancel(int id) = 0;
};

// Implémentation réelle : `claude -p` sans outils (OneShot), facturé comme les autres processus (ChildEnv).
class OneShotCaller : public ClaudeCaller {
public:
    explicit OneShotCaller(std::string claudeExe);
    ~OneShotCaller() override;
    int start(const std::string& model, const std::string& prompt, const std::string& cwd) override;
    bool poll(int id, ClaudeCallResult& out) override;
    void cancel(int id) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace claude
