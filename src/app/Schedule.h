#pragma once
// Tâches planifiées : un message envoyé à Claude dans une conversation neuve, à l'heure dite. Sans interface (dessin et
// lancement : ui/SchedulePanel.cpp). Elles partent seulement quand ClaudeDesk tourne, fenêtre fermée ou non.
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace app {

enum class Repeat { Once, Daily, Weekdays, Weekly };

struct ScheduledTask {
    std::string id, title, prompt;
    std::string folder;          // dossier de l'espace de travail (UTF-8) ; vide ou disparu : dossier par défaut
    std::string model;           // vide : réglage par défaut
    std::string permissionMode;  // vide : réglage par défaut
    Repeat repeat = Repeat::Daily;
    int minute = 9 * 60;         // heure locale, en minutes depuis minuit
    int weekday = 1;             // Weekly : 0 = dimanche
    bool enabled = true;
    bool catchUp = true;         // ClaudeDesk était fermé à l'heure dite : partir dès l'ouverture
    int64_t next = 0;            // prochaine échéance
    int64_t lastRun = 0;
    std::string lastConv, note;  // dernière conversation ; ce qui retient ou a empêché la dernière échéance
    bool waiting = false;        // retenue à l'heure dite : elle n'est pas « manquée » (non enregistré)
};

// Première échéance strictement après `after` (heure locale, changements d'heure compris).
int64_t nextOccurrence(const ScheduledTask& t, int64_t after);
std::string repeatText(const ScheduledTask& t);           // « en semaine à 09:00 »
bool parseClock(const std::string& text, int* minute);    // « 9:05 », « 09h05 », « 9h »
std::string clockText(int minute);

class Schedule {
public:
    std::vector<ScheduledTask> tasks;

    void load(const std::string& path);
    bool save(const std::string& path) const;
    // Échéances arrivées. Celles manquées de plus de dix minutes, sans rattrapage, sont reportées et notées.
    std::vector<std::string> due(int64_t now);
    ScheduledTask* find(const std::string& id);
    void put(ScheduledTask t, int64_t now);                               // ajoute ou remplace ; recalcule l'échéance
    void ran(const std::string& id, const std::string& conv, int64_t now);  // partie : échéance suivante, ou fin
    void hold(const std::string& id, const std::string& why);             // retenue : reste due, même tard
    void remove(const std::string& id);
    bool dirty = false;
};

}  // namespace app
