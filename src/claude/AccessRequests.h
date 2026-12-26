#pragma once
// Demandes de lecture hors du projet (« @@ACCES <chemin absolu> … @@FIN ») : contrôle du chemin, accord ou refus de
// l'utilisateur, règles transmises au CLI. Sans interface ni processus : testable seul.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {

struct AccessAsk {
    std::string path, reason;
};

// Corps d'un bloc : première ligne = chemin (guillemets et accents graves retirés), la suite = raison.
AccessAsk parseAccessAsk(const std::string& body);

enum class AccessState { Pending, Objective, Always, Refused };

struct AccessEntry {
    int id = 0;
    std::string path;  // chemin réel : liens symboliques et « .. » résolus
    bool dir = false;
    std::string reason;
    std::string warning;  // emplacement sensible ; vide sinon
    AccessState state = AccessState::Pending;
};

std::string sensitiveWarning(const std::string& realPath, const std::string& home);
// Une règle « Read(//…) » peut-elle désigner ce seul fichier ? Faux : caractères que la syntaxe ne sait pas porter.
bool fileRuleExpressible(const std::string& path);
std::string readRule(const std::string& realPath);  // « Read(//chemin) »
std::string userHome();

struct AccessBook {
    std::vector<AccessEntry> entries;
    std::vector<std::string> replies;  // réponses pas encore transmises à l'orchestrateur
    std::vector<std::string> issued;   // dossiers et règles déjà donnés au CLI : à retirer quand l'accord tombe
    std::vector<std::string> notices;  // retraits décidés par recheck(), à inscrire au journal
    int nextId = 1;
    bool dirty = false;  // les réglages de la conversation de l'orchestrateur sont à remettre à jour

    // Traite une demande : mise en attente, ou réponse immédiate (chemin relatif, inexistant, déjà lisible, refusé).
    // `readable` : dossiers que l'orchestrateur lit déjà. Vrai si l'utilisateur a une nouvelle demande à trancher.
    bool request(const AccessAsk& ask, const std::vector<std::string>& readable, const std::string& home);
    // `state` : Objective, Always ou Refused. Faux si la demande n'attend plus, ou si la cible a changé depuis.
    bool decide(int id, AccessState state);
    bool revoke(int id);  // retire un accord
    void recheck();       // avant de transmettre : retire les accords dont la cible a été remplacée
    void endObjective();  // seuls les accords « toujours » restent

    bool hasPending() const;
    std::vector<AccessEntry> pending() const;
    // dirs() et readRules() relisent le disque : une cible absente ou remplacée n'est pas donnée.
    std::vector<std::string> dirs() const;       // dossiers accordés
    std::vector<std::string> readRules() const;  // un fichier accordé = une règle
    std::vector<std::string> denyEditRules() const;  // si l'orchestrateur peut écrire : jamais dans ce qui est accordé
    // Commande Bash ou PowerShell qui cite un chemin accordé : les règles « Edit » n'arrêtent pas un script, elle ne doit
    // pas être acceptée d'office. Repère le texte de la commande seulement : ce n'est pas un verrou.
    bool commandCitesGrant(const std::string& tool, const nlohmann::json& input, const std::string& cwd,
                           const std::string& home) const;
    bool wasIssued(const std::string& s) const;
    void noteIssued(const std::vector<std::string>& values);
    std::string takeReplies();  // message pour l'orchestrateur, vide s'il n'y a rien à dire

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};

}  // namespace claude
