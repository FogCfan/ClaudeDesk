// Éditeur de message : texte multi-ligne avec les raccourcis habituels
// (Ctrl+C/V/X/Z/Y/A, Ctrl+flèches, Maj+sélection, souris, double-clic…),
// barre rapide (modèle, effort, mode, pièces jointes) et autocomplétion « / ».
#include <algorithm>
#include <cstdio>
#include <set>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/ClipboardImage.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Strings.h"

namespace app {

namespace {

int editorCallback(ImGuiInputTextCallbackData* data) {
    auto* oc = static_cast<OpenConversation*>(data->UserData);
    if (oc->hasReplace) {
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, oc->replaceDraft.c_str());
        oc->hasReplace = false;
        oc->cursorToEnd = true;
    }
    if (oc->cursorToEnd) {
        data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
        oc->cursorToEnd = false;
    }
    return 0;
}

struct SlashItem {
    std::string name, description;
};

std::vector<SlashItem> slashCandidates(const claude::ClaudeSession& s, const std::string& prefix) {
    static const std::vector<SlashItem> builtins = {
        {"compact", "Résume l'historique pour libérer du contexte"},
        {"context", "Affiche l'occupation de la fenêtre de contexte"},
        {"cost", "Coût et durée de la session"},
        {"init", "Crée un CLAUDE.md décrivant le projet"},
        {"review", "Revue de code des changements"},
        {"security-review", "Revue de sécurité des changements"},
    };
    std::vector<SlashItem> all = builtins;
    for (auto& c : s.commands) {
        bool dup = false;
        for (auto& b : all)
            if (b.name == c.name) dup = true;
        if (!dup) all.push_back({c.name, c.description});
    }
    std::vector<SlashItem> out;
    std::string p = util::toLower(prefix);
    for (auto& c : all)
        if (util::startsWith(util::toLower(c.name), p)) out.push_back(c);
    for (auto& c : all)  // puis les correspondances au milieu du nom
        if (!util::startsWith(util::toLower(c.name), p) && util::containsInsensitive(c.name, p)) out.push_back(c);
    return out;
}

}  // namespace

// Barre sous le fil : modèle, effort, mode, joindre, mémoire (puces plates qui passent à la ligne au besoin),
// contexte à droite. Sa hauteur est mesurée (oc.quickBarHeight) pour réserver la bonne place sous le fil.
void App::drawQuickBar(OpenConversation& oc) {
    auto& s = *oc.session;
    const auto& pal = ui::palette();
    const float y0 = ImGui::GetCursorPosY();
    bool first = true;
    auto next = [&](const char* label) {
        if (!first) ui::sameLineIfFits(ui::buttonWidth(label));
        first = false;
    };

    const float ctx = s.stats.contextWindow > 0 ? (float)s.stats.contextTokens / (float)s.stats.contextWindow : 0.0f;
    first = false;
    drawSettingsChip(&oc, nullptr, false);
    if (optPanel_ == "puce" && ImGui::GetFrameCount() == 30)  // capture de test
        ImGui::OpenPopup("##qsettingspop");
    // Anneau de contexte à côté de la puce, seulement quand il commence à compter
    if (ctx >= 0.6f) {
        const float lh = ImGui::GetTextLineHeight();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::BeginGroup();
        ui::miniRing(ctx, lh * 0.85f, "##ctxring");
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextColored(ctx > 0.7f ? pal.warn : pal.dim, "%d %%", (int)(ctx * 100 + 0.5f));
        ImGui::EndGroup();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Fenêtre de contexte : %s / %s jetons.\nTapez /compact pour la résumer.",
                              util::humanTokens(s.stats.contextTokens).c_str(),
                              util::humanTokens(s.stats.contextWindow).c_str());
    }
    // Joindre
    next("+ Joindre");
    if (ui::chip("+ Joindre", &pal.dim)) {
        std::string id = s.localId;
        openFileDialog([this, id](const std::vector<std::string>& files) {
            for (auto& o : open_)
                if (o->session->localId == id)
                    for (auto& f : files) attachFile(*o, f);
        });
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", util::shortcutText("Joindre des images ou des fichiers (glisser-déposer marche aussi)\nCtrl+V : coller une capture d'écran").c_str());
    // Mémoire du projet : bascule
    {
        const char* label = oc.injectContext ? "✓ Mémoire###qmem" : "Mémoire###qmem";
        next(label);
        if (ui::chip(label, oc.injectContext ? &pal.accent : &pal.dim)) oc.injectContext = !oc.injectContext;
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted("Mémoire du projet : notes, synthèses et résumés du dossier donnés à Claude au début\n"
                                   "de la conversation. Clic : activer / désactiver.");
            if (s.processRunning() || !s.claudeSessionId.empty())
                ImGui::TextColored(pal.warn, "Session déjà démarrée : s'appliquera à une nouvelle session.");
            ImGui::EndTooltip();
        }
    }
    // Pièces jointes
    if (!oc.attachments.empty()) {
        const float th = ImGui::GetFrameHeight() * 1.6f;  // hauteur des vignettes
        for (size_t i = 0; i < oc.attachments.size(); ++i) {
            ImGui::PushID((int)i);
            const auto& a = oc.attachments[i];
            const AttachThumb* t = attachmentThumb(a);
            float tw = t ? th * (float)t->w / (float)std::max(1, t->h) : 0.0f;
            tw = std::min(tw, th * 2.5f);
            float itemW = t ? tw : ImGui::CalcTextSize(a.name.c_str()).x + ImGui::GetFontSize();
            if (i > 0) ui::sameLineIfFits(itemW + ImGui::GetFontSize() * 1.5f);
            if (t) {
                ImGui::BeginGroup();
                ImGui::Image((ImTextureID)(intptr_t)t->tex, ImVec2(tw, th));
                ImGui::EndGroup();
                if (ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    float big = ImGui::GetFontSize() * 24;
                    float k = std::min(1.0f, big / (float)std::max(t->w, t->h));
                    ImGui::Image((ImTextureID)(intptr_t)t->tex, ImVec2(t->w * k, t->h * k));
                    ImGui::TextDisabled("%s · %d × %d", a.name.c_str(), t->w, t->h);
                    ImGui::EndTooltip();
                }
            } else {
                ui::badge(a.name.c_str(), pal.link);
            }
            ImGui::SameLine(0, 2);
            if (ImGui::SmallButton("×")) {
                oc.attachments.erase(oc.attachments.begin() + i);
                ImGui::PopID();
                break;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Retirer cette pièce jointe");
            ImGui::PopID();
        }
    }
    oc.quickBarHeight = ImGui::GetCursorPosY() - y0;
}

