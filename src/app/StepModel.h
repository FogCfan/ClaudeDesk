#pragma once
// Interface « une chose à la fois » : pile d'écrans et règles du clavier, sans ImGui (testées).
#include <string>
#include <vector>

#include "app/DashModel.h"

namespace app {

enum class StepScreen { Home, Project, Write, Read, Options, Model, Help, Answer, Reply, GiveProject, GiveGoal, GiveRecap, GiveDone,
                        Results, Settings };

struct StepState {
    bool on = false;           // mode simplifié : interface remplacée par les écrans à une chose
    bool away = false;         // page complète ouverte depuis l'accueil : Échap ramène
    bool focus = true;         // poser le focus à la prochaine image
    bool popup = false;        // page complète : une fenêtre surgissante était ouverte à l'image précédente
    bool returned = false;     // Échap vient de ramener de la page complète : ne pas reculer une seconde fois
    bool adopt = false;        // reprendre la conversation déjà active (--panel)
    int page = 0;              // page des listes de plus de 9 choix
    std::string conv;          // conversation de la discussion en cours
    std::vector<StepScreen> stack{StepScreen::Home};
    float height = 0;          // hauteur du dernier écran dessiné (marge haute)
    bool scrollTop = true;     // nouvel écran ou nouvelle demande : revenir en haut
    bool overflow = false;     // l'écran dépasse : le pied annonce le défilement
    // Mesures de l'image précédente : pied d'écran, et notification placée juste au-dessus (place réservée).
    float footerH = 40, footerTop = 0, width = 0, toastH = 0;

    // Répondre : demande voulue (« Plus tard » désigne la suivante), demande montrée, rang de la question, réponse tapée ; frappes ignorées jusqu'à `armedAt`.
    std::string request, shown, reply;
    int question = 0;
    bool detail = false;
    double armedAt = 0;

    // Confier : projet (chemin), objectif, contrôles du récapitulatif relus chaque seconde.
    std::string project, goal, block, error;
    double checkedAt = -1;
    DelegatePreview preview;

    StepScreen screen() const { return stack.back(); }
    void changed() { page = 0, focus = true, scrollTop = true; }
    void push(StepScreen s) { stack.push_back(s), changed(); }
    void replace(StepScreen s) { stack.back() = s, changed(); }
    void back() {
        if (stack.size() > 1) stack.pop_back();
        changed();
    }
    // La demande `key` va être dessinée. Si ce n'était pas la demande montrée : saisie vidée, focus reposé, frappes
    // ignorées jusqu'à `until`.
    void show(const std::string& key, double until) {
        request = key;
        if (shown == key) return;
        shown = key, question = 0, reply.clear(), detail = false, focus = true, scrollTop = true, armedAt = until;
    }
};

// Jamais plus de 9 choix : au-delà, 8 par page et le 9 passe à la suite.
inline int stepPageCount(int total) { return total <= 9 ? 1 : (total + 7) / 8; }
inline int stepPageFirst(int total, int page) { return total <= 9 ? 0 : (page % stepPageCount(total)) * 8; }
inline int stepPageSize(int total, int page) {
    if (total <= 9) return total;
    const int left = total - stepPageFirst(total, page);
    return left < 8 ? left : 8;
}

// Demande à montrer : celle en cours tant qu'elle attend, sinon la première.
inline int stepRequestIndex(const std::vector<std::string>& keys, const std::string& current) {
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == current) return (int)i;
    return 0;
}

// Place restante quand les choix tiennent sur une ligne ; négative : l'un sous l'autre.
inline float stepRowSpare(const std::vector<float>& widths, float avail, float gap) {
    float used = widths.empty() ? 0 : gap * (widths.size() - 1);
    for (float w : widths) used += w;
    return avail - used;
}

// Marge au-dessus d'un écran : vers le tiers supérieur, sans jamais pousser le contenu hors de vue.
inline float stepTopMargin(float avail, float content) {
    const float free = avail - content;
    if (free <= 0) return 0;
    const float wanted = avail * 0.18f;
    return wanted < free * 0.5f ? wanted : free * 0.5f;
}

// Quel chiffre agit, et quand : le numéro du choix à activer, ou 0 si la frappe ne doit rien déclencher.
// `numbers` : les numéros affichés (un choix masqué laisse son numéro libre).
inline int stepDigit(int digit, bool typing, bool modifier, bool popup, const std::vector<int>& numbers) {
    if (digit < 1 || digit > 9 || typing || modifier || popup) return 0;
    for (int n : numbers)
        if (n == digit) return n;
    return 0;
}

}  // namespace app
