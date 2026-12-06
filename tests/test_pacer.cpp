// Pilotage du forfait (claude/QuotaPacer.h) : les simulations du plan (§5), horloge et suivi factices.
//
// Le simulateur avance minute par minute. La consommation réelle `u` (en points de la fenêtre de 5 h) n'est connue du
// pilote que par des mesures arrondies au point (comme /usage), toutes les 5 minutes. Toutes les 5 minutes, une tâche
// demande Claude : si le pilote l'autorise, elle consomme le coût du modèle accordé ; sinon elle tourne en local
// (gratuit). Le cerveau consomme un peu tous les quarts d'heure, puis conclut à la fin de l'horizon.
#include <doctest/doctest.h>

#include <cmath>
#include <functional>

#include "claude/QuotaPacer.h"

using namespace claude;

namespace {

constexpr int64_t kMin = 60;

struct Sim {
    QuotaPacer pacer;
    double u = 0;                 // consommation réelle (points)
    int64_t t = 1'000'000;
    int64_t resetsAt = 0;
    double maxU = 0;
    int cloudTasks = 0, localTasks = 0;
    int switches = 0;             // changements cloud ↔ local
    bool lastCloud = false, first = true;
    double brainPerQuarter = 0.4, brainFinal = 3.0;
    bool measuring = true;        // le suivi répond
    std::function<void(Sim&)> onMinute;  // événements extérieurs
    std::vector<PacerState> states;

    UsageSample sample() const {
        UsageSample s;
        s.fiveHour = std::round(u) / 100.0;  // granularité : 1 point
        s.measuredAt = t;
        s.resetsAt = resetsAt;
        return s;
    }
    void activate(double startPct, int64_t secondsToReset) {
        u = startPct;
        resetsAt = t + secondsToReset;
        pacer.activate(sample(), t);
    }
    void consume(double v) {
        u += v;
        maxU = std::max(maxU, u);
    }
    // Avance jusqu'à `end` (secondes Unix), puis la conclusion du cerveau.
    void runUntil(int64_t end) {
        for (int minute = 0; t < end; ++minute) {
            t += kMin;
            if (onMinute) onMinute(*this);
            if (measuring && minute % 5 == 0) pacer.observe(sample());
            if (minute % 5 == 0) {
                PacerDecision d = pacer.decide(t);
                states.push_back(d.state);
                bool cloud = d.cloudForWorkers;
                if (!first && cloud != lastCloud) ++switches;
                first = false;
                lastCloud = cloud;
                if (cloud) {
                    consume(pacer.estimatedCost(d.maxModel));
                    ++cloudTasks;
                } else {
                    ++localTasks;
                }
            }
            if (minute % 15 == 0 && pacer.decide(t).brainAllowed) consume(brainPerQuarter);
        }
        if (pacer.decide(t).brainAllowed) consume(brainFinal);  // le cerveau intègre et conclut
    }
};

int count(const std::vector<PacerState>& v, PacerState s) {
    int n = 0;
    for (auto x : v) n += x == s;
    return n;
}

}  // namespace

TEST_CASE("pilote : 1. activé à 60 % après 1 h, plafond 100 %, horizon 4 h → arrivée entre 95 et 100 %") {
    Sim s;
    s.activate(60, 4 * 3600);  // session commencée il y a 1 h : réinitialisation dans 4 h
    CHECK(s.pacer.horizonEnd() == s.resetsAt);
    s.runUntil(s.resetsAt - kMin);
    MESSAGE("arrivée " << s.u << " %, max " << s.maxU << " %, tâches Claude " << s.cloudTasks << ", locales " << s.localTasks);
    CHECK(s.u >= 95);
    CHECK(s.u <= 100);
    CHECK(s.maxU <= 100);
    CHECK(s.cloudTasks > 10);  // la courbe laisse vraiment travailler Claude
    CHECK(s.localTasks > 0);
}

