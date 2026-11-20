"""`dev.py update`: a game folder you play kept on the newest commit of main (or another branch), built here as soon as it
lands, without waiting for Nightly. Linux and Windows; Python's standard library only (tkinter for the window).
docs/dev/developing.md, *Keep a game on main*.

    dev.py update [--game DIR] [--remote R] [--branch B]   build the branch's newest commit into the game folder, when it
                                                           moved since the folder's last update (--force: even if not)
    dev.py update --check                                  what is new on the branch since the folder's build
    dev.py update --rollback                               the folder back as it was before its last update
    dev.py update --gui                                    the same in a small window

--game, --remote and --branch are remembered (dev_build.json's "update"); the first --game names the folder.

An update:
  1. fetches the branch into this checkout's repository and puts a worktree of its own (the development folder's
     update/tree, detached) on the newest commit: your checkouts and branches are not touched;
  2. backs up the folder's build files (the game, the renderer, image.bin, longshot_env.txt, longshot_options.ini, the
     texts...) into update/backups/, the last three kept; saves and mods are not touched by a build;
  3. builds that commit into the folder with its own dev.py (so its own tools.lock and builder), through the job queue, in
     the player's build environment, sharing the development folder's stores: when the translation did not change, only
     what changed compiles. A folder that keeps its game files (romfs/, .longshot_exefs/) is built again from them
     (make_game.py --update); another from the game files dev.py finds (dev_build.json's "romfs" and "exefs");
  4. on failure, or when stopped, puts the backup back (a stopped update is put back by the next `dev.py update` command);
     on success writes the commit into the folder (.longshot_dev_update) and the new commits into update/history.md.
It refuses while the game in that folder is running.
"""
import argparse
import datetime
import json
import os
import shutil
import subprocess
import sys
import time

from . import build, common, jobqueue, procs

ROOT = common.ROOT
WHO = "dev.py update"
MARK = ".longshot_dev_update"   # (in the game folder: the commit it was built from)
KEEP = 3
GAME_EXE = "longshot.exe" if common.WINDOWS else "longshot"
BACKED_UP = (GAME_EXE, "longshot_vk.dll" if common.WINDOWS else "longshot_vk.so", "image.bin", "longshot_env.txt",
             "longshot_options.ini", "language.txt", "exefs_patches.txt", "longshot_pipeline_states_shipped.bin", MARK)
BACKED_UP_DIRS = ("texts",)


def say(text):
    common.say(WHO, text)


def die(text):
    common.die(WHO, text)


def part(rel):
    return common.dev_path("update/" + rel)


# ---- settings ----
def settings(a=None):
    """{game, remote, branch}: the options given (remembered in dev_build.json's "update"), else the remembered ones"""
    c = build.config().get("update") or {}
    s = {"game": c.get("game", ""), "remote": c.get("remote", "origin"), "branch": c.get("branch", "main")}
    given = {k: getattr(a, k) for k in s if a is not None and getattr(a, k, None)}
    if given.get("game"):
        given["game"] = os.path.abspath(os.path.expanduser(given["game"]))
    if given and any(s[k] != v for k, v in given.items()):
        s.update(given)
        remember(s)
    return s


def remember(s):
    path = common.config_file(build.CONFIG)
    c = common.read_config(build.CONFIG)
    c["update"] = dict(s)
    common.ensure_dir(os.path.dirname(path))
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        json.dump(c, f, indent=2)
    os.replace(path + ".tmp", path)


# ---- the branch ----
def git(*args, cwd=None):
    return common.output(WHO, ["git", "-C", cwd or ROOT] + list(args))


def fetch(s):
    git("fetch", "-q", s["remote"], s["branch"])
    return git("rev-parse", "FETCH_HEAD")


