// Facturation dans le cockpit : choix Abonnement / Clé API (barre de menu), suivi des crédits API (panneau Usage),
// plafonds de dépenses et fenêtre « Limite de dépenses API ». Logique de calcul : claude/ApiBudget.h.
#include <algorithm>
#include <cstdio>

#include <imgui.h>

#include "app/App.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {
std::string money(double usd) {
    char buf[32];
    std::snprintf(buf, sizeof buf, usd >= 100 ? "%.0f $" : "%.2f $", usd);
    std::string s = buf;
    std::replace(s.begin(), s.end(), '.', ',');
    return s;
}

std::string pct(double f) { return std::to_string((int)(f * 100 + 0.5)) + " %"; }
}  // namespace

// --- État ---------------------------------------------------------------------------------------------------------

bool App::apiBilling() const { return auth_.known && auth_.loggedIn && auth_.apiKey(); }

bool App::billingSwitchVisible() const {
    return !effectiveApiKey().empty() || authMode() == claude::AuthMode::ApiKey || apiBilling();
}

claude::ApiLimitState App::apiLimitState() const {
    return claude::evaluateApiLimits(usage_.api, settings_.apiLimits, util::nowUnix());
}

bool App::apiOverrideActive() const {
    return apiOverrideDay_ != 0 && apiOverrideDay_ == claude::startOfLocalDay(util::nowUnix());
}

void App::recordApiSpend(double usd) {
    if (!(usd > 0) || !apiBilling()) return;  // abonnement : le coût annoncé n'est qu'un équivalent, rien n'est facturé
    usage_.api.add(util::nowUnix(), usd);
    usage_.dirty = true;
    claude::ApiLimitState st = apiLimitState();
    const bool blocking = st.level == claude::ApiLimitLevel::Reached && settings_.apiLimits.block && !apiOverrideActive();
    if (st.level > apiLevelNotified_)
        toast(st.reason + (blocking ? " — les prochains envois demanderont confirmation." : "."),
              st.level == claude::ApiLimitLevel::Reached);
    apiLevelNotified_ = st.level;
    // L'orchestrateur s'arrête avant d'envoyer de nouvelles tâches (les tours en cours se terminent).
    if (blocking && orchRuns_.pauseAll(claude::AutoPause::Api,
                                       "limite de dépenses API atteinte (" + st.reason + ") : voir le panneau Usage"))
        saveOrchestrations();
}

bool App::apiSendAllowed(OpenConversation& oc, const std::string& text, const std::vector<claude::ImageAttachment>& images,
                         bool remember) {
    if (!apiBilling() || !settings_.apiLimits.block || apiOverrideActive()) return true;
    claude::ApiLimitState st = apiLimitState();
    if (st.level != claude::ApiLimitLevel::Reached) return true;
    if (!remember) {
        // Envoi automatique (orchestrateur) : pause, et la fenêtre explique pourquoi.
        if (orchRuns_.pauseAll(claude::AutoPause::Api, "limite de dépenses API atteinte (" + st.reason + ")"))
            saveOrchestrations();
    } else {
        apiPendingConv_ = oc.session->localId;
        apiPendingText_ = text;
        apiPendingImages_ = images;
        apiPendingRemember_ = remember;
    }
    if (!showApiLimit_) focusApiLimit_ = true;
    showApiLimit_ = true;
    return false;
}

// --- Barre du cockpit : Abonnement | Clé API ----------------------------------------------------------------------