TEST_CASE("pilote : 2. pic soudain (+15 points en 10 min) → tout en local, puis retour sur la courbe") {
    Sim s;
    s.activate(40, 4 * 3600);
    const int64_t spikeAt = s.t + 3600;
    s.onMinute = [&](Sim& x) {
        if (x.t > spikeAt && x.t <= spikeAt + 10 * kMin) x.consume(1.5);  // consommation extérieure
    };
    s.runUntil(spikeAt + 15 * kMin);
    // Juste après le pic : au-dessus de la courbe.
    PacerDecision d = s.pacer.decide(s.t);
    CHECK(d.state == PacerState::Above);
    CHECK_FALSE(d.cloudForWorkers);
    int cloudBefore = s.cloudTasks;
    s.runUntil(s.resetsAt - kMin);
    CHECK(s.cloudTasks > cloudBefore);  // la courbe a rattrapé : Claude de nouveau autorisé
    CHECK(count(s.states, PacerState::Above) >= 6);
    CHECK(s.maxU <= 100);
    CHECK(s.u >= 95);
}

TEST_CASE("pilote : 3. plafond et durée personnalisés : 85 % en 2 h") {
    Sim s;
    s.pacer.settings.targetUsagePct = 85;
    s.pacer.settings.horizon = "2h";
    s.activate(40, 4 * 3600 + 1800);
    CHECK(s.pacer.horizonEnd() == s.t + 7200);
    s.runUntil(s.pacer.horizonEnd() + 30 * kMin);  // l'horizon passe : plus de Claude pour les tâches
    MESSAGE("arrivée " << s.u << " %, max " << s.maxU << " %");
    CHECK(s.u >= 80);
    CHECK(s.maxU <= 85);
    CHECK(s.pacer.decide(s.t).state != PacerState::Below);
    CHECK_FALSE(s.pacer.decide(s.t).cloudForWorkers);
}

TEST_CASE("pilote : 4. suivi indisponible → mode prudent : local seulement, réserve du cerveau") {
    QuotaPacer p;
    int64_t t = 5000;
    UsageSample none;  // jamais mesuré
    p.activate(none, t);
    PacerDecision d = p.decide(t);
    CHECK(d.state == PacerState::Prudent);
    CHECK_FALSE(d.cloudForWorkers);
    CHECK(d.brainAllowed);
    CHECK(p.needsRefresh(t));
    // Une mesure arrive : sous la courbe.
    UsageSample s{0.30, t + 60, t + 4 * 3600, -1};
    p.observe(s);
    d = p.decide(t + 60);
    CHECK(d.state == PacerState::Below);
    CHECK(d.cloudForWorkers);
    CHECK_FALSE(p.needsRefresh(t + 120));
    // Puis le suivi se tait : la mesure se périme.
    d = p.decide(t + 60 + p.staleSeconds + 1);
    CHECK(d.state == PacerState::Prudent);
    CHECK(p.needsRefresh(t + 60 + p.refreshSeconds));
    // Réinitialisation passée : la mesure ne vaut plus rien.
    p.observe({0.30, t + 4 * 3600 - 10, t + 4 * 3600, -1});
    CHECK(p.decide(t + 4 * 3600 + 5).state == PacerState::Prudent);
    CHECK(p.needsRefresh(t + 4 * 3600 + 5));

    // Dans la simulation : 30 minutes sans mesure en plein run → aucune tâche Claude pendant ce temps.
    Sim sim;
    sim.activate(50, 4 * 3600);
    const int64_t silentFrom = sim.t + 3600, silentTo = silentFrom + 1800;
    int cloudDuringSilence = 0;
    sim.onMinute = [&](Sim& x) { x.measuring = !(x.t >= silentFrom && x.t < silentTo); };
    int before = 0;
    sim.runUntil(silentFrom + 16 * kMin);  // la dernière mesure a plus de 15 min
    before = sim.cloudTasks;
    sim.runUntil(silentTo - kMin);
    cloudDuringSilence = sim.cloudTasks - before;
    CHECK(cloudDuringSilence == 0);
    CHECK(count(sim.states, PacerState::Prudent) > 0);
    sim.runUntil(sim.resetsAt - kMin);
    CHECK(sim.maxU <= 100);
}

