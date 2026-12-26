#!/usr/bin/env python3
"""Essai de bout en bout des orchestrations simultanées : vraie application (mac-debug), faux `claude`.

    python3 docs/refonte/banc-multi/banc.py            tous les scénarios
    python3 docs/refonte/banc-multi/banc.py a f        seulement ceux-là
    python3 docs/refonte/banc-multi/banc.py --capture _captures/refonte/banc-deux.png

Tout vit dans un dossier temporaire (données, projets, dépôts, HOME). Le banc refuse de démarrer si le faux
`claude` n'est pas celui que l'application lancera, ou si un dossier n'est pas temporaire. Résultats lus dans les
fichiers produits ; aucune souris.
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
APP = os.path.join(ROOT, "build", "mac-debug", "ClaudeDesk")
MARK = "FAUX-CLAUDE-BANC"


class Failure(Exception):
    pass


def check(cond, what):
    if not cond:
        raise Failure(what)


def read_json(path, default=None):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def write_json(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(value, f, indent=2, ensure_ascii=False)


FAUX_GH = """import json, os, sys
state = os.environ.get("BANC_ETAT", "")
with open(os.path.join(state, "gh.log"), "a") as f:
    f.write(json.dumps(sys.argv[1:]) + "\\n")
with open(os.path.join(state, "gh.json")) as f:
    end = json.load(f)
print(json.dumps([{"name": "tests", "status": "completed", "conclusion": end,
                   "url": "https://github.com/banc/essai/actions/runs/1"}]))