void App::scriptTextSelection() {
    if ((optPanel_ != "selection" && optPanel_ != "orchestrator:termine:selection") || scriptSelBox_.z <= scriptSelBox_.x) return;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigInputTrickleEventQueue = false;
    const ImVec4 b = scriptSelBox_;
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    // Du milieu de la première ligne (« mesurée ») jusqu'au milieu de la liste.
    ImVec2 from(b.x + (b.z - b.x) * 0.22f, b.y + lh * 0.5f);
    ImVec2 to(b.x + (b.z - b.x) * 0.30f, b.y + lh * 3.6f);
    double t0 = optAfter_ - 2.5, t = now_;
    if (t < t0) return;
    static int phase = 0;
    if (t < t0 + 0.4) {
        io.AddMousePosEvent(from.x, from.y);
    } else if (t < t0 + 0.8) {
        io.AddMousePosEvent(from.x, from.y);
        if (phase == 0) io.AddMouseButtonEvent(0, true), phase = 1;
    } else if (t < t0 + 1.6) {
        float k = (float)std::min(1.0, (t - t0 - 0.8) / 0.6);
        io.AddMousePosEvent(from.x + (to.x - from.x) * k, from.y + (to.y - from.y) * k);
    } else if (t < t0 + 1.9) {
        io.AddMousePosEvent(to.x, to.y);
        if (phase == 1) io.AddMouseButtonEvent(0, false), phase = 2;
    } else {
        io.AddMousePosEvent(to.x, to.y);
        if (phase == 2) {
            io.AddMouseButtonEvent(1, true);
            phase = 3;
        } else if (phase == 3) {
            io.AddMouseButtonEvent(1, false);
            phase = 4;
            if (!ui::scopeSelection().empty()) std::fprintf(stderr, "SELECTION=[%s]\n", ui::scopeSelection().c_str());
            for (auto& oc : open_)
                if (oc->textSel.active()) std::fprintf(stderr, "SELECTION=[%s]\n", oc->textSel.text.c_str());
        }
    }
}

