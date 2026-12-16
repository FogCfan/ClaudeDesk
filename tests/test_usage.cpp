// Lecture de l'usage (claude/UsageTracker.h).
//
// Le CLI (vérifié en 2.1.232) n'émet AUCUN événement `usage_report` : la commande locale
// `/usage` rend son rapport comme un simple texte. Ces tests figent le format réellement
// observé, parce que c'est la seule source d'usage dont l'appli dispose hors session.
#include <doctest/doctest.h>

#include <ctime>
#include <string>

#include "claude/UsageTracker.h"
#include "util/Strings.h"

using namespace claude;

namespace {

// Sortie verbatim de `claude -p "/usage"` (8 décembre 2026). Les pourcentages du bas sont là
// exprès : ce sont eux qui piégeaient une recherche naïve de « % ».
constexpr const char* kRapport =
    "You are currently using your subscription to power your Claude Code usage\n"
    "\n"
    "Current session: 40% used \xC2\xB7 resets Dec 8 at 3pm (Europe/Paris)\n"
    "Current week (all models): 79% used \xC2\xB7 resets Dec 12 at 7am (Europe/Paris)\n"
    "\n"
    "What's contributing to your limits usage?\n"
    "Approximate, based on local sessions on this machine.\n"
    "\n"
    "Last 24h \xC2\xB7 87 requests \xC2\xB7 2 sessions\n"
    "  56% of your usage was at >150k context\n"
    "\n"
    "Last 7d \xC2\xB7 90 requests \xC2\xB7 3 sessions\n"
    "  55% of your usage was at >150k context";

}  // namespace

TEST_CASE("usage: le texte de /usage est lu") {
    UsageTracker u;
    REQUIRE(u.onUsageText(kRapport));

    const RateWindow* five = u.find("five_hour");
    const RateWindow* week = u.find("seven_day");
    REQUIRE(five != nullptr);
    REQUIRE(week != nullptr);
    CHECK(five->utilization == doctest::Approx(0.40));
    CHECK(week->utilization == doctest::Approx(0.79));

    // Les pourcentages de la section « contributing » ne doivent créer aucune fenêtre.
    CHECK(u.windows.size() == 2);
}

TEST_CASE("usage: la date de réinitialisation est lue, et dans le bon sens") {
    UsageTracker u;
    REQUIRE(u.onUsageText(kRapport));
    const RateWindow* five = u.find("five_hour");
    REQUIRE(five != nullptr);
    CHECK(five->resetsAt > 0);
    // L'année est absente du texte : on retient celle qui place la date au plus près de
    // maintenant. Le résultat doit donc tomber à moins de six mois d'ici, jamais à des années.
    CHECK(std::llabs(five->resetsAt - util::nowUnix()) < 190 * 86400);
}

TEST_CASE("usage: les variantes d'heure et de modèle") {
    UsageTracker u;
    REQUIRE(u.onUsageText("Current session: 5% used \xC2\xB7 resets Jan 3 at 7:30am (Europe/Paris)\n"
                          "Current week (Opus): 12% used \xC2\xB7 resets Jan 5 at 15:00\n"));
    REQUIRE(u.find("five_hour") != nullptr);
    REQUIRE(u.find("seven_day_opus") != nullptr);
    CHECK(u.find("five_hour")->utilization == doctest::Approx(0.05));
    CHECK(u.find("seven_day_opus")->utilization == doctest::Approx(0.12));
    CHECK(u.find("seven_day_opus")->resetsAt > 0);
}

TEST_CASE("usage: un texte sans fenêtre ne prétend pas en avoir lu une") {
    UsageTracker u;
    CHECK_FALSE(u.onUsageText(""));
    CHECK_FALSE(u.onUsageText("Bonjour, je ne sais pas quoi répondre."));
    // Le piège : une ligne qui porte un pourcentage mais ne décrit pas une fenêtre.
    CHECK_FALSE(u.onUsageText("  56% of your usage was at >150k context"));
    CHECK(u.windows.empty());
}

TEST_CASE("usage: une fenêtre réinitialisée vaut 0, et l'historique ne la figge pas") {
    const int64_t now = util::nowUnix();
    UsageTracker u;
    REQUIRE(u.onUsageText("Current session: 90% used \xC2\xB7 resets Dec 8 at 3pm\n"));
    RateWindow* five = const_cast<RateWindow*>(u.find("five_hour"));
    REQUIRE(five != nullptr);

    // Fenêtre encore ouverte : la valeur lue est celle qu'on affiche.
    five->resetsAt = now + 3600;
    CHECK_FALSE(five->expired(now));
    CHECK(five->current(now) == doctest::Approx(0.90));

    // Réinitialisation passée : le compteur est reparti de 0, quelle que soit la dernière mesure.
    five->resetsAt = now - 3600;
    CHECK(five->expired(now));
    CHECK(five->current(now) == doctest::Approx(0.0));

    // Et une nouvelle mesure ne doit plus reporter 0,90 dans l'historique — c'est ce qui
    // laissait la courbe figée à 90 % pendant une journée entière.
    // Réinitialisation hebdomadaire dans 3 jours (une date fixe finit par passer et rendre la fenêtre expirée).
    const time_t later = (time_t)(now + 3 * 86400);
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &later);
#else
    localtime_r(&later, &lt);
#endif
    static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::string week = std::string("Current week (all models): 50% used \xC2\xB7 resets ") + kMonths[lt.tm_mon] +
                             " " + std::to_string(lt.tm_mday) + " at 7am\n";
    REQUIRE(u.onUsageText(week));
    REQUIRE_FALSE(u.history.empty());
    CHECK(u.history.back().fiveHour == doctest::Approx(0.0));
    CHECK(u.history.back().sevenDay == doctest::Approx(0.50));
}