"""


class Bench:
    def __init__(self, name, **behaviour):
        """behaviour : projet -> dict écrit dans banc.json de son dépôt."""
        self.tmp = os.path.realpath(tempfile.mkdtemp(prefix="banc-%s-" % name))
        self.data = os.path.join(self.tmp, "data")
        self.ws = os.path.join(self.tmp, "ws")
        self.home = os.path.join(self.tmp, "home")
        self.state = os.path.join(self.tmp, "etat")
        self.claude = os.path.join(self.tmp, "bin", "claude")
        self.runs = 0
        os.makedirs(os.path.dirname(self.claude))
        os.makedirs(self.state)
        os.makedirs(self.home)
        with open(os.path.join(HERE, "faux_claude.py"), encoding="utf-8") as f:
            source = f.read()
        with open(self.claude, "w", encoding="utf-8") as f:
            f.write("#!%s\n" % sys.executable + source.split("\n", 1)[1])
        os.chmod(self.claude, 0o755)
        # Faux `gh` pour tous les scénarios : le vrai n'est jamais appelé.
        self.gh = os.path.join(self.tmp, "bin", "gh")
        with open(self.gh, "w", encoding="utf-8") as f:
            f.write("#!%s\n" % sys.executable + FAUX_GH)
        os.chmod(self.gh, 0o755)
        # L'application met devant le PATH le premier dossier qui a cmake ET ninja (Homebrew, avec son vrai gh) :
        # ces deux leurres font que ce dossier est celui du banc.
        for name in ("cmake", "ninja"):
            path = os.path.join(self.tmp, "bin", name)
            with open(path, "w") as f:
                f.write("#!/bin/sh\nexit 1\n")
            os.chmod(path, 0o755)
        with open(os.path.join(self.home, ".profile"), "w") as f:  # l'application reprend le PATH du shell
            f.write("export PATH='%s':\"$PATH\"\n" % os.path.dirname(self.claude))
        with open(os.path.join(self.home, ".gitconfig"), "w") as f:
            f.write("[user]\n\tname = Banc\n\temail = banc@example.invalid\n")
        self.repos = {}
        for project in ("Alpha", "Beta"):
            repo = os.path.join(self.tmp, "depot-" + project.lower())
            write_json(os.path.join(repo, "banc.json"), behaviour.get(project, {}))
            self.git(repo, "init", "-q")
            self.git(repo, "add", "-A")
            self.git(repo, "commit", "-qm", "depart")
            self.repos[project] = repo
            self.project(project, repo)
        write_json(os.path.join(self.data, "settings.json"),
                   {"claudeExe": self.claude, "launchCount": 20, "tutorialSeen": True, "notifyOnFinish": False})

    def git(self, repo, *args):
        subprocess.run(["git", "-C", repo, *args], check=True, env=self.env(), stdout=subprocess.DEVNULL)

    def project(self, name, repo):
        folder = os.path.join(self.ws, name)
        write_json(os.path.join(folder, "_dossier.json"), {"kind": "project", "cwd": repo})
        for agent in ("01 Code", "02 Docs"):
            os.makedirs(os.path.join(folder, agent), exist_ok=True)

    def env(self):
        return {"HOME": self.home, "PATH": os.path.dirname(self.claude) + ":/usr/bin:/bin:/usr/sbin:/sbin",
                "SHELL": "/bin/sh", "LANG": "fr_FR.UTF-8", "BANC_ETAT": self.state, "TMPDIR": tempfile.gettempdir(),
                "GIT_ALLOW_PROTOCOL": "file",  # aucun envoi ne peut sortir de la machine
                "GH_CONFIG_DIR": os.path.join(self.home, "gh")}  # aucun compte GitHub

    def guard(self):
        tmproot = os.path.realpath(tempfile.gettempdir()) + os.sep
        for path in (self.data, self.ws, self.home, self.claude, *self.repos.values()):
            check(os.path.realpath(path).startswith(tmproot), "dossier non temporaire : " + path)
        exe = read_json(os.path.join(self.data, "settings.json"), {}).get("claudeExe", "")
        check(exe == self.claude, "settings.json ne désigne pas le faux claude : " + repr(exe))
        with open(exe, encoding="utf-8") as f:
            check(MARK in f.read(), "le programme désigné n'est pas le faux claude : " + exe)
        check(os.access(exe, os.X_OK), "faux claude non exécutable")
        check(shutil.which("claude", path=self.env()["PATH"]) == self.claude, "un autre claude passe avant dans PATH")
        found = subprocess.run(["/bin/sh", "-l", "-i", "-c", "command -v gh"], env=self.env(), capture_output=True,
                               text=True, stdin=subprocess.DEVNULL).stdout.strip().splitlines()
        check(found[-1:] == [self.gh], "un autre gh passe avant le faux : %s" % found)
        check(os.path.isfile(APP), "application mac-debug absente : cmake --build --preset mac-debug")

    def start(self, steps, *options):
        self.guard()
        self.runs += 1
        self.journal = os.path.join(self.tmp, "scenario%d.json" % self.runs)
        write_json(self.journal, steps)
        out = open(os.path.join(self.tmp, "app%d.log" % self.runs), "w")
        cmd = [APP, "--data-dir", self.data, "--workspace", self.ws, "--scenario", self.journal, *options]
        self.proc = subprocess.Popen(cmd, env=self.env(), cwd=self.tmp, stdout=out, stderr=out)
        self.journal += ".journal"
        return self

    def watch_children(self):
        """Aucun descendant de l'instance d'essai ne doit être un autre `claude` que le faux."""
        table = subprocess.run(["ps", "-A", "-o", "pid=,ppid=,command="], capture_output=True, text=True).stdout
        rows = [line.split(None, 2) for line in table.splitlines()]
        mine = {str(self.proc.pid)}
        for _ in range(4):
            mine |= {r[0] for r in rows if len(r) == 3 and r[1] in mine}
        for r in rows:
            if len(r) != 3 or r[0] not in mine or r[0] == str(self.proc.pid):
                continue
            for word in r[2].split()[:2]:
                if os.path.basename(word) == "claude" and word != self.claude:
                    self.kill()
                    raise Failure("un autre claude a été lancé : " + r[2])

    def lines(self):
        try:
            with open(self.journal, encoding="utf-8") as f:
                return [json.loads(line) for line in f if line.strip()]
        except OSError:
            return []

    def wait_until(self, cond, what, timeout=90):
        end = time.time() + timeout
        while time.time() < end:
            self.watch_children()
            if cond():
                return
            check(self.proc.poll() is None or cond(), "application fermée avant : " + what)
            time.sleep(0.25)
        self.kill()
        raise Failure("délai dépassé : " + what)

    def wait_exit(self, timeout=120):
        end = time.time() + timeout
        while self.proc.poll() is None:
            if time.time() > end:
                self.kill()
                raise Failure("l'application ne s'est pas fermée")
            self.watch_children()
            time.sleep(0.25)
        check(self.proc.returncode == 0, "code de sortie %s" % self.proc.returncode)
        errors = [line["erreur"] for line in self.lines() if "erreur" in line]
        check(not errors, "scénario : " + "; ".join(errors))

    def kill(self):
        """Uniquement l'instance d'essai, par son PID."""
        if self.proc.poll() is None:
            os.kill(self.proc.pid, signal.SIGKILL)
            self.proc.wait()

    def saved(self, project):
        return read_json(os.path.join(self.ws, project, "_orchestrateur.json"), {})

    def step(self, key, value):
        for line in self.lines():
            if line.get(key) == value:
                return line
        return None

    def calls(self):
        with open(os.path.join(self.state, "appels.log"), encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def overlap(self):
        """Secondes pendant lesquelles des agents des deux dépôts travaillaient en même temps."""
        spans, started = {}, {}
        for c in self.calls():
            if c.get("role") != "agent":
                continue
            if c["tour"] == "debut":
                started[c["session"]] = c["t"]
            elif c["session"] in started:
                spans.setdefault(c["cwd"].split(".agents/")[0], []).append((started.pop(c["session"]), c["t"]))
        groups = list(spans.values())
        if len(groups) < 2:
            return 0.0
        return max(0.0, max(min(b, d) - max(a, c) for a, b in groups[0] for c, d in groups[1]))

    def cleanup(self):
        shutil.rmtree(self.tmp, ignore_errors=True)


def launch(project, **extra):
    return dict({"lancer": project, "objectif": "Essai " + project}, **extra)


def finished(project):
    return {"attendre": project, "jusqua": "termine"}


def states(bench):
    return "Alpha=%s Beta=%s" % (bench.saved("Alpha").get("state"), bench.saved("Beta").get("state"))


def both_finished(bench):
    for p in ("Alpha", "Beta"):
        s = bench.saved(p)
        check(s.get("state") == "finished", "%s : état %s" % (p, s.get("state")))
        check(len([t for t in s.get("tasks", []) if t.get("done")]) == 2, p + " : deux tâches finies attendues")


def scenario_a():
    b = Bench("a", Alpha={"delai_agent": 3}, Beta={"delai_agent": 3})
    b.start([launch("Alpha"), launch("Beta"), finished("Alpha"), finished("Beta"), {"fin": True}]).wait_exit()
    both_finished(b)
    check(b.overlap() > 1, "les agents des deux projets ne se sont pas recouverts")
    return b, "%s ; 2+2 tâches finies ; agents des deux projets ensemble %.1f s" % (states(b), b.overlap())


def scenario_b():
    b = Bench("b", Alpha={"question": True}, Beta={"delai_agent": 2})
    b.start([launch("Alpha"), launch("Beta"), {"attendre": "Alpha", "jusqua": "question"}, finished("Beta"),
             {"pause": 1}, {"attendre": "Alpha", "jusqua": "question"}, {"repondre": "Alpha", "texte": "Oui"},
             finished("Alpha"), {"fin": True}])
    b.wait_exit()
    during = [o for line in b.lines() if line.get("attendre") == "Beta" for o in line["orchestrations"]]
    alpha = next(o for o in during if o["projet"] == "Alpha")
    check(alpha["questions"] == 1, "Alpha ne posait plus sa question quand Beta a fini")
    check(b.step("repondre", "Alpha")["ok"], "réponse refusée")
    both_finished(b)
    history = b.saved("Alpha").get("qaHistory", [])
    check(history and history[-1].get("a") == "Oui", "réponse absente de qaHistory")
    check(not b.saved("Beta").get("qaHistory"), "Beta a reçu une réponse")
    return b, "Beta finie avec questions(Alpha)=1 ; qaHistory Alpha=« Oui », Beta vide ; %s" % states(b)


def scenario_c():
    b = Bench("c", Alpha={"delai_agent": 4})
    b.project("Gamma", b.repos["Alpha"])
    b.start([launch("Alpha"), {"attendre": "Alpha", "jusqua": "travail"}, launch("Gamma"), finished("Alpha"),
             {"fin": True}]).wait_exit()
    refusal = b.step("lancer", "Gamma")
    check(refusal and not refusal["ok"] and refusal["raison"], "Gamma n'a pas été refusé avec une raison")
    gamma = b.saved("Gamma")
    check(gamma.get("state", "idle") == "idle" and not gamma.get("tasks"), "Gamma a travaillé")
    check(b.saved("Alpha").get("state") == "finished", "Alpha n'a pas fini")
    return b, "ok=false, raison=« %s » ; Gamma sans tâche" % refusal["raison"]


def resume_and_finish(b):
    b.start([{"attendre": "Alpha", "jusqua": "actif"}, {"attendre": "Beta", "jusqua": "actif"}, finished("Alpha"),
             finished("Beta"), {"fin": True}]).wait_exit()


def working_on_both(b):
    b.start([launch("Alpha"), launch("Beta"), {"attendre": "Alpha", "jusqua": "travail"},
             {"attendre": "Beta", "jusqua": "travail"}], "--close", "sauver", "--after", "6")


def scenario_d():
    b = Bench("d", Alpha={"delai_agent": 12}, Beta={"delai_agent": 12})
    working_on_both(b)
    b.wait_exit()
    for p in ("Alpha", "Beta"):
        s = b.saved(p)
        check(s.get("state") == "paused" and s.get("resumeOnLaunch") is True,
              "%s après fermeture : %s, resumeOnLaunch=%s" % (p, s.get("state"), s.get("resumeOnLaunch")))
    opened = read_json(os.path.join(b.data, "settings.json")).get("openOrchestrations", [])
    check(len(opened) == 2, "openOrchestrations : %s" % opened)
    before = "paused+resumeOnLaunch ×2, openOrchestrations=2"
    for p in ("Alpha", "Beta"):  # agents courts à la reprise
        write_json(os.path.join(b.repos[p], "banc.json"), {"delai_agent": 1})
    resume_and_finish(b)
    both_finished(b)
    return b, "fermeture : %s ; relance sans clic : %s" % (before, states(b))


def scenario_e():
    """« Laisser finir » : les tâches parties vont à leur terme, aucune autre ne part, puis l'application sort seule."""
    b = Bench("e", Alpha={"delai_agent": 8}, Beta={"delai_agent": 8})
    started = time.time()
    b.start([launch("Alpha"), launch("Beta")], "--close", "fond", "--after", "5")
    b.wait_exit()
    elapsed = time.time() - started
    turns = [c["tour"] for c in b.calls() if c.get("role") == "agent"]
    check(turns.count("debut") > 0 and turns.count("debut") == turns.count("fin"),
          "tâches parties %d, finies %d" % (turns.count("debut"), turns.count("fin")))
    done = 0
    for p in ("Alpha", "Beta"):
        s = b.saved(p)
        check(s.get("state") == "paused" and not s.get("resumeOnLaunch"),
              "%s : %s, resumeOnLaunch=%s" % (p, s.get("state"), s.get("resumeOnLaunch")))
        done += len([t for t in s.get("tasks", []) if t.get("done")])
    check(done == turns.count("fin"), "%d tâches enregistrées finies pour %d" % (done, turns.count("fin")))
    check(elapsed > 8, "fermée avant la fin des agents (%.1f s)" % elapsed)
    return b, "sortie seule, code 0, après %.1f s ; %d tâches parties = %d finies et enregistrées ; %s" % (
        elapsed, done, done, states(b))


