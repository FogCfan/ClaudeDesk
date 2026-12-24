#include <doctest/doctest.h>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Orchestrator.h"
#include "claude/TaskHistory.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path dir;
    explicit TempDir(const char* name) : dir(fs::temp_directory_path() / name) {
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

struct Host : OrchestratorHost {
    std::map<std::string, ParticipantStatus> convs;
    std::map<std::string, std::vector<FileEdit>> edits;
    int64_t t = 1000;

    std::vector<AgentInfo> agents() override { return {{"01 Code", "code"}, {"02 Essais", "tests"}}; }
    std::string openBrain(const std::string&, const std::string&, const std::vector<std::string>&,
                          const std::vector<std::string>&, const std::vector<std::string>&) override {
        convs["brain"].exists = true;
        return "brain";
    }
    std::string openAgent(const std::string& agent, const std::string&, const std::string&) override {
        convs[agent].exists = true;
        return agent;
    }
    bool ensureOpen(const std::string& id) override { return convs.count(id) > 0; }
    bool send(const std::string& id, const std::string&, const SendOptions&) override {
        convs[id].busy = true;
        return true;
    }
    ParticipantStatus status(const std::string& id) override { return convs[id]; }
    double utilization(const std::string&) override { return 0.1; }
    int64_t resetsAt(const std::string&) override { return 0; }
    bool isSubscription() override { return false; }
    int64_t now() override { return t; }
    void interrupt(const std::string&) override {}
    std::vector<FileEdit> editsSince(const std::string& id, int64_t) override { return edits[id]; }

    void answer(const std::string& id, const std::string& text) {
        auto& s = convs[id];
        s.busy = false;
        ++s.turns;
        s.lastText = text;
        s.lastTurnAt = t;
    }
};

std::vector<nlohmann::json> rows(const fs::path& file) {
    std::string content;
    std::vector<nlohmann::json> out;
    if (!util::readFile(file, content)) return out;
    for (auto& l : util::splitLines(content))
        if (!l.empty()) out.push_back(nlohmann::json::parse(l, nullptr, false));
    return out;
}

void startTwo(Orchestrator& o, Host& h, const fs::path& file) {
    o.settings.objective = "Essai";
    o.settings.maxParallel = 2;
    o.taskHistoryFile = file;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\n## Objectif\nTracer la courbe.\nDétail long.\n@@FIN\n@@DELEGUER 02\nVérifier.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 2);
}

}  // namespace

TEST_CASE("historique des tâches : une ligne par tâche finie, sans doublon après reprise") {
    TempDir tmp("desk_taches_reprise");
    const fs::path file = tmp.dir / kTaskHistoryFile;
    Host h;
    Orchestrator o;
    startTwo(o, h, file);
    CHECK(rows(file).empty());  // rien avant la fin

    const uint64_t before = taskHistoryRevision();
    h.t = 1100;
    h.edits["01 Code"] = {{"sortie/courbe.svg", 1050}};
    h.answer("01 Code", "Compte rendu très complet.");
    o.tick(h);
    auto r = rows(file);
    REQUIRE(r.size() == 1);
    CHECK(taskHistoryRevision() > before);
    CHECK(r[0]["v"] == kTaskHistoryVersion);
    CHECK(r[0]["title"] == "Tracer la courbe.");
    CHECK(r[0]["agent"] == "01 Code");
    CHECK(r[0]["state"] == "réussie");
    CHECK(r[0]["sentAt"] == 1000);
    CHECK(r[0]["doneAt"] == 1100);
    CHECK(r[0]["cycle"] == 1);
    CHECK(r[0]["files"] == nlohmann::json::array({"sortie/courbe.svg"}));
    CHECK(r[0].dump().find("très complet") == std::string::npos);

    const uint64_t written = taskHistoryRevision();
    o.tick(h);
    Orchestrator again;
    again.fromJson(o.toJson());
    again.taskHistoryFile = file;
    again.tick(h);
    CHECK(rows(file).size() == 1);
    CHECK(taskHistoryRevision() == written);

    // Arrêt de l'application entre l'écriture et la sauvegarde : la ligne est retrouvée, pas ajoutée.
    for (auto& t : again.tasks) t.traced = false;
    again.tick(h);
    CHECK(rows(file).size() == 1);

    // Une tâche lue du fichier donne un groupe « tâche » dans l'historique des résultats.
    ArtifactSortInput in;
    in.project = "/projet";
    Artifact a;
    a.path = "/projet/sortie/courbe.svg";
    a.kind = ArtifactKind::Vector;
    a.mtime = 1050;
    const auto groups = artifactHistory(sortArtifacts({a}, in), readTaskHistory(file), in);
    REQUIRE(groups.size() == 1);
    CHECK(groups[0].task);
    CHECK(groups[0].title == "Tracer la courbe.");
    CHECK(groups[0].agent == "01 Code");
}

TEST_CASE("historique des tâches : échec et interruption") {
    TempDir tmp("desk_taches_echec");
    const fs::path file = tmp.dir / kTaskHistoryFile;
    Host h;
    Orchestrator o;
    startTwo(o, h, file);
    h.convs["01 Code"].exists = false;  // conversation fermée avant la fin
    o.tick(h);
    REQUIRE(rows(file).size() == 1);
    CHECK(rows(file)[0]["state"] == "échec");
    o.interruptAll(h);
    auto r = rows(file);
    REQUIRE(r.size() == 2);
    CHECK(r[1]["agent"] == "02 Essais");
    CHECK(r[1]["state"] == "interrompue");
    o.tick(h);
    CHECK(rows(file).size() == 2);
    CHECK(rows(file)[1]["state"] == "interrompue");
}

TEST_CASE("historique des tâches : ligne abîmée ignorée, fichier borné") {
    TempDir tmp("desk_taches_borne");
    const fs::path file = tmp.dir / kTaskHistoryFile;
    std::string content = "{abîmée\n{\"v\":99,\"title\":\"futur\"}\n[1]\n";
    for (int i = 1; i <= (int)kTaskHistoryMax; ++i)
        content += "{\"v\":1,\"id\":" + std::to_string(i) + ",\"title\":\"t\",\"sentAt\":" + std::to_string(i) +
                   ",\"doneAt\":" + std::to_string(i) + "}\n";
    REQUIRE(util::writeFileAtomic(file, content));
    CHECK(readTaskHistory(file).size() == kTaskHistoryMax);

    TaskRecord rec;
    rec.id = 5000;
    rec.title = "récente";
    rec.sentAt = rec.doneAt = 5000;
    REQUIRE(recordTask(file, rec));
    CHECK(rows(file).size() == kTaskHistoryMax);
    const auto read = readTaskHistory(file);
    REQUIRE(read.size() == kTaskHistoryMax);
    CHECK(read.front().title == "récente");
    CHECK(read.back().doneAt == 2);
}

TEST_CASE("historique des tâches : écriture impossible sans conséquence") {
    TempDir tmp("desk_taches_refus");
    REQUIRE(util::writeFileAtomic(tmp.dir / "fichier", "x"));
    const fs::path file = tmp.dir / "fichier" / kTaskHistoryFile;  // le parent n'est pas un dossier
    CHECK_FALSE(recordTask(file, TaskRecord{}));
    Host h;
    Orchestrator o;
    startTwo(o, h, file);
    h.answer("01 Code", "Fait.");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);  // le compte rendu part au cerveau comme d'habitude
    CHECK(readTaskHistory(file).empty());
}
