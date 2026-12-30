#pragma once
// Réglages de l'application, sauvegardés dans %APPDATA%\ClaudeDesk\settings.json
// (macOS : ~/Library/Application Support/ClaudeDesk/settings.json).
#include <string>
#include <vector>

#include "claude/ApiBudget.h"
#include "claude/LocalModes.h"
#include "claude/Models.h"
#include "claude/SessionConfig.h"

namespace app {

struct PromptPreset {
    std::string name;
    std::string text;
};

// Préréglages d'énergie (valeurs de Settings::energyMode).
enum EnergyMode { EnergyAuto = 0, EnergyPerformance = 1, EnergyBalanced = 2, EnergySaver = 3, EnergyCustom = 4 };
const char* energyModeLabel(int mode);
const char* energyModeSummary(int mode);

struct Settings;
// Applique un préréglage fixe (Performance, Équilibré, Économie) aux réglages graphiques.
void applyEnergyPreset(Settings& s, int preset);
// Les réglages graphiques correspondent-ils exactement à ce préréglage ?
bool energyPresetMatches(const Settings& s, int preset);

struct Settings {
    std::string claudeExe;              // vide = détection automatique
    // Facturation des processus claude : "auto" (comme un terminal), "subscription" (abonnement : ANTHROPIC_API_KEY
    // masquée) ou "api_key" (clé API, cf. claude/ChildEnv.h). La clé elle-même n'est PAS ici : api_key.bin, chiffré.
    std::string authMode = "auto";
    claude::ApiLimits apiLimits;        // plafonds de dépenses avec une clé API (claude/ApiBudget.h)
    std::string workspaceRoot;          // vide = Documents\ClaudeDesk
    std::string defaultCwd;             // dossier de travail par défaut hors projet
    claude::SessionConfig defaultConfig;
    std::vector<PromptPreset> promptPresets;

    // Éditeur / affichage
    float fontSize = 17.0f;             // ≈ 13 px CSS en Segoe UI : la taille de VS Code
    // Polices fournies avec ClaudeDesk (dossier fonts/) : interface "plex" (IBM Plex Sans), "noto", "inter", ou
    // "system" (Segoe UI…) ; code "jetbrains" ou "system" (Consolas…). Sous Windows, défaut = Segoe UI, comme VS Code.
#ifdef _WIN32
    std::string uiFont = "system";
#else
    std::string uiFont = "plex";
#endif
    std::string monoFont = "jetbrains";
    // Densité du texte (ImFontConfig::RasterizerMultiply) : > 1 épaissit les traits fins, plus net sur fond sombre.
    float fontWeight = 1.15f;
    int fontsVersion = 3;               // migrations des réglages de police (voir Settings::load)
    float uiScale = 1.0f;
    int theme = 0;                      // 0 sombre, 1 clair, 2 crépuscule
    bool simpleMode = false;            // mode simplifié : un choix par écran (Apparence, menu Affichage)
    bool compactUi = false;             // densité compacte (marges et espacements réduits)
    int orchMaxAgents = 0;              // agents au travail, toutes orchestrations confondues (0 = automatique)
    double orchUsageCeiling = 0;        // fenêtre de 5 h (0..1) à ne pas dépasser par les orchestrations (0 = aucun)
    bool enterSends = true;             // Entrée envoie, Maj+Entrée = nouvelle ligne
    // Cockpit : panneaux ouverts, retenus d'un lancement à l'autre. Usage, Inspecteur et Configuration viennent à la demande.
    bool panelProjects = true, panelInspector = false, panelUsage = false, panelConfig = false;
    bool panelsNote = false;  // réglages d'une version antérieure : note « les panneaux viennent à la demande »
    bool showThinking = true;
    bool expandTools = false;
    bool wrapCode = false;
    bool artifactPreviews = true;       // aperçus des résultats (images, documents…) dans le fil
    bool webPreviews = true;            // pages HTML : rendues par un navigateur sans fenêtre, sans réseau
    bool notifyOnFinish = true;         // fait clignoter la barre des tâches
    bool closeToTray = false;           // la croix cache la fenêtre : ClaudeDesk continue dans la zone de notification
    bool autoRefreshUsage = true;       // mesure l'usage au lancement et quand la mesure est périmée
    bool confirmBypass = true;
    bool tutorialSeen = false;          // ancien indicateur (migration)
    int launchCount = 0;                // 1er lancement : guide ; 2 à 11 : rappel ; ensuite rien