def scenario_f():
    b = Bench("f", Alpha={"delai_agent": 12}, Beta={"delai_agent": 12})
    b.start([launch("Alpha"), launch("Beta"), {"attendre": "Alpha", "jusqua": "travail"},
             {"attendre": "Beta", "jusqua": "travail"}])
    b.wait_until(lambda: b.step("attendre", "Beta") is not None, "les deux au travail")
    b.wait_until(lambda: all(b.saved(p).get("state") == "working" for p in ("Alpha", "Beta")),
                 "les deux enregistrées au travail", 30)
    pid = b.proc.pid
    b.kill()
    crashed = states(b)
    opened = read_json(os.path.join(b.data, "settings.json")).get("openOrchestrations", [])
    check(len(opened) == 2, "openOrchestrations après plantage : %s" % opened)
    for p in ("Alpha", "Beta"):
        write_json(os.path.join(b.repos[p], "banc.json"), {"delai_agent": 1})
    b.start([{"pause": 2}, {"reprendre": "Alpha"}, {"reprendre": "Beta"}, finished("Alpha"), finished("Beta"),
             {"fin": True}]).wait_exit()
    for p in ("Alpha", "Beta"):
        check(b.step("reprendre", p)["ok"], p + " : reprise refusée, " + b.step("reprendre", p)["raison"])
    first = b.step("reprendre", "Alpha")["orchestrations"]
    check(len(first) == 2, "relance : %d orchestrations rechargées" % len(first))
    reasons = [o["pause"] for o in b.step("reprendre", "Alpha")["orchestrations"] if o["projet"] == "Beta"]
    check(reasons and "Reprendre" in reasons[0], "Beta relue sans raison de pause : %s" % reasons)
    both_finished(b)
    return b, "PID %d tué avec %s ; relance : 2 rechargées en pause avec raison, puis %s" % (pid, crashed, states(b))


def scenario_g():
    b = Bench("g", Alpha={"delai_agent": 2})
    budget = {"part": 0.35, "plafond": 0.8, "cycles": 7, "parallele": 2}
    b.start([launch("Alpha", budget=budget), finished("Alpha"), {"fin": True}]).wait_exit()
    saved = b.saved("Alpha").get("settings", {})
    got = {k: saved.get(k) for k in ("sessionShare", "usagePause", "maxCycles", "maxParallel")}
    check(got == {"sessionShare": 0.35, "usagePause": 0.8, "maxCycles": 7, "maxParallel": 2}, "lu : %s" % got)
    return b, "relu : %s" % json.dumps(got)


VERIF = """import os, sys, time
start = time.time()
time.sleep(4)
with open(sys.argv[1], "a") as f:
    f.write("%s %.3f %.3f\\n" % (os.getcwd(), start, time.time()))
"""


def git_out(repo, *args):
    return subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True, check=True).stdout.split()