void App::drawBillingSwitch() {
    const auto& pal = ui::palette();
    const std::string inherited = claude::inheritedApiKey();
    const claude::AuthMode mode = authMode();
    // Choix affiché = facturation réellement en service quand elle est connue
    bool api = auth_.known ? auth_.apiKey()
                           : mode == claude::AuthMode::ApiKey || (mode == claude::AuthMode::Auto && !inherited.empty());
    bool checking = authCheck_ != nullptr && !auth_.known;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ImGui::GetFontSize());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, ImGui::GetStyle().ItemSpacing.y));
    auto option = [&](const char* label, bool selected, claude::AuthMode target, const char* tip) {
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? ImVec4(pal.accent.x, pal.accent.y, pal.accent.z, 0.85f)
                                                        : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? ImVec4(1, 1, 1, 1) : pal.dim);
        if (ImGui::SmallButton(label) && !selected) setAuthMode(target);
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tip);
    };
    std::string subTip = "Abonnement Claude" + (auth_.planLabel().empty() ? std::string() : " (" + auth_.planLabel() + ")") +
                         " : inclus dans le prix, avec une limite de 5 h et une limite par semaine.\n"
                         "La clé API de votre environnement est alors ignorée par ClaudeDesk.";
    std::string key = effectiveApiKey();
    std::string apiTip = "Clé API" + (key.empty() ? std::string(" (aucune enregistrée)") : " " + claude::maskApiKey(key)) +
                         " : facturation à l'usage, sans limite de 5 h.\nCrédit et limites : panneau Usage.";
    option("Abonnement", !api && !checking, claude::AuthMode::Subscription, subTip.c_str());
    ImGui::SameLine();
    option("Clé API", api && !checking, claude::AuthMode::ApiKey, apiTip.c_str());
    ImGui::PopStyleVar(2);
    if (checking) {
        ImGui::SameLine();
        ui::spinner((float)now_, pal.accent);
        ui::anim::markBusy();
    }
}

float App::billingSwitchWidth() const {
    const ImGuiStyle& st = ImGui::GetStyle();
    return ImGui::CalcTextSize("Abonnement").x + ImGui::CalcTextSize("Clé API").x + st.FramePadding.x * 4 + 2 +
           ImGui::GetFontSize() * 1.5f;  // + place du petit indicateur de vérification
}

std::string App::apiMenuText() const {
    const auto& L = usage_.api;
    return L.creditAmount > 0 ? pct(L.creditFraction()) + " de " + money(L.creditAmount)
                              : money(L.spentToday(util::nowUnix())) + " auj.";
}

