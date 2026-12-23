#pragma once
// Orchestrations enregistrées, pour le tableau de bord : seuls les champs affichés sont extraits, sans construire de
// moteur, hors du fil d'affichage, et un fichier n'est relu que si sa date ou sa taille a changé.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Orchestrator.h"

// Orchestration lue sur disque : de quoi l'afficher sans la charger.
struct DashSaved {
    std::string path, name, state;
    int cycle = 0, maxCycles = 0, done = 0, failed = 0;
    bool waiting = false;
};

namespace app {

struct DashRecord {
    claude::OrchState state = claude::OrchState::Idle;
    int cycle = 0, maxCycles = 0;
    std::vector<int64_t> done, failed;  // dates des tâches finies et des échecs inscrits au journal
};

// Même résultat que Orchestrator::fromJson pour ces champs. Lève une exception si un champ a un type inattendu.
DashRecord dashRecord(const nlohmann::json& saved);
DashRecord dashRecord(const claude::Orchestrator& engine);  // orchestration déjà en mémoire
DashSaved dashSaved(const DashRecord& record, int64_t since);  // sans le chemin ni le nom

class DashSavedStore {
public:
    // La fermeture n'attend au plus que la fin du fichier en cours.
    ~DashSavedStore() { cancel_ = true; }
    // Lance en tâche de fond la lecture des fichiers nouveaux ou modifiés ; les valeurs connues restent disponibles.
    void refresh(const std::vector<std::filesystem::path>& files);
    // Range une lecture terminée (`wait` : l'attendre). Vrai si les valeurs ont changé.
    bool poll(bool wait = false);
    bool busy() const { return job_.valid(); }
    // nullptr : fichier absent, illisible ou pas encore lu.
    const DashRecord* find(const std::filesystem::path& file) const;
    int reads() const { return reads_; }  // fichiers lus depuis le début

private:
    struct Stamp {
        std::filesystem::file_time_type time{};
        std::uintmax_t size = 0;
        bool operator==(const Stamp&) const = default;
    };
    struct Entry {
        Stamp stamp;
        std::optional<DashRecord> record;
    };
    using Entries = std::vector<std::pair<std::filesystem::path, Entry>>;

    std::map<std::filesystem::path, Entry> entries_;
    std::vector<std::filesystem::path> pending_;  // demandés pendant une lecture
    std::atomic<bool> cancel_ = false;
    int reads_ = 0;
    std::future<Entries> job_;  // dernier membre : détruit (donc attendu) avant ce qu'il utilise
};

}  // namespace app