    // Graphismes
    int fpsMode = 0;                    // 0 VSync (fréquence de l'écran), 1 limite personnalisée, 2 illimité
    int fpsCap = 144;
    bool ecoIdle = false;               // ne redessiner qu'en cas d'activité
    bool ecoBackground = false;         // cadence réduite (backgroundFps) quand l'application n'a pas le focus
    int backgroundFps = 30;             // cadence en arrière-plan (et réduite) quand ecoBackground
    bool showFps = false;
    bool animations = true;
    float animSpeed = 1.0f;
    bool smoothScroll = true;
    bool glowEffects = true;
    bool highQuality = true;            // courbes / cercles plus finement tessellés
    // 0 FreeType léger, 1 FreeType sans grille (doux mais flou), 2 stb_truetype, 3 FreeType avec le hinting de la police
    // (le plus net : chaque trait tombe sur un pixel)
    int fontRenderer = 3;
    std::string renderDriver;           // "" = auto ; direct3d12, direct3d11, vulkan, opengl, gpu, software          // premier lancement : proposer la visite guidée
    // Énergie : préréglage choisi (EnergyMode). Automatique = Performance sur secteur, Économie sur batterie
    // (réglables). Modifier un réglage de détail fait passer en « Personnalisé ».
    int energyMode = 0;
    int energyOnAc = 1;                 // préréglage sur secteur (mode automatique)
    int energyOnBattery = 3;            // préréglage sur batterie (mode automatique)
    bool dashDetached = false;          // tableau de bord dans sa propre fenêtre
    // Page Orchestrateur : disposition réglable (séparateurs glissables), en fractions de la place disponible
    float orchLeftFrac = 0.42f;         // largeur du panneau de gauche (bilan, équipe, réglages, journal)
    bool dashShowIdle = true;
    int64_t dashSeenAt = 0;             // dernier passage au tableau de bord (« Depuis hier »)

    // Cowork
    bool injectContext = true;          // contexte du dossier dans les nouvelles sessions
    bool autoRecap = false;             // récap automatique à la fermeture d'une conversation
    std::string recapModel = "haiku";
    // Serveur local (llama-server) des modes d'économie de l'orchestrateur, commun à tous les projets.
    claude::LocalLlmSettings localLlm;
    // Accès aux modèles observé pour ce compte (Fable hors abonnement Pro…), cf. claude/Models.h
    claude::ModelAccessBook modelAccess;
    // Mises à jour de Claude Code : "auto" (quand rien ne travaille), "notify" ou "off" (claude/CliUpdate.h).
    std::string cliUpdates = "auto";
    bool prepareUpdates = false;        // préparer les nouvelles versions de l'application en arrière-plan
    std::string cliUpdateFailed;        // version dont l'installation a échoué : plus d'essai automatique
    claude::CliCatalog cliCatalog;      // modèles connus de la CLI installée, relus à chaque lancement
    int autosaveSeconds = 5;

    std::vector<std::string> recentCwds;
    std::vector<std::string> promptHistory;  // derniers messages envoyés (rappel avec Ctrl+Haut)
    std::vector<std::string> openOrchestrations;  // projets des orchestrations en cours, rechargés au lancement
    std::vector<std::string> openTabs;       // conversations ouvertes à la fermeture
    std::vector<std::string> resumeConversations;  // réponses coupées par « Sauvegarder et fermer » : reprises au lancement
    std::string activeTab;

    void load(const std::string& path);
    void save(const std::string& path) const;
    std::string dump() const;  // le JSON enregistré par save()
    void pushRecentCwd(const std::string& cwd);
    void pushPromptHistory(const std::string& text);
};

}  // namespace app