def scenario_h():
    """Isolation : un worktree par agent, fusion dans l'orch/integration de chaque dépôt, une vérification à la fois."""
    b = Bench("h", Alpha={"delai_agent": 2, "fichier": True}, Beta={"delai_agent": 2, "fichier": True})
    script, log = os.path.join(b.tmp, "verif.py"), os.path.join(b.state, "verifs.log")
    with open(script, "w") as f:
        f.write(VERIF)
    command = "'%s' '%s' '%s'" % (sys.executable, script, log)
    settings = {"isolation": True, "verification": command}
    # Le faux cerveau dit « terminé » dès que les deux agents ont répondu : la 2e fusion est alors encore en file.
    b.start([launch("Alpha", reglages=settings), launch("Beta", reglages=settings),
             {"attendre": "Alpha", "jusqua": "integre"}, {"attendre": "Beta", "jusqua": "integre"},
             {"fin": True}]).wait_exit(150)
    both_finished(b)
    merged = {}
    for p, other in (("Alpha", "beta"), ("Beta", "alpha")):
        files = [f for f in git_out(b.repos[p], "ls-tree", "-r", "--name-only", "orch/integration")
                 if f.startswith("travail-")]
        check(len(files) == 2, "%s : fichiers dans orch/integration : %s" % (p, files))
        check(not [f for f in files if other in f], "%s contient le travail de l'autre : %s" % (p, files))
        every = git_out(b.repos[p], "log", "--all", "--name-only", "--format=")
        check(not [f for f in every if f.startswith("travail-") and other in f],
              "%s : travail de l'autre dépôt dans l'historique" % p)
        check(not git_out(b.repos[p], "status", "--porcelain"), p + " : dépôt principal modifié")
        merged[p] = len(files)
    with open(log) as f:
        spans = sorted((float(a), float(z), cwd) for cwd, a, z in (line.rsplit(" ", 2) for line in f.read().splitlines()))
    check({"alpha" in s[2] for s in spans} == {True, False}, "vérifications : %s" % spans)
    gaps = [n[0] - p[1] for p, n in zip(spans, spans[1:])]
    check(min(gaps) >= 0, "deux vérifications en même temps : %s" % spans)
    t0 = spans[0][0]
    times = ", ".join("%s %.1f-%.1f" % ("Alpha" if "alpha" in c else "Beta", a - t0, z - t0) for a, z, c in spans)
    return b, "orch/integration : %d fichiers Alpha, %d Beta, aucun croisé ; vérifications (s) %s ; %s" % (
        merged["Alpha"], merged["Beta"], times, states(b))


def scenario_i():
    """Limite de 5 h du compte : pause d'usage des deux, reprise seule ; la pause demandée par l'utilisateur tient."""
    limited = {"delai_agent": 3, "limite": {"dans": 6}}
    b = Bench("i", Alpha=limited, Beta=limited)
    gamma = os.path.join(b.tmp, "depot-gamma")
    write_json(os.path.join(gamma, "banc.json"), {"delai_agent": 1})
    b.git(gamma, "init", "-q")
    b.git(gamma, "add", "-A")
    b.git(gamma, "commit", "-qm", "depart")
    b.repos["Gamma"] = gamma
    b.project("Gamma", gamma)
    started = time.time()
    b.start([launch("Gamma"), {"pauser": "Gamma"}, launch("Alpha"), launch("Beta"),
             {"attendre": "Alpha", "jusqua": "usage"}, {"attendre": "Beta", "jusqua": "usage"},
             finished("Alpha"), finished("Beta"), {"pause": 3}, {"fin": True}]).wait_exit(150)
    elapsed = time.time() - started
    seen = [o for line in b.lines() if line.get("attendre") == "Beta" and line["jusqua"] == "usage"
            for o in line["orchestrations"]]
    paused = {o["projet"]: o["pause"] for o in seen if o["projet"] != "Gamma"}
    check(all("limite" in v for v in paused.values()) and len(paused) == 2, "pauses : %s" % paused)
    both_finished(b)
    refused = [c for c in b.calls() if c.get("tour") == "refuse" and c["role"] == "agent"]
    check(len({c["cwd"] for c in refused}) == 2, "les agents des deux projets devaient être refusés : %s" % refused)
    for p in ("Alpha", "Beta"):  # un tour refusé n'est pas un travail fait
        bad = [t for t in b.saved(p)["tasks"] if t.get("failed") or "session limit" in t.get("report", "")]
        check(not bad, "%s : tâche close sur le refus : %s" % (p, bad))
    until = read_json(os.path.join(b.state, "limite.json"))
    early = [c for c in b.calls() if c.get("tour") == "debut" and until - 4 < c["t"] < until
             and "gamma" not in c["cwd"]]
    check(not early, "des tours sont repartis avant la réinitialisation : %s" % early)
    after = [c for c in b.calls() if c.get("tour") == "debut" and c["t"] > until]
    check(after and not [c for c in after if "gamma" in c["cwd"]], "Gamma est repartie, ou personne")
    g = b.saved("Gamma")
    check(g.get("state") == "paused" and not g.get("resumeOnLaunch"), "Gamma : %s" % g.get("state"))
    return b, "Alpha et Beta en usagePause, puis finished après %.0f s (reprise %.0f s après la réinitialisation) ; " \
        "Gamma reste paused" % (elapsed, min(c["t"] for c in after) - until)


def scenario_j():
    """Autorisations : chaque demande porte son projet, accepter l'une ne débloque pas l'autre."""
    asking = {"delai_agent": 1, "autorisation": True}
    b = Bench("j", Alpha=asking, Beta=asking)
    ask = {"autorisations": "ask"}
    b.start([launch("Alpha", reglages=ask), launch("Beta", reglages=ask),
             {"attendre": "Alpha", "jusqua": "autorisation"}, {"attendre": "Beta", "jusqua": "autorisation"},
             {"demandes": True}, {"autoriser": "Alpha"}, {"pause": 4}, {"demandes": True}, {"autoriser": "Beta"},
             finished("Alpha"), finished("Beta"), {"fin": True}]).wait_exit()
    shown = [line["demandes"] for line in b.lines() if "demandes" in line and "autoriser" not in line]
    for p in ("Alpha", "Beta"):
        check([r["commande"] for r in shown[0][p]] == ["echo depot-" + p.lower()],
              "%s : demandes %s" % (p, shown[0][p]))
    check(shown[1]["Alpha"] == [] and len(shown[1]["Beta"]) == 1, "après accord à Alpha : %s" % shown[1])
    check(b.step("autoriser", "Alpha")["acceptees"] == 1 and b.step("autoriser", "Beta")["acceptees"] == 1,
          "nombre d'accords")
    asked = {c["demande"]: c["commande"] for c in b.calls() if "demande" in c}
    replies = {asked[c["reponse_demande"]]: c for c in b.calls() if "reponse_demande" in c}
    check(len(asked) == 2 and all(r["decision"] == "allow" for r in replies.values()) and len(replies) == 2,
          "réponses : %s" % replies)
    gap = replies["echo depot-beta"]["t"] - replies["echo depot-alpha"]["t"]
    check(gap >= 3.5, "Beta débloquée %.1f s après Alpha" % gap)
    both_finished(b)
    return b, "Alpha « echo depot-alpha », Beta « echo depot-beta » ; après accord à Alpha, Beta attend encore " \
        "(réponse %.1f s plus tard) ; %s" % (gap, states(b))