def installed(game):
    try:
        with open(os.path.join(game, MARK), encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return ""


def new_commits(old, new):
    """(the commits on new since old, as "<short> <subject>"; whether old is known here)"""
    known = bool(old) and subprocess.run(["git", "-C", ROOT, "cat-file", "-e", old + "^{commit}"],
                                         capture_output=True).returncode == 0
    out = git("log", "--format=%h %s", "%s..%s" % (old, new)) if known else git("log", "--format=%h %s", "-15", new)
    return [l for l in out.splitlines() if l], known


def tree_at(commit):
    """update/tree, a worktree of this repository detached at commit"""
    t = part("tree")
    if not os.path.isdir(t):
        common.ensure_dir(os.path.dirname(t))
        git("worktree", "add", "-q", "--detach", t, commit)
        return t
    if git("status", "--porcelain", cwd=t):
        die("%s has changes of its own: it is only for dev.py update. Delete it (git worktree remove --force %s)" % (t, t))
    git("checkout", "-q", "--detach", commit, cwd=t)
    return t


# ---- the game folder ----
def running_in(game):
    """A game started from the folder is running (any longshot whose path can't be read counts too)"""
    want = os.path.normcase(os.path.abspath(game))
    for pid, exe in procs.exes().items():
        if exe.lower() != GAME_EXE:
            continue
        argv = procs.argv_of(pid)
        if not argv or os.path.normcase(os.path.dirname(os.path.abspath(argv[0]))) == want:
            return True
    return False


def backups():
    d = part("backups")
    return sorted((os.path.join(d, n) for n in os.listdir(d) if os.path.isdir(os.path.join(d, n))), reverse=True) \
        if os.path.isdir(d) else []


def back_up(game, tag):
    d = os.path.join(part("backups"), time.strftime("%Y%m%d-%H%M%S") + "-" + tag)
    n = 1
    while os.path.exists(d):   # (two in one second)
        n += 1
        d = os.path.join(part("backups"), time.strftime("%Y%m%d-%H%M%S") + "-%s-%d" % (tag, n))
    os.makedirs(d)
    for f in BACKED_UP:
        if os.path.isfile(os.path.join(game, f)):
            shutil.copy2(os.path.join(game, f), d)
    for sub in BACKED_UP_DIRS:
        if os.path.isdir(os.path.join(game, sub)):
            shutil.copytree(os.path.join(game, sub), os.path.join(d, sub))
    with open(os.path.join(d, "game.txt"), "w", encoding="utf-8") as f:
        f.write(game)
    for old in backups()[KEEP:]:
        shutil.rmtree(old, ignore_errors=True)
    return d


def put_back(d):
    with open(os.path.join(d, "game.txt"), encoding="utf-8") as f:
        game = f.read().strip()
    for f in BACKED_UP:
        src, dst = os.path.join(d, f), os.path.join(game, f)
        if os.path.isfile(src):
            shutil.copy2(src, dst)
        elif f == MARK and os.path.isfile(dst):   # (the folder had no mark then: it has none again)
            os.remove(dst)
    for sub in BACKED_UP_DIRS:
        if os.path.isdir(os.path.join(d, sub)):
            shutil.rmtree(os.path.join(game, sub), ignore_errors=True)
            shutil.copytree(os.path.join(d, sub), os.path.join(game, sub))
    return game


def pending_file():
    return part("pending.json")


def recover():
    """An update that never finished (stopped, or its PC went down): its backup put back, once its process is gone"""
    try:
        with open(pending_file(), encoding="utf-8") as f:
            p = json.load(f)
    except (OSError, ValueError):
        return
    start = procs.proc_start(p.get("pid", 0))
    if start is not None and start == p.get("start"):
        die("an update is running (process %s): wait for it, or stop it first" % p.get("pid"))
    if os.path.isdir(p.get("backup", "")):
        say("the update to %s did not finish: the game folder is put back as it was" % p.get("commit", "?")[:8])
        put_back(p["backup"])
    os.remove(pending_file())


def history(game, old, new, commits, minutes):
    path = part("history.md")
    first = not os.path.exists(path)
    with open(path, "a", encoding="utf-8") as f:
        if first:
            f.write("# dev.py update\n")
        f.write("\n## %s: %s, %s (%.1f min%s)\n" % (datetime.datetime.now().strftime("%Y-%m-%d %H:%M"), game, new[:8],
                                                    minutes, ", from " + old[:8] if old else ""))
        f.writelines("- %s\n" % c for c in commits)


# ---- the build ----
def build_cmd(tree, game, log):
    """(python, env, make_game.py's command) for the folder"""
    py, env = build.environment()
    env["LONGSHOT_KEEP_BUILD_FILES"] = "1"
    if os.path.isdir(os.path.join(game, "romfs")) and os.path.isdir(os.path.join(game, ".longshot_exefs")):
        args = ["--update", game]
    else:
        romfs, exefs = build.game_files(build.config())
        args = ["--romfs", romfs, "--exefs", exefs, "--out", game, "--language", "en-US"]
    if common.WINDOWS:
        build.windows_prebuilt(tree)
    cmd = [py, "-I", "nx2/make_game.py"] + args + ["--work", part("work"), "--log", log]
    if build.config().get("fsr"):
        cmd.append("--fsr")
    return py, env, cmd


def run_build(tree, game, commit):
    """Builds tree into game: with the tree's own dev.py when it has this command, else here. The build's exit status"""
    log = part("build-%s.log" % commit[:8])
    if os.path.isfile(os.path.join(tree, "scripts", "devtools", "update.py")) and \
            os.path.normcase(os.path.realpath(tree)) != os.path.normcase(os.path.realpath(ROOT)):
        return subprocess.call([sys.executable, "-I", os.path.join(tree, "scripts", "dev.py"), "update", "--build-here",
                                "--game", game, "--commit", commit])
    py, env, cmd = build_cmd(tree, game, log)
    say("building %s into %s (the log: %s)" % (commit[:8], game, log))
    return jobqueue.run("update-" + commit[:8], "build", cmd, environ=env, cwd=tree)


# ---- the commands ----
def cmd_update(a):
    if a.gui:
        return gui()
    if a.build_here:   # (the newer tree's own build step: run_build)
        return _build_here(a)
    recover()
    s = settings(a)
    if not s["game"]:
        die("which game folder? Name it once with --game DIR")
    game = s["game"]
    if a.rollback:
        b = backups()
        if not b:
            die("there is no backup to put back")
        if running_in(game):
            die("the game in %s is running: close it first" % game)
        put_back(b[0])
        say("the game folder is back as it was in %s" % os.path.basename(b[0]))
        return 0
    new = fetch(s)
    old = installed(game)
    commits, known = new_commits(old, new)
    where = "%s/%s" % (s["remote"], s["branch"])
    if old == new:
        say("%s is on %s's newest commit, %s" % (game, where, new[:8]))
    elif known:
        say("%s is at %s, the game folder at %s: %d new commits" % (where, new[:8], old[:8], len(commits)))
    else:
        say("%s is at %s; the game folder's commit is not known here (the last 15):" % (where, new[:8]))
    if old != new:
        for c in commits:
            print("  " + c, flush=True)
    if a.check or (old == new and not a.force):
        return 0
    if running_in(game):
        die("the game in %s is running: close it first" % game)
    tree = tree_at(new)
    common.ensure_dir(game)
    bk = back_up(game, old[:8] if old else "first")
    say("backed up the game folder's build files to %s" % bk)
    with open(pending_file(), "w", encoding="utf-8") as f:
        json.dump({"pid": os.getpid(), "start": procs.proc_start(os.getpid()), "backup": bk, "commit": new}, f)
    t0 = time.time()
    try:
        rc = run_build(tree, game, new)
    except BaseException:   # (Ctrl+C, or anything else: the folder as it was)
        put_back(bk)
        os.remove(pending_file())
        raise
    minutes = (time.time() - t0) / 60
    if rc:
        put_back(bk)
        os.remove(pending_file())
        die("the build failed (exit status %d, after %.1f min): the game folder is back as it was" % (rc, minutes))
    with open(os.path.join(game, MARK), "w", encoding="utf-8") as f:
        f.write(new)
    os.remove(pending_file())
    history(game, old, new, commits, minutes)
    say("done in %.1f min: %s is on %s %s" % (minutes, game, where, new[:8]))
    return 0


def _build_here(a):
    py, env, cmd = build_cmd(ROOT, os.path.abspath(a.game), part("build-%s.log" % a.commit[:8]))
    say("building %s into %s with its own dev.py" % (a.commit[:8], a.game))
    return jobqueue.run("update-" + a.commit[:8], "build", cmd, environ=env, cwd=ROOT)


# ---- the window ----
def gui():
    """The commands in a window: each runs as `dev.py update ...` and its output is shown; Stop ends it, and the folder is
    put back by the check that follows"""
    import queue
    import threading
    import tkinter as tk
    from tkinter import filedialog, messagebox, scrolledtext, ttk

    s = settings()
    root = tk.Tk()
    root.title("dev.py update")
    root.geometry("780x500")
    root.minsize(560, 360)
    q = queue.Queue()
    st = {"proc": None, "t0": None, "stage": "Ready"}

    top = ttk.Frame(root, padding=8)
    top.pack(fill="x")
    game, remote, branch = tk.StringVar(value=s["game"]), tk.StringVar(value=s["remote"]), tk.StringVar(value=s["branch"])
    ttk.Label(top, text="Game folder").grid(row=0, column=0, sticky="w")
    ttk.Entry(top, textvariable=game).grid(row=0, column=1, columnspan=4, sticky="we", padx=4)

    def browse():
        p = filedialog.askdirectory(parent=root, initialdir=game.get() or os.path.expanduser("~"))
        if p:
            game.set(os.path.normpath(p))
    ttk.Button(top, text="…", width=3, command=browse).grid(row=0, column=5)
    ttk.Label(top, text="Remote").grid(row=1, column=0, sticky="w", pady=(4, 0))
    ttk.Entry(top, textvariable=remote, width=14).grid(row=1, column=1, sticky="w", padx=4, pady=(4, 0))
    ttk.Label(top, text="Branch").grid(row=1, column=2, sticky="e", pady=(4, 0))
    ttk.Entry(top, textvariable=branch, width=18).grid(row=1, column=3, sticky="w", padx=4, pady=(4, 0))
    top.columnconfigure(4, weight=1)
    row = ttk.Frame(root, padding=(8, 0))
    row.pack(fill="x")
    force = tk.BooleanVar(value=False)
    btn = {}
    for key, text in (("check", "Check"), ("update", "Update"), ("rollback", "Roll back"), ("stop", "Stop")):
        btn[key] = ttk.Button(row, text=text)
        btn[key].pack(side="left", padx=(0, 6))
    ttk.Checkbutton(row, text="Build even if up to date", variable=force).pack(side="left", padx=(8, 0))
    bar = ttk.Frame(root, padding=(8, 6))
    bar.pack(fill="x")
    prog = ttk.Progressbar(bar, mode="indeterminate")
    prog.pack(side="left", fill="x", expand=True)
    stage = tk.StringVar(value="Ready")
    ttk.Label(bar, textvariable=stage, width=46).pack(side="left", padx=(8, 0))
    out = scrolledtext.ScrolledText(root, wrap="word", height=16)
    out.pack(fill="both", expand=True, padx=8, pady=(0, 8))
    out.configure(state="disabled")

    def write(t):
        out.configure(state="normal")
        out.insert("end", t + "\n")
        out.see("end")
        out.configure(state="disabled")

    def busy(on):
        for k, b in btn.items():
            b.configure(state="normal" if (k == "stop") == on else "disabled")
        (prog.start if on else prog.stop)(*((12,) if on else ()))
        st["t0"] = time.time() if on else None

    def run(*extra):
        if not game.get().strip():
            messagebox.showinfo("dev.py update", "Choose the game folder first.", parent=root)
            return
        cmd = [sys.executable, "-I", os.path.join(ROOT, "scripts", "dev.py"), "update", "--game", game.get().strip(),
               "--remote", remote.get().strip() or "origin", "--branch", branch.get().strip() or "main"] + list(extra)
        busy(True)
        st["stage"] = "Working"

        def work():
            kw = {"creationflags": 0x08000000} if common.WINDOWS else {"start_new_session": True}   # (no console window)
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True,
                                 encoding="utf-8", errors="replace", env=dict(os.environ, PYTHONIOENCODING="utf-8"), **kw)
            st["proc"] = p
            for line in p.stdout:
                q.put(line.rstrip("\n"))
            q.put(("end", p.wait()))
        threading.Thread(target=work, daemon=True).start()

    def stop():
        p = st["proc"]
        if p and p.poll() is None and messagebox.askyesno("Stop", "Stop it? The game folder is put back as it was.",
                                                          parent=root):
            if common.WINDOWS:
                procs.win_kill_tree(p.pid)
            else:
                import signal
                os.killpg(p.pid, signal.SIGTERM)

    def pump():
        try:
            while True:
                m = q.get_nowait()
                if isinstance(m, tuple):
                    st["proc"] = None
                    busy(False)
                    stage.set("Ready")
                    if st.get("stopped_check"):
                        st["stopped_check"] = False
                    elif m[1] and m[1] != 0 and os.path.exists(pending_file()):   # (stopped: the check puts it back)
                        st["stopped_check"] = True
                        run("--check")
                    continue
                if m.startswith("@@stage "):
                    st["stage"] = m.split(" ", 2)[-1]
                elif m.startswith("@@") or not m.strip():
                    continue
                else:
                    write(m)
        except queue.Empty:
            pass
        if st["t0"]:
            mins, sec = divmod(int(time.time() - st["t0"]), 60)
            stage.set("%s (%d:%02d)" % (st["stage"], mins, sec))
        root.after(200, pump)

    btn["check"].configure(command=lambda: run("--check"))
    btn["update"].configure(command=lambda: run(*(["--force"] if force.get() else [])))
    btn["rollback"].configure(command=lambda: messagebox.askyesno(
        "Roll back", "Put the game folder back as it was before its last update?", parent=root) and run("--rollback"))
    btn["stop"].configure(command=stop)
    busy(False)
    pump()
    root.mainloop()
    return 0


def add_commands(sub):
    """`dev.py update`"""
    p = sub.add_parser("update", help="keep a game folder you play on the newest commit of main",
                       description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--game", help="the game folder (remembered)")
    p.add_argument("--remote", help="the remote to follow (remembered; origin)")
    p.add_argument("--branch", help="its branch (remembered; main)")
    what = p.add_mutually_exclusive_group()
    what.add_argument("--check", action="store_true", help="say what is new since the folder's build; build nothing")
    what.add_argument("--rollback", action="store_true", help="put the folder back as it was before its last update")
    what.add_argument("--gui", action="store_true", help="the same in a window")
    what.add_argument("--build-here", action="store_true", help=argparse.SUPPRESS)   # (run_build's step in the newer tree)
    p.add_argument("--force", action="store_true", help="build even if the folder is on the newest commit")
    p.add_argument("--commit", help=argparse.SUPPRESS)
    p.set_defaults(func=cmd_update)