TEST_CASE("pilote : 5. granularité d'un point et mesures dans le désordre : pas d'oscillation") {
    QuotaPacer p;
    int64_t t = 10'000;
    p.activate({0.50, t, t + 4 * 3600, -1}, t);
    // Mesure plus ancienne que la dernière : ignorée.
    p.observe({0.70, t - 100, t + 4 * 3600, -1});
    CHECK(p.last().fiveHour == doctest::Approx(0.50));
    p.observe({0.51, t + 300, t + 4 * 3600, -1});
    p.observe({0.49, t + 200, t + 4 * 3600, -1});
    CHECK(p.last().fiveHour == doctest::Approx(0.51));

    // Usage collé à la courbe, arrondi au point, mesures parfois inversées : le pilote ne doit pas basculer à chaque
    // mesure (hystérésis d'un point).
    int flips = 0;
    bool last = true, first = true;
    for (int i = 1; i <= 48; ++i) {
        int64_t now = t + i * 300;
        double curve = p.curveAt(now);
        double jitter = (i % 2 ? 0.4 : -0.4);
        p.observe({std::round(curve + jitter) / 100.0, now, t + 4 * 3600, -1});
        if (i % 7 == 0) p.observe({std::round(curve + 3) / 100.0, now - 400, t + 4 * 3600, -1});  // en retard : ignorée
        bool cloud = p.decide(now).cloudForWorkers;
        if (!first && cloud != last) ++flips;
        first = false;
        last = cloud;
    }
    MESSAGE("bascules : " << flips);
    CHECK(flips <= 4);

    // La simulation complète, avec un pas de mesure d'un point, reste stable.
    Sim s;
    s.activate(55, 4 * 3600);
    s.runUntil(s.resetsAt - kMin);
    MESSAGE("bascules (simulation) : " << s.switches);
    CHECK(s.switches <= 24);  // au plus une bascule toutes les 10 minutes en moyenne
    CHECK(s.maxU <= 100);
}

TEST_CASE("pilote : plafond, garde hebdomadaire, coût appris, sauvegarde") {
    QuotaPacer p;
    int64_t t = 1000;
    p.activate({0.50, t, t + 3600, 0.5}, t);
    p.observe({0.93, t + 60, t + 3600, 0.5});
    PacerDecision d = p.decide(t + 60);
    CHECK(d.state == PacerState::NearCeiling);  // 93 ≥ 100 − 3 − 5
    CHECK(d.brainAllowed);
    p.observe({0.97, t + 120, t + 3600, 0.5});
    d = p.decide(t + 120);
    CHECK(d.state == PacerState::Exhausted);
    CHECK_FALSE(d.brainAllowed);
    CHECK_FALSE(d.cloudForWorkers);

    QuotaPacer w;
    w.settings.weeklyLimitGuardPct = 80;
    w.activate({0.10, t, t + 3600, 0.81}, t);
    CHECK(w.decide(t).state == PacerState::WeeklyGuard);
    CHECK_FALSE(w.decide(t).cloudForWorkers);

    QuotaPacer c;
    CHECK(c.estimatedCost("sonnet") == doctest::Approx(2.0));
    c.learnCost("sonnet", 1.0);
    c.learnCost("sonnet", 3.0);
    c.learnCost("sonnet", 80);  // aberrant : ignoré
    CHECK(c.estimatedCost("sonnet") == doctest::Approx(2.0));
    c.learnCost("haiku", 0.2);
    CHECK(c.estimatedCost("haiku") == doctest::Approx(0.2));
    // Un écart de 1 point : haiku (0,2) oui, sonnet (2,0) non.
    c.activate({0.40, t, t + 4 * 3600, -1}, t);
    c.observe({0.40, t + 2400, t + 4 * 3600, -1});  // courbe ≈ 40 + 52 × 1/6 ≈ 48,7
    d = c.decide(t + 2400);
    CHECK(d.maxModel == "sonnet");
    c.observe({0.48, t + 2410, t + 4 * 3600, -1});
    d = c.decide(t + 2410);
    CHECK(d.maxModel == "haiku");

    QuotaPacer back;
    back.fromJson(c.toJson());
    CHECK(back.active());
    CHECK(back.estimatedCost("haiku") == doctest::Approx(0.2));
    CHECK(back.curveAt(t + 2400) == doctest::Approx(c.curveAt(t + 2400)));
    CHECK(back.last().fiveHour == doctest::Approx(0.48));
}
