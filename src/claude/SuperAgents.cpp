// Super agents de l'orchestrateur : un agent de l'équipe reçoit une MISSION du cerveau, la délègue à sa sous-équipe
// (mêmes mécanismes que le cerveau : file, parallélisme, isolation, budget), relit leurs comptes rendus et rend UN
// compte rendu de mission. Voir SuperAgentDef (Orchestrator.h).
//
//   cerveau ──@@DELEGUER <super>──▶ super agent ──@@DELEGUER <membre>──▶ sous-équipe
//      ▲                               ▲    │                               │
//      └──── compte rendu de mission ──┘    └──── comptes rendus ◀──────────┘   … jusqu'à son @@TERMINE
#include "claude/Orchestrator.h"

#include <algorithm>

#include "claude/ProjectKind.h"
#include "util/Strings.h"

namespace claude {

namespace {
std::string joinNames(const std::vector<std::string>& v) {
    std::string s;
    for (auto& n : v) s += (s.empty() ? "" : ", ") + n;
    return s;
}
}  // namespace

const SuperAgentDef* Orchestrator::superAgent(const std::string& name) const {
    for (auto& s : settings.superAgents)
        if (s.name == name && !s.team.empty()) return &s;  // sans sous-équipe : agent ordinaire
    return nullptr;
}

std::string Orchestrator::leaderOf(const std::string& agent) const {
    for (auto& s : settings.superAgents)
        if (std::find(s.team.begin(), s.team.end(), agent) != s.team.end()) return s.name;
    return {};
}

const OrchTask* Orchestrator::activeMission(const std::string& superName) const {
    for (auto& t : tasks)
        if (t.mission && t.agent == superName && !t.done) return &t;
    return nullptr;
}

bool Orchestrator::pruneSuperAgents(const std::vector<AgentInfo>& agents) {
    if (agents.empty() || settings.superAgents.empty()) return false;  // hôte pas prêt : ne rien conclure
    auto exists = [&](const std::string& n) {
        for (auto& a : agents)
            if (a.name == n) return true;
        return false;
    };
    bool ch = false;
    auto& v = settings.superAgents;
    for (auto it = v.begin(); it != v.end();) {
        if (!exists(it->name)) {
            it = v.erase(it);
            ch = true;
            continue;
        }
        ++it;
    }
    std::vector<std::string> seen;  // un agent n'a qu'un super agent : le premier qui le cite le garde
    for (auto& s : v) {
        size_t before = s.team.size();
        s.team.erase(std::remove_if(s.team.begin(), s.team.end(),
                                    [&](const std::string& m) {
                                        bool drop = !exists(m) || m == s.name || isSuperAgent(m) ||
                                                    std::find(seen.begin(), seen.end(), m) != seen.end();
                                        if (!drop) seen.push_back(m);
                                        return drop;
                                    }),
                     s.team.end());
        ch = ch || s.team.size() != before;
    }
    if (ch) changed = true;
    return ch;
}

OrchTask Orchestrator::taskFrom(const Delegation& del, int cycle) {
    OrchTask t;
    t.cycle = cycle;
    t.task = del.task;
    t.title = del.title;
    t.model = del.model;
    t.effort = del.effort;
    t.modelChosen = !del.model.empty();
    t.localId = del.localId;
    t.localType = del.localType;
    t.localDeps = del.localDeps;
    t.localSpec = del.localSpec;
    t.tests = del.tests;
    t.branch = del.branch;
    t.lane = del.lane;
    t.reserve = del.reserve;
    t.resources = del.resources;
    t.after = del.after;
    t.solo = del.solo;
    t.part = del.part;
    t.review = del.review;
    t.priorOutput = del.priorOutput;
    t.handback = del.handback;
    return t;
}

SendOptions Orchestrator::superSendOptions(const OrchTask& m, const std::string& projectDir) const {
    SendOptions o;
    o.permissionMode = brainPermissionMode();
    o.model = effectiveModel(m.model);
    o.effort = m.effort;
    o.lean = settings.leanAgents;
    o.lane = m.lane;
    o.coordinator = true;
    o.tools = brainTools();
    o.allowRules = brainAllowRules(projectDir);
    return o;
}

std::string Orchestrator::superProtocol(OrchestratorHost& h, const SuperAgentDef& def) const {
    std::string team;
    std::vector<AgentInfo> all = h.agents();
    for (auto& n : def.team) {
        std::string brief;
        for (auto& a : all)
            if (a.name == n) brief = a.brief;
        team += "- **" + n + "**" + (isBrowserAgent(n) ? " (navigateur)" : "") + (brief.empty() ? "" : " — " + brief) + "\n";
    }
    const ProjectKind kind = projectKindFromId(settings.projectKind);
    std::string p = "## Ta sous-équipe\n" + team +
                    "\nTu ne diriges QU'ELLE : une tâche pour un autre agent est refusée (l'orchestrateur s'en charge).\n\n";
    p += "## Protocole (ClaudeDesk lit la fin de chacune de tes réponses)\n"
         "@@DELEGUER <nom exact d'un membre> | modele=" +
         std::string(settings.excellence() ? "opus" : "haiku|sonnet|opus") + " effort=low|medium|high\n"
         "<tâche autonome : contexte utile, fichiers concernés, critère de fin VÉRIFIABLE>\n"
         "@@FIN\n"
         "Plusieurs blocs = tâches en parallèle (" + std::to_string(std::max(1, settings.maxParallel)) +
         " agents au plus en même temps pour tout le projet ; une tâche de plus pour un membre occupé attend la "
         "précédente). Tu reçois ensuite les comptes rendus de ta sous-équipe.\n"
         "Après « modele=… effort=… », au besoin : `apres=<membre>` (part quand sa tâche en cours ou en file a réussi) "
         "et `ressource=<nom>` (matériel qu'une seule tâche à la fois peut utiliser).\n"
         "@@ATTENDRE\n@@FIN — quand d'autres membres travaillent encore et que tu n'as rien à relancer.\n"
         "@@TERMINE\n<compte rendu de mission pour l'orchestrateur, 15 lignes au plus : **Fait**, **Vérifié** (comment), "
         "**Fichiers**, **Reste / bloquant**>\n@@FIN — quand la mission est accomplie, ou qu'elle ne peut pas l'être "
         "(dis pourquoi dans **Reste / bloquant**).\n"
         "@@HUMAIN … @@FIN — tu ne parles pas à l'humain : cette directive termine ta mission et remonte ta question à "
         "l'orchestrateur, qui tranchera. Ne l'utilise que pour une décision qui n'est ni la tienne ni celle de ta sous-équipe.\n\n";
    p += "## Règles\n"
         "- Tu coordonnes, tu ne réalises pas : pas de modification du " + std::string(projectFolderWord(kind)) +
         " (outils de lecture seulement). Lis juste ce qu'il faut pour découper et vérifier : tout ce que tu lis "
         "reste dans ton contexte.\n"
         "- Découpe la mission en tâches qu'un membre peut finir seul, dans ce qu'il possède (voir sa fiche). Quand un "
         "compte rendu montre un défaut, renvoie une correction ciblée au même membre plutôt que de tout refaire.\n"
         "- Vérifie avant de conclure : ce qui est annoncé fait doit être vérifié (tests, relecture, mesure), par le "
         "membre ou par un autre.\n"
         + std::string(settings.excellence()
             ? "- Qualité Excellence : opus pour tous ; effort low ou medium pour le mécanique, high pour la conception "
               "et le débogage. Indique « | modele=… effort=… » à chaque délégation.\n"
             : "- Économie : haiku pour le mécanique et le code couvert par des tests, sonnet pour le courant, opus seulement "
               "pour le difficile ; effort medium par défaut. Indique « | modele=… effort=… » à chaque délégation.\n") +
         "- Au plus " + std::to_string(std::max(1, settings.superMaxRounds)) +
         " séries de comptes rendus pour cette mission : au-delà, tu devras conclure. Si la mission s'avère bien plus "
         "grosse que prévu, livre une étape propre et conclus : l'orchestrateur redécoupera.";
    return p;
}

std::string Orchestrator::missionMessage(OrchestratorHost& h, const OrchTask& m) const {
    const SuperAgentDef* def = superAgent(m.agent);
    SuperAgentDef none{m.agent, {}};
    return "[Mission de l'orchestrateur — cycle " + std::to_string(m.cycle) +
           "]\n\nTu es **super agent** : tu ne fais pas le travail toi-même, tu le fais faire par ta sous-équipe, puis "
           "tu rends UN compte rendu de mission à l'orchestrateur.\n\n## Mission\n" + util::trim(m.task) + "\n\n" +
           superProtocol(h, def ? *def : none) +
           (repoDirSetting(settings.repoDir).empty()
                ? std::string()
                : "\n\nLe dépôt git n'est pas à la racine du dossier de travail : lance git avec `git -C " +
                      shellArg(repoDirSetting(settings.repoDir)) + " …`.") +
           "\n\nCommence par examiner brièvement l'état utile, puis donne tes "
           "premières délégations.";
}

bool Orchestrator::sendToSuper(OrchestratorHost& h, OrchTask& m, const std::string& text) {
    h.ensureOpen(m.convId);
    ParticipantStatus st = h.status(m.convId);
    if (!st.exists) {
        endMission(h, m, "(conversation du super agent introuvable)", true);
        return true;
    }
    if (st.busy) return false;
    std::string msg = text;
    bool fresh = false;
    // Conversation trop chargée ou froide : il repart d'une conversation neuve, qui doit réapprendre sa mission.
    if (std::string why = rotationReasonFor(st, m.convId, h.now(), effectiveModel(m.model), m.effort); !why.empty()) {
        std::string nid = h.rotate(m.agent, m.convId);
        if (nid.empty()) return false;  // récap en cours
        addLog(&h, "↻ " + m.agent + " (chef d'équipe) : contexte allégé (résumé + nouvelle conversation) — " + why + ".");
        agentConv[m.agent] = m.convId = nid;
        st = h.status(nid);
        fresh = true;
        msg = "_(Contexte allégé : ta conversation précédente a été résumée ; son récap figure dans ton contexte. Ta "
              "mission continue.)_\n\n" + missionMessage(h, m) + "\n\n---\n\n" + text;
    }
    if (!m.superNote.empty()) {
        msg += "\n\n**Remarques de ClaudeDesk**\n" + m.superNote;
        m.superNote.clear();
    }
    const std::string notes = liveNotes(h.now(), m.rulesTold, fresh, m.quietTold);
    if (!sendTo(h, m.convId, msg + notes, superSendOptions(m, h.projectDir()))) {
        endMission(h, m, "Envoi impossible au super agent (Claude Code introuvable ?).", true);
        return true;
    }
    m.turnsAtSend = st.turns;
    m.interruptsAtSend = h.status(m.convId).interrupts;
    m.superMsg = msg;
    m.rulesTold = util::trim(settings.standingRules);
    m.quietTold = quiet(h.now()) ? settings.quietUntil : 0;
    m.awaiting = false;
    lastActiveAt_ = (double)h.now();
    changed = true;
    return true;
}

void Orchestrator::endMission(OrchestratorHost& h, OrchTask& m, const std::string& report, bool failed) {
    m.done = true;
    m.failed = failed;
    m.doneAt = h.now();
    m.awaiting = false;
    m.outbox.clear();
    m.report = util::trim(report).empty() ? "(aucun compte rendu de mission)" : util::trim(report);
    m.report += "\n\n_(Mission menée par le super agent : " + std::to_string(m.subTasks) + " sous-tâche(s), " +
                std::to_string(m.rounds) + " série(s) de comptes rendus de sa sous-équipe.)_";
    changed = true;
    addLog(&h, (failed ? "✗ " : "✓ ") + m.agent + " (chef d'équipe) : mission " + (failed ? "en échec" : "terminée") + ".",
           true);
}

// Sous-tâches dont la mission n'est plus en cours (terminée, interrompue) : leurs comptes rendus vont au cerveau ;
// celles qui n'étaient pas encore parties sont annulées (le super agent ne les attend plus).
void Orchestrator::releaseEndedMissions(OrchestratorHost& h) {
    for (auto& t : tasks) {
        if (!t.forParent || activeMission(t.parent)) continue;
        t.forParent = false;
        changed = true;
        if (!t.sent && !t.done) {
            t.done = t.failed = true;
            t.doneAt = h.now();
            t.report = "Annulée avant son départ : la mission de " + t.parent + " (super agent) s'est terminée.";
        }
    }
}

void Orchestrator::collectMission(OrchestratorHost& h, OrchTask& m, const ParticipantStatus& st) {
    if (m.awaiting) return;  // son tour est lu : il attend sa sous-équipe (pumpMissions)
    if (st.turns <= m.turnsAtSend) {
        endMission(h, m, "(le processus du super agent s'est arrêté avant la fin de son tour)", true);
        return;
    }
    m.turnsAtSend = st.turns;
    changed = true;
    // Coût : la mission dure plusieurs tours ; chaque tour est compté dès qu'il finit.
    double c = std::max(0.0, st.costUsd - m.costAtSend);
    if (!st.freeAccount && c > m.billed) spentUsd += c - m.billed;
    m.billed = std::max(m.billed, c);

    const std::string text = st.lastText;
    Directives d = parseDirectives(text);
    const SuperAgentDef* def = superAgent(m.agent);
    std::vector<std::string> team = def ? def->team : std::vector<std::string>{};
    if (!d.newAgents.empty() || !d.jobs.empty() || !d.interrupts.empty() || d.push || d.pause || !d.localTasks.empty())
        m.superNote += "- Directives ignorées (@@NOUVEL_AGENT, @@TACHE_DE_FOND, @@INTERROMPRE, @@POUSSER, @@PAUSE, "
                       "@@TACHE_LOCALE) : elles sont réservées à l'orchestrateur ; mentionne le besoin dans ton compte "
                       "rendu de mission.\n";
    if (!d.newAgents.empty() || !d.jobs.empty() || !d.interrupts.empty() || d.push || d.pause || !d.localTasks.empty())
        friction(h, "directive", m.agent, "", "directives réservées ignorées", text);
    if (d.needHuman) {
        endMission(h, m,
                   "**Question remontée par " + m.agent +
                       "** (un super agent ne s'adresse pas à l'humain : tranche, ou pose-lui la question par @@HUMAIN)\n\n" +
                       d.question + (util::trim(d.summary).empty() ? "" : "\n\n" + d.summary),
                   false);
        return;
    }
    if (d.finished) {
        endMission(h, m, util::trim(d.summary).empty() ? text : d.summary, false);
        return;
    }
    int created = 0;
    for (auto& del : d.delegations) {
        OrchTask t = taskFrom(del, cycle);
        t.id = ++taskSeq_;
        t.parent = m.agent;
        t.forParent = true;
        int idx = matchAgent(del.agent, team);
        if (m.closing) {
            t.agent = idx >= 0 ? team[idx] : del.agent;
            t.done = t.failed = true;
            t.report = "Refusée : le plafond de séries de cette mission est atteint, conclus par @@TERMINE.";
            friction(h, "directive", m.agent, "@@DELEGUER", "plafond de séries de la mission", t.task);
        } else if (idx < 0) {
            t.agent = del.agent;
            t.done = t.failed = true;
            t.report = "« " + del.agent + " » ne fait pas partie de ta sous-équipe (" + joinNames(team) +
                       ") : seul l'orchestrateur peut confier une tâche à un autre agent.";
            friction(h, "directive", m.agent, "@@DELEGUER", "hors de la sous-équipe", del.agent + " : " + t.task);
        } else if (!del.branch.empty() && (!validTaskBranch(del.branch) || del.branch == integ.target)) {
            t.agent = team[idx];
            t.done = t.failed = true;
            t.report = "Branche refusée « " + del.branch + " » : nom invalide ou réservé (`branche=exp/<sujet>`).";
            friction(h, "directive", m.agent, "branche=", "branche refusée", t.agent + " : " + del.branch);
        } else {
            t.agent = team[idx];
            ++m.subTasks;
        }
        // `apres=` ne vise que les sous-tâches de cette mission.
        if (!t.done && !del.after.empty())
            linkAfter(t, del.after, team, t.agent,
                      [&](const OrchTask& o) { return o.forParent && o.parent == m.agent; },
                      [&](const char* why, const std::string& note) {
                          friction(h, "directive", m.agent, "apres=", why, note);
                          m.superNote += "- " + note + "\n";
                      });
        if (!t.done) addLog(&h, "↳ " + m.agent + " → " + t.agent + " : " + util::firstLine(taskName(t), 100));
        spawned_.push_back(std::move(t));
        ++created;
    }
    if (created > 0) {
        m.awaiting = true;
        m.superNudges = 0;
        return;
    }
    bool inflight = false, fresh = false;
    for (auto& t : tasks) {
        if (!t.forParent || t.parent != m.agent) continue;
        if (!t.done) inflight = true;
        else if (!t.reported) fresh = true;
    }
    if (inflight || fresh) {  // @@ATTENDRE (ou rien) pendant que sa sous-équipe travaille
        m.awaiting = true;
        return;
    }
    if (m.closing || ++m.superNudges > 1) {  // pas de directive, rien en cours : sa réponse tient lieu de compte rendu
        endMission(h, m, text, false);
        return;
    }
    m.awaiting = true;
    m.outbox = "Ta réponse ne contient aucune directive et plus personne ne travaille pour toi. Termine par "
               "@@DELEGUER <membre> … @@FIN (ta sous-équipe : " + joinNames(team) + ") ou par @@TERMINE <compte rendu "
               "de mission> @@FIN.";
}

std::string Orchestrator::superReport(OrchestratorHost& h, OrchTask& m, bool partial) {
    const int maxRounds = std::max(1, settings.superMaxRounds);
    std::string r = std::string("# Comptes rendus de ta sous-équipe") + (partial ? " (intermédiaire)" : "") +
                    " — série " + std::to_string(m.rounds + 1) + " / " + std::to_string(maxRounds) + "\n\n";
    std::string running;
    const size_t cap = (size_t)std::max(500, settings.reportMaxChars);
    for (auto& t : tasks) {
        if (!t.forParent || t.parent != m.agent) continue;
        if (!t.done) {
            running += "- **" + t.agent + "** — " +
                       (t.sent ? "au travail depuis " + std::to_string(t.sentAt > 0 && h.now() > t.sentAt ? (h.now() - t.sentAt) / 60 : 0) + " min"
                               : std::string("en file d'attente")) +
                       " : " + util::firstLine(taskName(t), 140) + "\n";
            continue;
        }
        if (t.reported) continue;
        if (t.reportFile.empty() && t.sent) saveFullReport(h, t);
        r += "## " + t.agent +
             (!t.stopNote.empty() ? " — INTERROMPUE (" + t.stopNote + ")"
              : t.failed          ? " — ÉCHEC"
              : !t.guardNote.empty() ? " — INTERROMPUE PAR CLAUDEDESK (" + t.guardNote + ")"
                                     : " — terminé");
        if (!t.model.empty()) r += " (" + t.model + (t.effort.empty() ? "" : ", " + t.effort) + ")";
        r += "\n**Tâche :** " + util::firstLine(taskName(t), 200) + "\n";
        if (t.calls > 0)
            r += "_" + (t.cost > 0 ? "≈ " + util::formatUsd(t.cost) + " · " : std::string()) + callsSummary(t.calls, t.tools) +
                 "_\n";
        if (!t.integNote.empty()) r += t.integNote + "\n";
        r += concurrentEditsNote(t) + "\n";
        std::string rep = util::trim(t.report).empty() ? "(aucun texte rendu)" : t.report;
        r += clipReport(rep, cap) + "\n";
        if (rep.size() > cap && !t.reportFile.empty()) r += "_(Texte complet : `" + t.reportFile + "`)_\n";
        r += "\n";
    }
    if (!running.empty()) r += "## Toujours en cours\n" + running + "\n";
    r += "---\n";
    double f = budgetFraction();
    if (finalRequested_ || exhausted())
        r += "**Budget de l'orchestration épuisé : conclus maintenant par @@TERMINE** (ce qui reste → Reste / bloquant).\n";
    else if (f >= 0.75)
        r += "Budget de l'orchestration utilisé à " + std::to_string((int)(f * 100 + 0.5)) +
             " % : vise la conclusion, réduis le périmètre plutôt que la qualité.\n";
    if (m.rounds + 1 >= maxRounds) {
        m.closing = true;
        r += "**Dernière série pour cette mission : conclus maintenant par @@TERMINE.** Aucune nouvelle délégation ne "
             "sera acceptée ; ce qui reste va dans **Reste / bloquant**.";
    } else if (partial) {
        r += "D'autres membres travaillent encore : relance ceux qui sont libres (@@DELEGUER), ou @@ATTENDRE … @@FIN.";
    } else {
        r += "Vérifie ce qui doit l'être, puis : @@DELEGUER (ta sous-équipe : " +
             joinNames(superAgent(m.agent) ? superAgent(m.agent)->team : std::vector<std::string>{}) +
             ") ou @@TERMINE <compte rendu de mission> @@FIN.";
    }
    return r;
}

void Orchestrator::pumpMissions(OrchestratorHost& h) {
    for (auto& m : tasks) {
        if (!m.mission || !m.sent || m.done || !m.awaiting || !m.stopNote.empty()) continue;
        ParticipantStatus st = h.status(m.convId);
        if (!st.exists || st.busy) continue;  // l'humain discute avec lui : on attend
        if (!finalRequested_ && !usageOk(h)) return;
        if (!m.outbox.empty()) {
            std::string out = m.outbox;
            if (sendToSuper(h, m, out)) m.outbox.clear();
            continue;
        }
        bool fresh = false, inflight = false;
        std::vector<std::string> busy;  // membres qui ont une tâche, au travail ou en file
        int running = 0;
        for (auto& t : tasks) {
            if (t.forParent && t.parent == m.agent) {
                if (!t.done) inflight = true;
                else if (!t.reported && !chainedFollowUp(t)) fresh = true;  // un simple relais ne le réveille pas
            }
            if (t.done || t.mission) continue;
            busy.push_back(t.agent);
            if (t.sent) ++running;
        }
        if (!fresh) {
            if (!inflight) {  // plus rien pour lui (sous-tâches relevées ailleurs) : il conclut
                m.outbox = "Plus aucune tâche de ta sous-équipe n'est en cours. Poursuis (@@DELEGUER) ou conclus par "
                           "@@TERMINE <compte rendu de mission> @@FIN.";
                changed = true;
            }
            continue;
        }
        if (inflight) {
            // Au fil de l'eau, seulement s'il peut relancer quelqu'un : un membre libre et une place dans l'équipe.
            if (!settings.rollingReports) continue;
            const SuperAgentDef* def = superAgent(m.agent);
            bool freeMember = false;
            if (def)
                for (auto& n : def->team)
                    if (std::find(busy.begin(), busy.end(), n) == busy.end()) freeMember = true;
            if (!freeMember || running >= std::max(1, settings.maxParallel) || !h.agentSlot(false)) continue;
        }
        const bool wasClosing = m.closing;
        std::string report = superReport(h, m, inflight);
        if (!sendToSuper(h, m, report)) {
            m.closing = wasClosing;  // rien n'est parti : la série n'est pas comptée
            continue;
        }
        if (m.done) continue;  // envoi impossible : mission close
        ++m.rounds;
        std::string who;
        for (auto& t : tasks)
            if (t.forParent && t.parent == m.agent && t.done && !t.reported) {
                t.reported = true;
                who += (who.empty() ? "" : ", ") + t.agent;
            }
        addLog(&h, "Comptes rendus (" + who + ") envoyés à " + m.agent + " (chef d'équipe).");
    }
}

}  // namespace claude