bool App::pasteClipboardImage(OpenConversation& oc) {
    if (!ui::clipboardHasImage()) return false;
    ui::ClipboardImage img;
    std::string err;
    constexpr size_t kMax = 5 * 1024 * 1024;  // limite des images de l'API, en octets décodés
    if (!ui::readClipboardImage(img, kMax * 3 / 4, err)) {  // base64 : +33 %
        toast("Capture non jointe : " + (err.empty() ? std::string("presse-papiers illisible") : err) + ".", true);
        return false;
    }
    // Nom lisible et unique dans le brouillon : « Capture 21-14-05.png », « Capture 21-14-05 (2).png »…
    int64_t t = util::nowUnix();
    int m = util::localMinuteOfDay(t);
    char hms[16];
    std::snprintf(hms, sizeof hms, "%02d-%02d-%02d", m / 60, m % 60, (int)(t % 60));
    std::string base = std::string("Capture ") + hms;
    std::string name = base + ".png";
    for (int n = 2; std::any_of(oc.attachments.begin(), oc.attachments.end(), [&](auto& a) { return a.name == name; }); ++n)
        name = base + " (" + std::to_string(n) + ").png";
    oc.attachments.push_back({"image/png", util::base64Encode(img.png), name});
    std::string dims = std::to_string(img.width) + " × " + std::to_string(img.height);
    if (img.width != img.srcWidth)
        dims += " (réduite depuis " + std::to_string(img.srcWidth) + " × " + std::to_string(img.srcHeight) + ")";
    toast("Capture jointe : " + dims + ".");
    return true;
}

const App::AttachThumb* App::attachmentThumb(const claude::ImageAttachment& a) {
    if (a.mediaType != "image/png" || !renderer_ || ImGui::GetCurrentContext() != mainCtx_) return nullptr;
    std::string key = a.name + "|" + std::to_string(a.base64.size()) + "|" + a.base64.substr(0, 64) +
                      a.base64.substr(a.base64.size() > 64 ? a.base64.size() - 64 : 0);
    auto it = thumbs_.find(key);
    if (it == thumbs_.end()) {
        AttachThumb t;
        SDL_Surface* s = ui::decodePng(util::base64Decode(a.base64));
        if (s) {
            t.tex = SDL_CreateTextureFromSurface(renderer_, s);
            t.w = s->w;
            t.h = s->h;
            SDL_DestroySurface(s);
        }
        t.failed = !t.tex;
        it = thumbs_.emplace(key, t).first;
    }
    return it->second.failed ? nullptr : &it->second;
}

void App::sweepThumbs(bool all) {
    if (thumbs_.empty()) return;
    if (!all && now_ - thumbsSwept_ < 5.0) return;
    thumbsSwept_ = now_;
    std::set<std::string> used;
    if (!all)
        for (auto& oc : open_)
            for (auto& a : oc->attachments)
                used.insert(a.name + "|" + std::to_string(a.base64.size()));
    for (auto it = thumbs_.begin(); it != thumbs_.end();) {
        std::string prefix = it->first.substr(0, it->first.find('|', it->first.find('|') + 1));
        if (all || !used.count(prefix)) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            it = thumbs_.erase(it);
        } else {
            ++it;
        }
    }
}

void App::drawSlashPopup(OpenConversation& oc, const std::string& prefix) {
    auto items = slashCandidates(*oc.session, prefix);
    if (items.empty()) return;
    int n = std::min((int)items.size(), 8);
    oc.slashSelection = std::clamp(oc.slashSelection, 0, (int)items.size() - 1);

    // Navigation clavier : on prend la main sur ces touches avant l'éditeur.
    ImGuiID owner = ImGui::GetID("##slashpopup");
    for (ImGuiKey k : {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter})
        ImGui::SetKeyOwner(k, owner);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_Repeat, owner))
        oc.slashSelection = (oc.slashSelection + 1) % (int)items.size();
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_Repeat, owner))
        oc.slashSelection = (oc.slashSelection + (int)items.size() - 1) % (int)items.size();
    bool accept = ImGui::IsKeyPressed(ImGuiKey_Tab, 0, owner) || ImGui::IsKeyPressed(ImGuiKey_Enter, 0, owner) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, 0, owner);

    // Fenêtre flottante juste au-dessus de l'éditeur
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float h = n * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y * 2;
    ImGui::SetNextWindowPos(ImVec2(pos.x, pos.y - h - 4));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 34, h));
    ImGui::Begin("##slash", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_Tooltip);
    int first = std::clamp(oc.slashSelection - n + 1, 0, std::max(0, (int)items.size() - n));
    for (int i = first; i < first + n && i < (int)items.size(); ++i) {
        bool sel = i == oc.slashSelection;
        if (ImGui::Selectable(("/" + items[i].name).c_str(), sel, 0, ImVec2(ImGui::GetFontSize() * 11, 0))) {
            oc.slashSelection = i;
            accept = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", util::truncateUtf8(items[i].description, 70).c_str());
    }
    ImGui::End();
    if (accept) {
        oc.draft = "/" + items[oc.slashSelection].name + " ";
        oc.replaceDraft = oc.draft;
        oc.hasReplace = true;
        oc.focusEditor = true;
        oc.slashSelection = 0;
    }
}

