// Icône de la zone de notification (barre des menus sous macOS) : réglage « Fermer la fenêtre garde ClaudeDesk actif ».
//
// Fenêtre fermée : elle est cachée, tout continue (réponses, orchestrations, tâches planifiées). À ne pas confondre avec
// l'arrière-plan de StopAgents.cpp (backgroundQuit_), qui ferme ClaudeDesk dès que les agents ont fini. Les deux
// signalent leur présence de la même façon : relancer ClaudeDesk rouvre la fenêtre au lieu d'ouvrir une seconde
// instance sur les mêmes données.
#include <SDL3/SDL.h>

#include "app/App.h"
#include "ui/AppIconData.h"
#include "util/Strings.h"

namespace app {

namespace {
// Les clics arrivent pendant la lecture des événements : on note seulement, tickTray agit ensuite.
void SDLCALL noteClick(void* flag, SDL_TrayEntry*) { *static_cast<bool*>(flag) = true; }
}  // namespace

void App::createTray() {
    SDL_IOStream* io = SDL_IOFromConstMem(ui::kAppIconPng, ui::kAppIconPngSize);
    SDL_Surface* icon = io ? SDL_LoadPNG_IO(io, true) : nullptr;
    tray_ = SDL_CreateTray(icon, "ClaudeDesk");
    if (icon) SDL_DestroySurface(icon);
    if (!tray_) return;
    SDL_TrayMenu* menu = SDL_CreateTrayMenu(tray_);
    if (!menu) return destroyTray();
    trayState_ = SDL_InsertTrayEntryAt(menu, -1, "Rien en cours", SDL_TRAYENTRY_BUTTON | SDL_TRAYENTRY_DISABLED);
    SDL_InsertTrayEntryAt(menu, -1, nullptr, 0);
    if (SDL_TrayEntry* e = SDL_InsertTrayEntryAt(menu, -1, "Ouvrir ClaudeDesk", SDL_TRAYENTRY_BUTTON))
        SDL_SetTrayEntryCallback(e, noteClick, &trayOpen_);
    if (SDL_TrayEntry* e = SDL_InsertTrayEntryAt(menu, -1, "Quitter", SDL_TRAYENTRY_BUTTON))
        SDL_SetTrayEntryCallback(e, noteClick, &trayQuit_);
}

void App::destroyTray() {
    if (tray_) SDL_DestroyTray(tray_);
    tray_ = nullptr;
    trayState_ = nullptr;
    trayText_.clear();
}

// Croix de la fenêtre. « Quitter » (menu, Alt+F4 du menu, icône) passe toujours par requestQuit.
void App::closeWindow() {
    if (!settings_.closeToTray || !tray_ || backgroundQuit_ || !optScreenshot_.empty()) return requestQuit();
    trayHidden_ = true;
    trayRequests_ = trayRequestCount();
    saveAll();
    settings_.save(settingsPath_);
    saveOrchestrations();
    if (dash_) SDL_HideWindow(dash_->window);
    SDL_HideWindow(window_);
    lastBackgroundBeat_ = -1e9;
}

void App::showFromTray(bool quietly) {
    if (!trayHidden_) {
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
        return;
    }
    trayHidden_ = false;
    clearPresence();
    if (quietly) {
        // Une demande attend : la fenêtre revient dans la barre des tâches, sans passer devant ce que vous faites.
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        SDL_MinimizeWindow(window_);
        SDL_ShowWindow(window_);
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "1");
        SDL_FlashWindow(window_, SDL_FLASH_UNTIL_FOCUSED);
    } else {
        SDL_ShowWindow(window_);
        SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
    }
    if (dash_) SDL_ShowWindow(dash_->window);
}

int App::trayRequestCount() {
    std::vector<DashRequest> requests;
    std::vector<DashWork> works;
    dashCollect(requests, works);
    return (int)requests.size();
}

void App::tickTray() {
    if (settings_.closeToTray != (tray_ != nullptr) && !trayFailed_ && optScreenshot_.empty()) {
        if (settings_.closeToTray) {
            createTray();
            if (!tray_) {
                trayFailed_ = true;  // Linux sans zone de notification : la croix ferme comme avant
                toast("Ce système n'a pas de zone de notification : fermer la fenêtre quittera ClaudeDesk.", true);
            }
        } else {
            if (trayHidden_) showFromTray();
            destroyTray();
        }
    }
    if (!tray_) return;
    if (std::exchange(trayOpen_, false)) showFromTray();
    if (std::exchange(trayQuit_, false)) {
        if (workSummary().any()) showFromTray();  // la fenêtre pose la question (agents au travail)
        requestQuit();
        return;
    }
    if (now_ - trayAt_ >= 1.0) {
        trayAt_ = now_;
        const WorkSummary w = workSummary();
        const int working = w.orchTasks + w.convs + (w.brainBusy && !w.orchTasks ? 1 : 0), asks = trayRequestCount();
        std::string text = working == 0  ? "Rien en cours"
                           : working == 1 ? "1 travail en cours"
                                          : std::to_string(working) + " travaux en cours";
        if (asks) text = (asks == 1 ? "1 demande vous attend" : std::to_string(asks) + " demandes vous attendent");
        if (text != trayText_) {
            trayText_ = text;
            if (trayState_) SDL_SetTrayEntryLabel(trayState_, text.c_str());
            SDL_SetTrayTooltip(tray_, ("ClaudeDesk — " + text).c_str());
        }
        if (trayHidden_ && asks > trayRequests_) return showFromTray(true);
        trayRequests_ = asks;
    }
    if (trayHidden_ && beatPresence()) showFromTray();
}

}  // namespace app