def scenario_k():
    """Refus d'outil : un Bash refusé par le CLI (erreur + permission_denials, même id) donne un seul outil_refuse,
    acteur et outil corrects, secret absent du journal, tâche terminée."""
    b = Bench("k", Alpha={"delai_agent": 1, "refus": True})
    b.start([launch("Alpha"), finished("Alpha"), {"fin": True}]).wait_exit()
    journal = os.path.join(b.ws, "Alpha", "_frictions.jsonl")
    raw = ""
    if os.path.isfile(journal):
        with open(journal, encoding="utf-8") as f:
            raw = f.read()
    check("FAUXSECRET123" not in raw, "secret présent dans le journal des frictions")
    events = [json.loads(line) for line in raw.splitlines() if line.strip()]
    refusals = [e for e in events if e.get("type") == "outil_refuse"]
    sent = [c for c in b.calls() if "refus" in c]
    check(len(sent) == 1, "appels refusés envoyés par le faux agent : %d" % len(sent))
    check(len(refusals) == 1, "outil_refuse : %d (attendu 1) ; types %s" % (
        len(refusals), sorted({e.get("type") for e in events})))
    e = refusals[0]
    agents = {t.get("agent") for t in b.saved("Alpha").get("tasks", [])}
    check(e.get("acteur") in agents and e.get("acteur") != "cerveau", "acteur : %r (agents %s)" % (e.get("acteur"), agents))
    check(e.get("cible") == "Bash", "outil : %r" % e.get("cible"))
    check(e.get("raison") == "règle du projet", "raison : %r" % e.get("raison"))
    check("***" in e.get("extrait", "") and "FAUXSECRET123" not in e.get("extrait", ""), "extrait : %r" % e.get("extrait"))
    check(b.saved("Alpha").get("state") == "finished", "Alpha : %s" % b.saved("Alpha").get("state"))
    return b, "un outil_refuse : acteur %s, outil Bash, raison « %s », extrait « %s » ; secret absent du fichier ; %s" % (
        e["acteur"], e["raison"], e["extrait"], states(b))


def preset(b, project, **settings):
    """Réglages enregistrés avant le lancement, pour ceux que « reglages » du scénario ne sait pas poser."""
    write_json(os.path.join(b.ws, project, "_orchestrateur.json"), {"version": 5, "settings": settings})


def turns(b, role, moment="debut"):
    return [c for c in b.calls() if c.get("role") == role and c.get("tour") == moment]


def commit_all(b, repo, message):
    b.git(repo, "add", "-A")
    b.git(repo, "commit", "-qm", message)


def scenario_q():
    """Dossier de travail non versionné, dépôt dans un sous-dossier (« Dossier du dépôt »)."""
    b = Bench("q")
    parent = os.path.join(b.tmp, "projet-parent")
    depot = os.path.join(parent, "depot")
    write_json(os.path.join(parent, "banc.json"), {"depot": "depot"})
    write_json(os.path.join(depot, "banc.json"), {"delai_agent": 2, "fichier": True})
    b.git(depot, "init", "-q")
    commit_all(b, depot, "depart")
    b.repos["Alpha"] = depot
    b.project("Alpha", parent)
    preset(b, "Alpha", repoDir="depot")
    b.start([launch("Alpha", reglages={"isolation": True, "verification": "true"}),
             {"attendre": "Alpha", "jusqua": "integre"}, {"fin": True}]).wait_exit()
    saved = b.saved("Alpha")
    check(saved.get("state") == "finished" and saved.get("settings", {}).get("repoDir") == "depot",
          "Alpha : %s, repoDir=%r" % (saved.get("state"), saved.get("settings", {}).get("repoDir")))
    files = [f for f in git_out(depot, "ls-tree", "-r", "--name-only", "orch/integration") if f.startswith("travail-")]
    check(len(files) == 2, "fichiers fusionnés dans le dépôt : %s" % files)
    count = int(git_out(depot, "rev-list", "--count", "orch/integration")[0])
    check(count >= 3, "commits dans orch/integration : %d" % count)
    check(not os.path.exists(os.path.join(parent, ".git")), "le dossier parent est devenu un dépôt")
    return b, "2 tâches commitées et fusionnées dans projet-parent/depot (%d commits) ; parent sans .git" % count


def publication(name, conclusion, refuse=False):
    """Projet Alpha relié à un dépôt nu local sous une adresse GitHub (insteadOf), avec un commit à publier."""
    b = Bench(name, Alpha={"pousser": True, "delai_agent": 1})
    repo, bare, url = b.repos["Alpha"], os.path.join(b.tmp, "distant.git"), "https://github.com/banc/essai.git"
    b.git(b.tmp, "init", "-q", "--bare", bare)
    with open(os.path.join(b.home, ".gitconfig"), "a") as f:
        f.write('[url "%s"]\n\tinsteadOf = %s\n' % (bare, url))
    b.git(repo, "remote", "add", "origin", url)
    b.git(repo, "push", "-qu", "origin", "HEAD")
    with open(os.path.join(repo, "notes.txt"), "w") as f:
        f.write("à publier\n")
    commit_all(b, repo, "notes")
    if refuse:
        hook = os.path.join(bare, "hooks", "pre-receive")
        with open(hook, "w") as f:
            f.write("#!/bin/sh\necho 'BRANCHE-PROTEGEE : envoi interdit' >&2\nexit 1\n")
        os.chmod(hook, 0o755)
    write_json(os.path.join(b.state, "gh.json"), conclusion)
    preset(b, "Alpha", publish="auto")
    b.bare = bare
    return b