// Une seule puce pour modèle, réflexion et mode : fermée, elle nomme tout ce qui n'est pas au défaut.
void App::drawSettingsChip(OpenConversation* oc, NextChoices* next, bool beside) {
    const auto& pal = ui::palette();
    claude::ClaudeSession* s = oc ? oc->session.get() : nullptr;
    claude::SessionConfig cfg = s ? s->config : settings_.defaultConfig;
    if (!s) next->applyTo(cfg);
    const std::string model = cfg.model.empty() ? "par défaut" : claude::modelDisplayName(cfg.model);
    std::string effort = "auto";
    for (auto& c : claude::effortChoices())
        if (c.value == cfg.effort && !cfg.effort.empty()) effort = util::toLower(c.label);
    std::string mode = cfg.permissionMode;
    for (auto& c : claude::permissionModeChoices())
        if (c.value == cfg.permissionMode) mode = c.label;
    const bool danger = cfg.permissionMode == "bypassPermissions";
    const bool usable = modelUsable(cfg.model);
    const bool accounts = s && !hub_.book().accounts.empty();
    std::string label = settingsChipLabel(cfg);
    if (accounts && sessionAccountLabel(*s) != "Claude") label += " · " + sessionAccountLabel(*s);
    // Trop longue pour la place restante : à la ligne, puis raccourcie (le détail reste dans l'infobulle)
    if (beside) ui::sameLineIfFits(std::min(ui::buttonWidth((label + "  ▾").c_str()), ImGui::GetFontSize() * 14));
    const std::string shown = ui::fitText(label, ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 3);
    if (ui::chip((shown + "  ▾###qsettings").c_str(), danger ? &pal.err : !usable ? &pal.warn : nullptr))
        ImGui::OpenPopup("##qsettingspop");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\nModèle, niveau de réflexion et mode d'autorisation%s", label.c_str(),
                          usable ? "" : "\nCe modèle n'est pas inclus dans votre abonnement");
    if (ImGui::BeginPopup("##qsettingspop")) {
        if (ImGui::BeginMenu(("Modèle : " + model + "###qmodel").c_str())) {
            std::string chosen;
            if (drawModelPickerItems(s, cfg.model, chosen)) {
                if (s) s->setModel(chosen);
                else next->model = chosen;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(("Réflexion : " + effort + "###qeffort").c_str())) {
            for (auto& c : claude::effortChoices()) {
                if (ImGui::Selectable(c.label, c.value == cfg.effort)) {
                    if (s) {
                        claude::SessionConfig changed = cfg;
                        changed.effort = c.value;
                        s->applyConfig(changed);
                    } else next->effort = c.value;
                }
                ImGui::SameLine();
                ImGui::TextDisabled("%s", c.help);
            }
            if (s) ImGui::TextDisabled("Le changer relance la session (historique conservé).");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(("Mode : " + util::toLower(mode) + "###qmode").c_str())) {
            for (auto& c : claude::permissionModeChoices()) {
                const bool bad = std::string(c.value) == "bypassPermissions";
                if (bad) ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
                if (ImGui::Selectable(c.label, c.value == cfg.permissionMode)) {
                    if (bad && settings_.confirmBypass) pendingBypass_ = s ? s->localId : "+";
                    else if (s) s->setPermissionMode(c.value);
                    else next->mode = c.value;
                }
                if (bad) ImGui::PopStyleColor();
                ImGui::SameLine();
                ImGui::TextDisabled("%s", c.help);
            }
            ImGui::EndMenu();
        }
        if (accounts) drawAccountMenu(*oc);
        if (s && s->stats.contextWindow > 0) {
            ImGui::Separator();
            ImGui::TextDisabled("Contexte : %d %% (%s / %s jetons)",
                                (int)(100.0 * s->stats.contextTokens / s->stats.contextWindow + 0.5),
                                util::humanTokens(s->stats.contextTokens).c_str(),
                                util::humanTokens(s->stats.contextWindow).c_str());
        }
        if (!s && next->any()) {
            ImGui::Separator();
            if (ImGui::Selectable("Revenir aux réglages par défaut")) *next = {};
        }
        ImGui::EndPopup();
    }
    drawBypassConfirm(oc, next);
}

