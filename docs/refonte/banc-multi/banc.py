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
                "SHELL": "/bin/sh", "LANG": "fr_FR.UTF-8", "BANC_ETAT": self.state, "TMPDIR": tempfile.gettempdir()}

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
                spans.setdefault(c["cwd"], []).append((started.pop(c["session"]), c["t"]))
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


def main():
    args = sys.argv[1:]
    if args[:1] == ["--capture"]:
        capture(args[1])
        return 0
    every = {"a": scenario_a, "b": scenario_b, "c": scenario_c, "d": scenario_d, "e": scenario_e,
             "f": scenario_f, "g": scenario_g}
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