def gh_calls(b):
    try:
        with open(os.path.join(b.state, "gh.log")) as f:
            return [json.loads(line) for line in f]
    except OSError:
        return []


def scenario_r():
    """Publication : envoi puis CI verte ; CI rouge signalée au cerveau ; envoi refusé, raison affichée."""
    proofs = []
    for name, conclusion, state, heard in (("r-verte", "success", 2, "tests en ligne réussis"),
                                           ("r-rouge", "failure", 3, "tests en ligne en échec")):
        b = publication(name, conclusion)
        # Un succès n'est conclu que 2 min après l'envoi : plus que l'attente d'une étape du scénario.
        settle = [{"pause": 60}] if conclusion == "success" else []
        b.start([launch("Alpha"), *settle, finished("Alpha"), {"fin": True}]).wait_exit(240)
        sha = git_out(b.repos["Alpha"], "rev-parse", "HEAD")[0]
        check(git_out(b.bare, "rev-parse", "HEAD") == [sha], name + " : le distant n'a pas la version")
        pub = b.saved("Alpha").get("publishRequest", {})
        check(pub.get("sha") == sha and pub.get("ci", {}).get("state") == state, "%s : publication %s" % (name, pub))
        calls = gh_calls(b)
        check(calls and sha in calls[0] and "banc/essai" in calls[0], "%s : appels à gh %s" % (name, calls))
        told = [c["texte"] for c in turns(b, "cerveau") if heard in c["texte"]]
        check(len(told) == 1, "%s : « %s » dit %d fois au cerveau" % (name, heard, len(told)))
        if state == 3:
            check("actions/runs/1" in told[0], "lien de l'exécution absent : " + told[0])
        proofs.append("%s %s : %s" % (name[2:], sha[:8], heard))
        b.cleanup()

    b = publication("r-refus", "success", refuse=True)
    shot = os.path.join(os.environ.get("BANC_CAPTURES") or b.tmp, "r-refus.bmp")
    b.start([launch("Alpha"), finished("Alpha"), {"cliquer": "Détails", "delai": 20}, {"pause": 1},
             {"capture": shot}, {"pause": 1}, {"fin": True}], "--size", "1280x800", "--panel", "dashboard").wait_exit()
    pub = b.saved("Alpha").get("publishRequest", {})
    check(pub.get("state") == 5 and "BRANCHE-PROTEGEE" in pub.get("detail", ""), "refus : %s" % pub)
    check(git_out(b.bare, "rev-list", "--count", "HEAD") == ["1"], "le distant a changé malgré le refus")
    check(any("BRANCHE-PROTEGEE" in c["texte"] for c in turns(b, "cerveau")), "raison jamais dite au cerveau")
    check(not gh_calls(b), "tests en ligne suivis après un refus")
    return b, "%s ; refus : raison dans la carte (« Détails ») et au cerveau, distant inchangé" % " ; ".join(proofs)


def scenario_s():
    """Message glissé pendant un outil : avertissement à 100 k, un seul `result`, l'agent redevient libre."""
    b = Bench("s", Alpha={"delai_agent": 1, "glisse": "GLISSE", "tours": [
        [["01 Code", "Compiler. GLISSE"], ["02 Docs", "Écris une ligne."]], [["01 Code", "Une autre ligne."]]]})
    preset(b, "Alpha", contextRotation=False)
    b.start([launch("Alpha"), finished("Alpha"), {"fin": True}]).wait_exit()
    slipped = [c for c in b.calls() if "glisse" in c]
    check(len(slipped) == 1 and slipped[0]["uuid"] and "100 k jetons" in slipped[0]["glisse"],
          "avertissements glissés : %s" % [c.get("glisse") for c in slipped])
    done = [c for c in turns(b, "agent", "fin") if c["session"] == slipped[0]["session"]]
    check(len(done) == 2, "tâches finies par l'agent averti : %d (attendu 2)" % len(done))
    check(b.saved("Alpha").get("state") == "finished", "Alpha : %s" % b.saved("Alpha").get("state"))
    return b, "un avertissement « 100 k jetons » avec uuid ; l'agent finit, puis prend et finit une 2e tâche"


def scenario_t():
    """@@ACCES : rien sans accord ; refus transmis ; accord : lecture seule de ce fichier."""
    b = Bench("t", Alpha={"acces": "../hors-alpha/reference.txt", "delai_agent": 1},
              Beta={"acces": "../hors-beta/reference.txt", "delai_agent": 1})
    for p in ("alpha", "beta"):
        path = os.path.join(b.tmp, "hors-" + p, "reference.txt")
        os.makedirs(os.path.dirname(path))
        with open(path, "w") as f:
            f.write("référence\n")
    target = os.path.join(b.tmp, "hors-beta", "reference.txt")

    def decide(project, button):
        return [launch(project), {"voir": button, "delai": 40}, {"pause": 5}, {"cliquer": button, "delai": 10},
                finished(project)]

    b.start([*decide("Alpha", "Refuser"), *decide("Beta", "Autoriser pour cet objectif"), {"fin": True}],
            "--size", "1280x800", "--panel", "dashboard").wait_exit()
    opened = {"alpha": [], "beta": []}  # droits de chaque lancement du cerveau
    for c in b.calls():
        a = c.get("args", [])
        if "--permission-mode" not in a or "depot-" not in c["cwd"]:
            continue
        grants = " ".join(a[i + 1] for i, x in enumerate(a[:-1]) if x in ("--add-dir", "--allowedTools"))
        opened[c["cwd"].rsplit("depot-", 1)[1]].append((c["t"], a[a.index("--permission-mode") + 1], grants))
    brain = {p: [c for c in turns(b, "cerveau") if c["cwd"].endswith("depot-" + p)] for p in opened}
    for p in opened:
        ends = [c for c in turns(b, "cerveau", "fin") if c["cwd"].endswith("depot-" + p)]
        wait = brain[p][1]["t"] - ends[0]["t"]
        check(wait >= 4, "%s : le cerveau a eu une réponse sans clic (%.1f s)" % (p, wait))
    check(not [g for g in opened["alpha"] if "hors-alpha" in g[2]], "accès ouvert malgré le refus")
    check("REFUSÉ" in brain["alpha"][1]["texte"], "refus non transmis : " + brain["alpha"][1]["texte"][:200])
    check("accordé en lecture" in brain["beta"][1]["texte"], "accord non transmis")
    early = [g for g in opened["beta"] if "hors-beta" in g[2] and g[0] < brain["beta"][0]["t"] + 4]
    check(not early, "lecture ouverte avant le clic : %s" % early)
    granted = [g for g in opened["beta"] if "Read(/%s)" % target in g[2]]
    check(granted, "aucune règle de lecture après l'accord : %s" % opened["beta"])
    for _, mode, grants in granted:
        writes = [r for r in grants.split(",") if r.startswith(("Edit", "Write", "NotebookEdit"))]
        check(mode == "dontAsk" and all(r.endswith("(docs/**)") for r in writes),
              "écriture possible : mode %s, %s" % (mode, writes))
    return b, "refus transmis, rien d'ouvert ; après accord : Read du seul fichier, mode dontAsk, écriture limitée à docs/** du projet"