// Anneau de la barre de menu en facturation API : la plus forte des parts (crédit, jour, mois).
void App::drawApiMenuRing() {
    claude::ApiLimitState st = apiLimitState();
    const auto& L = usage_.api;
    const int64_t now = util::nowUnix();
    std::string txt = apiMenuText();
    float lh = ImGui::GetTextLineHeight();
    ImGui::BeginGroup();
    // L'anneau suit le texte (part du crédit) ; sans crédit saisi, le plafond le plus proche. La couleur du texte
    // signale un plafond proche ou atteint.
    double ringF = L.creditAmount > 0 ? L.creditFraction() : st.worst;
    ui::miniRing((float)std::min(1.0, ringF), lh * 0.9f, "##mbapi");
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    if (st.level != claude::ApiLimitLevel::Ok)
        ImGui::TextColored(st.level == claude::ApiLimitLevel::Reached ? ui::palette().err : ui::palette().warn, "%s", txt.c_str());
    else
        ImGui::TextUnformatted(txt.c_str());
    ImGui::EndGroup();
    if (ImGui::IsItemHovered()) {
        std::string tip = "Clé API — aujourd'hui " + money(L.spentToday(now)) + ", ce mois " + money(L.spentThisMonth(now));
        if (L.creditAmount > 0) tip += "\nCrédit : " + money(L.creditUsed()) + " utilisés sur " + money(L.creditAmount);
        if (!st.reason.empty()) tip += "\n" + st.reason;
        tip += "\nClic : panneau Usage";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    if (ImGui::IsItemClicked()) showUsage_ = true;
}

// --- Panneau Usage : crédits API ------------------------------------------------------------------------------------

void App::drawApiCreditSection() {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const int64_t now = util::nowUnix();
    auto& L = usage_.api;
    auto& lim = settings_.apiLimits;
    claude::ApiLimitState st = apiLimitState();

    if (apiBilling()) ImGui::SeparatorText("Crédits API · en service");
    else ImGui::TextColored(pal.dim, "Rien n'est compté tant que l'abonnement est en service.");

    // Crédit : anneau « 20 % de 50 $ »
    if (L.creditAmount > 0) {
        const float d = std::clamp(ImGui::GetContentRegionAvail().x * 0.36f, fs * 5.0f, fs * 7.0f);
        const bool side = ImGui::GetContentRegionAvail().x >= d + fs * 9;
        std::string big = pct(L.creditFraction()), cap = "de " + money(L.creditAmount);
        ImGui::Spacing();
        if (!side) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - d) * 0.5f);
        ui::ringGauge((float)std::min(1.0, L.creditFraction()), d, big.c_str(), cap.c_str(), fontBold, "##ringapi");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Part du crédit saisi le %s déjà dépensée par ClaudeDesk.", util::humanWhen(L.creditSetAt).c_str());
        auto texts = [&] {
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextUnformatted("Crédit API");
            ImGui::PopFont();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(pal.dim, "%s utilisés · %s restants", money(L.creditUsed()).c_str(), money(L.creditLeft()).c_str());
            ImGui::PopTextWrapPos();
        };
        if (side) {
            ImGui::SameLine(0, fs);
            ImGui::BeginGroup();
            ImGui::Dummy(ImVec2(0, d * 0.5f - ImGui::GetTextLineHeightWithSpacing() * 1.2f));
            texts();
            ImGui::EndGroup();
        } else {
            texts();
        }
        ImGui::Spacing();
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.dim, "Indiquez le solde de votre compte API ci-dessous pour suivre la part utilisée "
                                    "(ex. 20 %% de 50 $).");
        ImGui::PopTextWrapPos();
    }

    // Jour et mois : barre si un plafond est fixé, sinon simple montant
    auto row = [&](const char* label, double spent, double cap, const char* id) {
        if (cap > 0) {
            std::string val = money(spent) + " / " + money(cap);
            ui::meterRow(label, (float)(spent / cap), val.c_str(), nullptr, fontBold, id);
        } else {
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            ImGui::TextDisabled("%s · aucune limite", money(spent).c_str());
        }
    };
    row("Aujourd'hui", L.spentToday(now), lim.daily, "##apiday");
    row("Ce mois", L.spentThisMonth(now), lim.monthly, "##apimonth");
    if (st.level != claude::ApiLimitLevel::Ok)
        ui::badge(st.reason.c_str(), st.level == claude::ApiLimitLevel::Reached ? pal.err : pal.warn);
    if (apiOverrideActive()) {
        ImGui::TextColored(pal.warn, "Limites ignorées jusqu'à minuit.");
        ImGui::SameLine();
        if (ui::chip("Les réactiver")) apiOverrideDay_ = 0;
    }

    // Réglages
    if (ImGui::TreeNodeEx("Crédit et limites", ImGuiTreeNodeFlags_SpanAvailWidth |
                                                    (L.creditAmount <= 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0))) {
        ImGui::TextUnformatted("Solde du compte API");
        ImGui::SameLine();
        ui::helpMarker("Le solde affiché sur console.anthropic.com › Billing (une clé API ordinaire ne permet pas de\n"
                       "le lire automatiquement). À chaque recharge, saisissez le nouveau solde : la part utilisée\n"
                       "repart de 0.");
        if (creditDraft_ <= 0 && L.creditAmount > 0) creditDraft_ = L.creditLeft();
        ImGui::SetNextItemWidth(ui::fitItemWidth(fs * 7, "Enregistrer le solde"));
        ImGui::InputDouble("##credit", &creditDraft_, 0, 0, "%.2f $");
        creditDraft_ = std::max(0.0, creditDraft_);
        ImGui::SameLine();
        ImGui::BeginDisabled(creditDraft_ <= 0);
        if (ImGui::Button("Enregistrer le solde")) {
            L.setCredit(creditDraft_, now);
            usage_.dirty = true;
            apiLevelNotified_ = apiLimitState().level;
            toast("Solde API enregistré : " + money(creditDraft_) + ".");
        }
        ImGui::EndDisabled();
        if (L.creditAmount > 0 && ui::chip("Ne plus suivre le crédit")) {
            L.setCredit(0, now);
            creditDraft_ = 0;
            usage_.dirty = true;
        }

        ImGui::Spacing();
        auto capInput = [&](const char* label, const char* id, double* v) {
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::fitItemWidth(fs * 7));
            ImGui::InputDouble(id, v, 0, 0, *v > 0 ? "%.2f $" : "aucun");
            *v = std::max(0.0, *v);
        };
        capInput("Limite par jour", "##capday", &lim.daily);
        capInput("Limite par mois", "##capmonth", &lim.monthly);
        ImGui::TextUnformatted("Avertir à");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ui::fitItemWidth(fs * 8));
        ImGui::SliderInt("##alertpct", &lim.alertPct, 50, 100, "%d %%");
        ui::checkboxWrapped("Limite atteinte : demander confirmation avant chaque envoi", &lim.block,
                            "Le message attend votre choix (envoyer quand même, passer à l'abonnement…) et\n"
                            "l'orchestrateur se met en pause. Décoché : simple avertissement.");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.dim, "Coûts annoncés par Claude Code à chaque réponse, comptés seulement quand la clé API "
                                    "est en service ; les dépenses faites hors de ClaudeDesk ne sont pas incluses.");
        ImGui::PopTextWrapPos();
        if (ui::chip("Ouvrir la facturation sur console.anthropic.com"))
            util::openInShell("https://console.anthropic.com/settings/billing");
        ImGui::TreePop();
    }
}