void App::drawBypassConfirm(OpenConversation* oc, NextChoices* next) {
    const auto& pal = ui::palette();
    if (pendingBypass_ == (oc ? oc->session->localId : "+")) {
        ImGui::OpenPopup("Confirmer le mode « Tout autoriser »");
        pendingBypass_.clear();
    }
    if (ImGui::BeginPopupModal("Confirmer le mode « Tout autoriser »", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(pal.err, "Claude pourra exécuter n'importe quelle commande et modifier n'importe quel fichier");
        ImGui::TextColored(pal.err, "sans vous demander. À réserver aux environnements jetables.");
        if (ImGui::Button("Activer quand même")) {
            if (oc) oc->session->setPermissionMode("bypassPermissions");
            else next->mode = "bypassPermissions";
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Annuler")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::drawPromptEditor(OpenConversation& oc) {
    auto& s = *oc.session;
    const auto& pal = ui::palette();
    ImVec2 zoneMin = ImGui::GetCursorScreenPos();
    drawQuickBar(oc);

    // Autocomplétion des commandes « / » (premier mot, sans espace)
    bool slash = !oc.draft.empty() && oc.draft[0] == '/' && oc.draft.find_first_of(" \n") == std::string::npos;
    if (slash) drawSlashPopup(oc, oc.draft.substr(1));

    // Historique des messages : Ctrl+Haut / Ctrl+Bas
    bool editorFocused = oc.focusEditor;
    auto& hist = settings_.promptHistory;
    ImGuiID editorId = ImGui::GetID("##editor");
    if (ImGui::GetActiveID() == editorId && !hist.empty()) {
        int dir = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && ImGui::GetIO().KeyCtrl) dir = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && ImGui::GetIO().KeyCtrl) dir = 1;
        if (dir) {
            int idx = oc.historyIndex < 0 ? (int)hist.size() : oc.historyIndex;
            idx = std::clamp(idx + dir, 0, (int)hist.size());
            oc.historyIndex = idx;
            oc.replaceDraft = idx < (int)hist.size() ? hist[idx] : "";
            oc.draft = oc.replaceDraft;
            oc.hasReplace = true;
        }
    }

    // Ctrl+V d'une image (capture d'écran…) : jointe au message. Du texte dans le presse-papiers passe avant (collage
    // normal de l'éditeur). Actif dès que la conversation a le focus, pas seulement l'éditeur.
    {
        ImGuiIO& io = ImGui::GetIO();
        bool pasteKey = (io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_V, false)) ||
                        (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Insert, false));
        if (pasteKey && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !SDL_HasClipboardText() &&
            pasteClipboardImage(oc))
            oc.focusEditor = true;
    }

    // Boutons Envoyer / Arrêter compacts (icônes) à droite de l'éditeur
    const float btn = ImGui::GetFrameHeight() * 1.45f;
    const float micW = ui::dictationAvailable() ? ImGui::GetFrameHeight() * 1.15f : 0.0f;  // micro, entre l'éditeur et Envoyer
    const float micGap = micW > 0 ? 4.0f : 0.0f;
    ImVec2 size(ImGui::GetContentRegionAvail().x - btn - micW - micGap - ImGui::GetStyle().ItemSpacing.x,
                std::max(ImGui::GetFrameHeight() * 2, ImGui::GetContentRegionAvail().y - 4));
    const float editorTop = ImGui::GetCursorPosY();
    if (oc.focusEditor) {
        ImGui::SetKeyboardFocusHere();
        oc.focusEditor = false;
        oc.cursorToEnd = true;
    }
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_EnterReturnsTrue |
                                ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_AllowTabInput;
    if (settings_.enterSends) flags |= ImGuiInputTextFlags_CtrlEnterForNewLine;
    ImGui::PushFont(fontUi, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    bool submitted = ImGui::InputTextMultiline("##editor", &oc.draft, size, flags, editorCallback, &oc);
    bool editorActive = ImGui::IsItemActive();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    if (!editorActive) oc.hasReplace = false;  // le texte inactif est relu depuis oc.draft
    (void)editorFocused;

    // Texte d'aide quand l'éditeur est vide
    if (oc.draft.empty()) {
        ImVec2 p = ImGui::GetItemRectMin();
        ImGuiStyle& st = ImGui::GetStyle();
        std::string hint = settings_.enterSends
                               ? "Écrivez à Claude…   Entrée : envoyer · Maj+Entrée : nouvelle ligne · / : commandes"
                               : util::shortcutText("Écrivez à Claude…   Ctrl+Entrée : envoyer · / : commandes");
        // Étroit : seulement l'invitation (les raccourcis sont dans l'infobulle des boutons et l'aide F1)
        if (ImGui::CalcTextSize(hint.c_str()).x > ImGui::GetItemRectSize().x - st.FramePadding.x * 2) hint = "Écrivez à Claude…";
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + st.FramePadding.x, p.y + st.FramePadding.y), ui::col(pal.dim), hint.c_str());
    }
    if (submitted && !slash) sendDraft(oc);
    else if (submitted) oc.focusEditor = true;

    if (micW > 0) {
        ImGui::SameLine(0, micGap);
        ImGui::SetCursorPosY(editorTop + size.y - btn);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##dicter", ImVec2(micW, btn))) oc.focusEditor = true, ui::requestDictation();
        const bool hov = ImGui::IsItemHovered();
        if (hov) {
            ImGui::SetTooltip("%s", ui::dictationHelp().c_str());
            ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + micW, p.y + btn), ImGui::GetColorU32(ImGuiCol_FrameBgHovered),
                                                      ImGui::GetStyle().FrameRounding + 2);
        }
        const float is = btn * 0.48f;
        ui::drawIcon(ImGui::GetWindowDrawList(), ui::Icon::Mic, ImVec2(p.x + (micW - is) * 0.5f, p.y + (btn - is) * 0.5f), is,
                     ui::col(hov ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : pal.dim));
    }

    ImGui::SameLine(0, micW > 0 ? micGap : -1.0f);
    ImGui::BeginGroup();
    {
        bool busy = s.state == claude::SessionState::Busy;
        bool canSend = !(oc.draft.empty() && oc.attachments.empty());
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // Bouton carré à icône : fond orange s'il est actif, discret sinon
        auto iconButton = [&](const char* id, ui::Icon icon, bool primary, bool enabled) -> bool {
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::BeginDisabled(!enabled);
            bool clicked = ImGui::InvisibleButton(id, ImVec2(btn, btn));
            bool hov = ImGui::IsItemHovered();
            ImGui::EndDisabled();
            ImVec4 bg = primary && enabled ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
            if (hov && enabled) bg = primary ? ImVec4(std::min(1.0f, bg.x * 1.12f), std::min(1.0f, bg.y * 1.12f), std::min(1.0f, bg.z * 1.12f), 1)
                                             : ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered);
            dl->AddRectFilled(p, ImVec2(p.x + btn, p.y + btn), ui::col(bg), ImGui::GetStyle().FrameRounding + 2);
            float is = btn * 0.46f;
            ImU32 ic = primary && enabled ? ui::col(ImVec4(1, 1, 1, 1)) : ui::col(enabled ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : pal.dim);
            ui::drawIcon(dl, icon, ImVec2(p.x + (btn - is) * 0.5f, p.y + (btn - is) * 0.5f), is, ic);
            return clicked && enabled;
        };
        // Alignés en bas de l'éditeur : Arrêter (pendant un tour) au-dessus d'Envoyer
        float yBottom = editorTop + size.y - btn;
        if (busy) {
            ImGui::SetCursorPosY(std::max(editorTop, yBottom - btn - ImGui::GetStyle().ItemSpacing.y));
            if (iconButton("##stop", ui::Icon::Stop, false, true)) s.interrupt();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Interrompre le tour en cours (Échap)");
        }
        ImGui::SetCursorPosY(yBottom);
        if (iconButton("##send", ui::Icon::Send, true, canSend)) sendDraft(oc);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(busy ? "Envoyer (le message attendra la fin du tour)" : "Envoyer");
    }
    ImGui::EndGroup();
    ImVec2 zoneMax = ImGui::GetItemRectMax();
    editorRect_[0] = zoneMin.x;
    editorRect_[1] = zoneMin.y;
    editorRect_[2] = zoneMax.x;
    editorRect_[3] = zoneMax.y;
    editorRectFrame_ = ImGui::GetFrameCount();
}

}  // namespace app