def scenario_u():
    """@@CONSIGNE : enregistrée, rappelée aux conversations neuves, ne fait rien avancer seule."""
    rule = "Toujours répondre en français."
    b = Bench("u", Alpha={"consigne": rule, "cerveau_charge": 2, "delai_agent": 1})
    b.start([launch("Alpha"), finished("Alpha"), {"fin": True}]).wait_exit()
    saved = b.saved("Alpha").get("settings", {}).get("standingRules")
    check(saved == rule, "réglage enregistré : %r" % saved)
    brain = [c for c in turns(b, "cerveau") if "# Objectif" in c["texte"] or "aucune directive" in c["texte"]
             or "Consignes permanentes" in c["texte"] or "02 Docs" in c["texte"]]
    check("aucune directive" in brain[1]["texte"], "la consigne seule a fait avancer : " + brain[1]["texte"][:300])
    check(turns(b, "agent")[0]["t"] > brain[1]["t"], "un agent est parti sur la consigne seule")
    check(len({c["session"] for c in brain[:3]}) == 3, "pas de conversation neuve : %s" % [c["session"] for c in brain])
    third = brain[2]["texte"]  # la liste n'a pas changé depuis le 2e message : c'est la conversation neuve qui la vaut
    check("# Consignes permanentes de l'utilisateur\n" + rule in third, "consigne non rappelée : " + third[-600:])
    return b, "réglage « %s » ; seule : relance « aucune directive » ; rappelée dans 2 conversations neuves" % rule


def scenario_v():
    """Compte rendu intermédiaire : remis tout de suite alors qu'une tâche `apres=` attend."""
    b = Bench("v", Alpha={"delais": {"LENTE": 14, "COURTE": 2, "SUITE": 1}, "tours": [[
        ["01 Code", "Tâche LENTE."], ["02 Docs", "Tâche COURTE."], ["02 Docs | apres=01", "Tâche SUITE."]]]})
    os.makedirs(os.path.join(b.ws, "Alpha", "03 Revue"))  # un agent reste libre
    b.start([launch("Alpha"), finished("Alpha"), {"fin": True}]).wait_exit()

    def agent(mark, moment):
        for c in turns(b, "agent"):
            if mark in c["texte"]:
                if moment == "debut":
                    return c["t"]
                return min(e["t"] for e in turns(b, "agent", "fin") if e["session"] == c["session"] and e["t"] > c["t"])
        raise Failure("tâche %s jamais partie" % mark)

    report = next((c["t"] for c in turns(b, "cerveau") if "Fait : la ligne est écrite. COURTE" in c["texte"]), None)
    check(report is not None, "compte rendu court jamais remis")
    short_end, long_end = agent("COURTE", "fin"), agent("LENTE", "fin")
    check(report < long_end and report - short_end < 5,
          "remis %.1f s après la tâche courte, la longue finit à %.1f s" % (report - short_end, long_end - short_end))
    check(agent("SUITE", "debut") >= long_end, "la suite est partie avant la fin de la tâche attendue")
    check(b.saved("Alpha").get("state") == "finished", "Alpha : %s" % b.saved("Alpha").get("state"))
    return b, "remis %.1f s après la tâche courte, %.1f s avant la fin de la longue ; suite partie ensuite" % (
        report - short_end, long_end - report)


def capture(target):
    b = Bench("capture", Alpha={"delai_agent": 40}, Beta={"delai_agent": 40})
    bmp = os.path.join(b.tmp, "deux.bmp")
    b.start([launch("Alpha"), launch("Beta")], "--screenshot", bmp, "--after", "6", "--nowait", "--panel",
            "orchestrator", "--size", "1280x800")
    b.wait_exit()
    os.makedirs(os.path.dirname(os.path.abspath(target)), exist_ok=True)
    subprocess.run(["sips", "-s", "format", "png", "-Z", "1280", bmp, "--out", target], check=True,
                   stdout=subprocess.DEVNULL)
    print("capture : " + target)
    b.cleanup()


def scenario_l():
    """Tableau de bord : départ depuis le champ, « Passer », question répondue dans sa carte, autorisation accordée
    par Alt+A sur la demande de tête, puis clavier dans « Plus anciens »."""
    b = Bench("l", Alpha={"question": True, "delai_agent": 10}, Beta={"delai_agent": 1, "autorisation": True})
    shots = os.environ.get("BANC_CAPTURES") or b.tmp

    def click(label):
        return {"cliquer": label, "delai": 20}

    def shot(name):
        return [{"pause": 9}, {"capture": os.path.join(shots, name)}, {"pause": 1}]

    b.start([launch("Beta", reglages={"autorisations": "ask"}), {"attendre": "Beta", "jusqua": "autorisation"},
             click("Déléguer"), click("##feeddraft"), {"saisir": "Essai depuis le champ"}, click("Démarrer"),
             {"attendre": "Alpha", "jusqua": "question"}, *shot("fil-banc-demandes.bmp"),
             click("Passer"), {"pause": 1}, click("##free"), {"saisir": "Oui"}, click("Envoyer la réponse"),
             {"attendre": "Alpha", "jusqua": "travail"}, {"pause": 2}, {"touche": "Alt+A"},
             {"attendre": "Alpha", "jusqua": "travail"}, *shot("fil-banc-travail.bmp"),
             finished("Alpha"), finished("Beta"), {"pause": 1}, {"touche": "Escape"}, {"absent": "Ouvrir"},
             {"touche": "DownArrow"}, {"touche": "Enter"}, {"pause": 1}, {"touche": "DownArrow"}, {"touche": "Enter"},
             {"voir": "Ouvrir", "delai": 10}, {"touche": "Escape"}, {"absent": "Ouvrir"}, {"fin": True}],
            "--size", "1280x800", "--panel", "dashboard").wait_exit()
    alpha = b.saved("Alpha")
    check(alpha.get("objective", alpha.get("settings", {}).get("objective")) == "Essai depuis le champ",
          "objectif saisi non reçu : %r" % alpha.get("settings", {}).get("objective"))
    history = alpha.get("qaHistory", [])
    check(history and history[-1].get("a", "").endswith("Oui"), "réponse absente de qaHistory : %r" % history)
    replies = [c for c in b.calls() if "reponse_demande" in c]
    check(len(replies) == 1 and replies[0]["decision"] == "allow", "autorisation : %s" % replies)
    both_finished(b)
    return b, "objectif et « Oui » reçus par le moteur, autorisation accordée par Alt+A au tableau de bord ; %s" % states(b)