// --- Fenêtre « Limite de dépenses API » --------------------------------------------------------------------------

void App::drawApiLimitWindow() {
    if (!showApiLimit_) return;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.42f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(em * 28, vp->WorkSize.x - 16), 0),
                                        ImVec2(std::min(em * 36, vp->WorkSize.x - 16), vp->WorkSize.y - 16));
    if (focusApiLimit_) {
        ImGui::SetNextWindowFocus();
        focusApiLimit_ = false;
    }
    bool open = true;
    if (!ImGui::Begin("Limite de dépenses API", &open,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    claude::ApiLimitState st = apiLimitState();
    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextColored(pal.warn, "Limite de dépenses atteinte");
    ImGui::PopFont();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + em * 32);
    ImGui::TextUnformatted(st.reason.empty() ? "Limite de dépenses API atteinte." : st.reason.c_str());
    ImGui::TextColored(pal.dim, "Avec une clé API, chaque message est facturé. Vous avez fixé cette limite pour ne pas la "
                                "dépasser sans le savoir.");
    if (!apiPendingText_.empty())
        ImGui::TextColored(pal.dim, "Votre message n'est pas perdu : il attend votre choix.");
    const std::vector<claude::OrchRun*> runs = orchRuns_.all();
    if (std::any_of(runs.begin(), runs.end(), [](const claude::OrchRun* r) { return r->pausedForApi; })) ImGui::TextColored(pal.dim, "L'orchestrateur est en pause.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    // Renvoie le message retenu (brouillon d'une conversation ou réponse rapide du tableau de bord).
    auto sendPending = [&] {
        int idx = indexOfConversation(apiPendingConv_);
        if (idx >= 0 && !apiPendingText_.empty()) {
            OpenConversation& oc = *open_[idx];
            if (oc.session->state == claude::SessionState::Idle && authRestartPending_) oc.session->stop(false);
            if (oc.draft == apiPendingText_) sendDraft(oc);
            else if (sendText(oc, apiPendingText_, apiPendingImages_, apiPendingRemember_) && oc.dashDraft == apiPendingText_)
                oc.dashDraft.clear();
        }
        apiPendingConv_.clear();
        apiPendingText_.clear();
        apiPendingImages_.clear();
    };
    auto resumeOrch = [&] {
        orchRuns_.release(claude::AutoPause::Api, "L'orchestrateur reprend son travail.");
    };

    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    bool toSub = ImGui::Button("Passer à l'abonnement", ImVec2(0, em * 2));
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Utilise votre abonnement Claude (limite de 5 h) au lieu de la clé API.");
    if (toSub) {
        setAuthMode(claude::AuthMode::Subscription);
        // Le processus de la conversation tourne encore avec la clé : il repart (--resume) avec l'abonnement.
        if (int idx = indexOfConversation(apiPendingConv_); idx >= 0 && open_[idx]->session->state == claude::SessionState::Idle)
            open_[idx]->session->stop(false);
        sendPending();
        resumeOrch();
        open = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Envoyer quand même", ImVec2(0, em * 2))) {
        apiOverrideDay_ = claude::startOfLocalDay(util::nowUnix());
        sendPending();
        resumeOrch();
        open = false;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ignore les limites jusqu'à minuit (le crédit continue d'être suivi).");
    if (ui::chip("Modifier les limites…")) {
        showUsage_ = true;
        ImGui::SetWindowFocus("Usage");
    }
    ImGui::SameLine();
    if (ui::chip("Annuler")) open = false;
    ImGui::End();
    if (!open) {
        showApiLimit_ = false;
        apiPendingConv_.clear();
        apiPendingText_.clear();
        apiPendingImages_.clear();
    }
}

}  // namespace app