def simple(name, **behaviour):
    """Instance en mode simplifié (réglage enregistré), jouée au clavier seul."""
    b = Bench(name, **behaviour)
    path = os.path.join(b.data, "settings.json")
    write_json(path, dict(read_json(path), simpleMode=True))
    return b


def keys(*seq):
    """"=texte" est saisi, le reste est une touche ; la pause laisse passer le délai anti-frappe des demandes."""
    steps = []
    for k in seq:
        steps.append({"saisir": k[1:]} if k.startswith("=") else {"touche": k})
        steps.append({"pause": 0.8})
    return steps


def waits(project, state):
    return [{"attendre": project, "jusqua": state}, {"pause": 1}]


def decisions(b):
    return [c["decision"] for c in b.calls() if "reponse_demande" in c]


def scenario_m():
    b = simple("m", Alpha={"question": True})
    b.start([{"pause": 1}, *keys("2", "1", "=Tenir le journal", "Enter", "1"), *waits("Alpha", "question"),
             *keys("1", "3", "=Oui", "Enter"), *waits("Alpha", "termine"), {"fin": True}],
            "--size", "1280x800").wait_exit()
    alpha = b.saved("Alpha")
    check(alpha.get("objective", alpha.get("settings", {}).get("objective")) == "Tenir le journal", "objectif non reçu")
    history = alpha.get("qaHistory", [])
    check(history and history[-1].get("a", "").endswith("Oui"), "réponse absente : %r" % history)
    return b, "travail confié puis question répondue au clavier ; %s" % alpha.get("state")


def scenario_n():
    b = simple("n", Beta={"autorisation": True})
    b.start([launch("Beta", reglages={"autorisations": "ask"}), *waits("Beta", "autorisation"), *keys("3", "1"),
             finished("Beta"), {"fin": True}], "--size", "640x480").wait_exit()
    check(decisions(b) == ["allow"], "autorisation : %s" % decisions(b))
    return b, "autorisation accordée par « 1 » à 640×480"


def scenario_o():
    b = simple("o", Beta={"autorisation": True})
    b.start([launch("Beta", reglages={"autorisations": "ask"}), *waits("Beta", "autorisation"), *keys("3", "2"),
             finished("Beta"), {"pause": 1}, *keys("Escape", "5", "1"), {"voir": "Affichage", "delai": 10},
             {"fin": True}], "--size", "1280x800").wait_exit()
    check(decisions(b) == ["deny"], "refus : %s" % decisions(b))
    saved = read_json(os.path.join(b.data, "settings.json"), {})
    check(saved.get("simpleMode") is False, "le réglage reste activé")
    return b, "refus par « 2 », puis retour à l'interface complète enregistré (menu visible)"


def scenario_p():
    """Mode simplifié : « Plus tard » sur une autorisation, puis réponse tapée à la question de l'orchestrateur."""
    shots = os.environ.get("BANC_CAPTURES")
    for size in ("640x480", "1280x800"):
        b = simple("p", Alpha={"question": True}, Beta={"autorisation": True})
        shot = [{"capture": os.path.join(shots or b.tmp, "p-saisie-%s.bmp" % size)}, {"pause": 1}]
        b.start([launch("Beta", reglages={"autorisations": "ask"}), *waits("Beta", "autorisation"), launch("Alpha"),
                 *waits("Alpha", "question"), *keys("3", "5", "=Oui, avec un journal"), *shot, *keys("Enter"),
                 {"capture": os.path.join(shots or b.tmp, "p-notification-%s.bmp" % size)}, {"pause": 3}, *keys("1"), finished("Beta"), finished("Alpha"), {"fin": True}], "--size", size).wait_exit()
        history = b.saved("Alpha").get("qaHistory", [])
        check(history and history[-1].get("a", "").endswith("Oui, avec un journal"),
              "%s, réponse saisie non reçue : %r" % (size, history))
        check(decisions(b) == ["allow"], "%s, autorisation : %s" % (size, decisions(b)))
        if size == "640x480":
            b.cleanup()
    return b, "« Plus tard », réponse tapée puis reçue par l'orchestrateur, à 640×480 et 1280×800"


def main():
    args = sys.argv[1:]
    if args[:1] == ["--capture"]:
        capture(args[1])
        return 0
    every = {"a": scenario_a, "b": scenario_b, "c": scenario_c, "d": scenario_d, "e": scenario_e,
             "f": scenario_f, "g": scenario_g, "h": scenario_h, "i": scenario_i, "j": scenario_j,
             "k": scenario_k, "l": scenario_l,
             "m": scenario_m, "n": scenario_n, "o": scenario_o, "p": scenario_p, "q": scenario_q, "r": scenario_r,
             "s": scenario_s, "t": scenario_t, "u": scenario_u, "v": scenario_v}
    failed = 0
    for key in args or every:
        try:
            bench, proof = every[key]()
            print("%s  RÉUSSI  %s" % (key, proof))
            bench.cleanup()
        except Failure as e:  # le dossier temporaire est gardé pour comprendre
            failed += 1
            print("%s  ÉCHOUÉ  %s" % (key, e))
    print("%d scénario(s) échoué(s)" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
