"""The job queue's rules (`dev.py queue`, scripts/devtools/jobqueue.py): what may run beside what, the order, and the
environment a job gets.

- A timed run and a build never run at the same time, whichever came first; a job never starts ahead of a waiting one it
  would hold up (a build behind a queued timed run waits; a shared game run behind a queued exclusive one waits).
- A timed run that uses no GPU lets shared game runs go beside it; timed runs of one group go one at a time.
- Priorities and aging (another version's tickets may carry one): a low ticket that waited an hour is at normal's level,
  never above high.
- A job's environment never gains an OOT_, RX_ or A64_ variable (make_game.py lift_key hashes them all: a variable naming
  the job would give every build its own lift key, so no build took another's translation).
- The RAM file system check takes the longest mount holding a path.
- The PC's memory is read, on Linux and on Windows: a job waits while less than LONGSHOT_QUEUE_MIN_FREE_GB is free and
  another job of the queue runs (a job alone starts: waiting would only wait for programs outside the queue), and the
  third build slot opens only while LONGSHOT_QUEUE_ROOMY_GB is.
- The queue's tickets are where every version of it looks (scripts/job_queue.py before dev.py): in
  $XDG_RUNTIME_DIR/longshot-queue as <pid>.json under .lock (Windows: %LOCALAPPDATA%\\Longshot\\queue\\tickets, which
  `dev.py migrate` leaves in place); the history in the development folder's queue/, job_queue.json read from its old
  place, ~/.config/longshot, until it is moved.
- The order `move` sets: placed jobs go first, in that order, before any priority, and a timed run's group follows it; a
  move writes the queue as it stands (a job queued later goes behind), refuses a running job or a doubled name, and
  --clear gives the order back. On real jobs, on any OS: a job moved first starts first.
- `status --json` and `history --json`: the schema, the slots, each setting with where it comes from; a waiting job reads
  job_queue.json again, so a slot opened there starts it.
- Two exclusive jobs run one after the other, two shared ones together (a real queue in a temporary folder).
- Windows: a cancelled job's command and its children end, so do those of a runner killed outright (the job object), and a
  command that ends by itself leaves what it started running.
- Windows protects a player as Linux does: a longshot.exe with no LONGSHOT_JOB is someone playing (a timed job waits,
  status names it), one under a job or preparing shaders is not, one whose memory can't be read counts as nobody's;
  a build outside the queue is a python running nx2/build.py or make_game.py, backslashes or not. Checked on a made-up
  process table on any OS (the Windows code, its process reads stood in for), and on Windows with real processes.

python -I -B tests/test_job_queue.py
"""
import contextlib
import json
import io
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "dev.py")
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from devtools import common, procs  # noqa: E402
from devtools import jobqueue as q  # noqa: E402

SLOTS = {"shared": 3, "build": 2, "light": 4}


def T(pid, name, mode, state="waiting", t=0, prio="normal", **k):
    gpu, cpu = q.MODES[mode]
    return dict(pid=pid, name=name, mode=mode, gpu=gpu, cpu=cpu, state=state, t=t, prio=prio, **k)


class Rules(unittest.TestCase):
    def test_timing_and_builds_never_together(self):
        ts = [T(1, "b0", "build", "active"), T(2, "fps", "timing", t=1)]
        self.assertIn("builds", q.blocker(ts[1], ts, 10, SLOTS))
        ts = [T(1, "fps", "timing", "active"), T(2, "b1", "build", t=1)]
        self.assertIn("timed run", q.blocker(ts[1], ts, 10, SLOTS))
        self.assertIsNone(q.blocker(ts[1], ts, 10, SLOTS, quiet=False))   # (LONGSHOT_QUEUE_QUIET=0)

    def test_no_jumping_ahead(self):
        ts = [T(1, "fps", "timing", t=1), T(2, "b1", "build", t=2)]
        self.assertIn("queued ahead", q.blocker(ts[1], ts, 10, SLOTS))
        ts = [T(1, "sh0", "shared", "active"), T(2, "excl", "gpu", t=1), T(3, "sh1", "shared", t=2)]
        self.assertIn("GPU", q.blocker(ts[1], ts, 10, SLOTS))
        self.assertIn("queued ahead", q.blocker(ts[2], ts, 10, SLOTS))
        ts[1]["ready"] = False   # (a ticket waiting while you play: it keeps its place but holds nobody up)
        self.assertIsNone(q.blocker(ts[2], ts, 10, SLOTS))

    def test_slots(self):
        ts = [T(i, "b%d" % i, "build", "active") for i in (1, 2)] + [T(3, "b3", "build", t=1)]
        self.assertIn("build slots", q.blocker(ts[2], ts, 10, SLOTS))
        self.assertIsNone(q.blocker(ts[2], ts, 10, dict(SLOTS, build=3)))
        ts = [T(i, "s%d" % i, "shared", "active") for i in (1, 2, 3)] + [T(4, "s4", "shared", t=1)]
        self.assertIn("shared GPU slots", q.blocker(ts[3], ts, 10, SLOTS))
        ts = [T(1, "g", "gpu", "active"), T(2, "checks", "light", t=1), T(3, "b", "build", t=2)]
        self.assertIsNone(q.blocker(ts[1], ts, 10, SLOTS))
        self.assertIsNone(q.blocker(ts[2], ts, 10, SLOTS))

    def test_timing_without_gpu_and_groups(self):
        ts = [T(1, "build-time", "timing-cpu", "active"), T(2, "shots", "shared", t=1), T(3, "fps", "timing", t=2)]
        self.assertIsNone(q.blocker(ts[1], ts, 10, SLOTS))
        self.assertIsNotNone(q.blocker(ts[2], ts, 10, SLOTS))   # (the GPU the shot run claimed, and the measuring one)
        ts = [T(1, "area-x-1", "timing", "active"), T(2, "area-x-2", "timing", t=1), T(3, "other-1", "timing", t=2)]
        self.assertIn("one timed run per group", q.blocker(ts[1], ts, 10, SLOTS))
        self.assertNotIn("per group", q.blocker(ts[2], ts, 10, SLOTS))   # (another group's: waits for the GPU only)
        self.assertEqual(q.group(T(9, "area-x-3", "timing")), "area-x")
        self.assertEqual(q.group(T(9, "fps-kokiri", "timing", group="mine")), "mine")

    def test_priorities_and_aging(self):
        low_hour = q.rank(T(1, "x", "build", t=0, prio="low"), 3700)
        self.assertEqual(low_hour[0], 0)
        self.assertLess(q.rank(T(2, "y", "build", t=3000, prio="high"), 3700), low_hour)
        self.assertEqual(q.rank(T(3, "z", "build", t=0, prio="normal"), 99999)[0], 0)


class Environment(unittest.TestCase):
    def test_no_lift_key_variables(self):
        with tempfile.TemporaryDirectory() as d:
            s = dict(q.DEFAULTS, LONGSHOT_QUEUE_STATE=d)
            base = {"PATH": "/usr/bin", "TMPDIR": d}
            for mode in q.MODES:
                env = q.job_env(base, "a-job", mode, s, 42)
                added = {k for k in env if k not in base and k.startswith(q.LIFT_KEY_PREFIXES)}
                self.assertEqual(added, set(), mode)
                self.assertEqual(env["LONGSHOT_JOB_NAME"], "a-job")
            self.assertIn("__GL_SHADER_DISK_CACHE_PATH", q.job_env(base, "g", "shared", s, 42))
            self.assertNotIn("__GL_SHADER_DISK_CACHE_PATH", q.job_env(base, "b", "build", s, 42))

    def test_run_named_on_screen(self):
        # (a game run says what it tests under the version: desc, else what the run set, else the job's name; a build never)
        with tempfile.TemporaryDirectory() as d:
            s = dict(q.DEFAULTS, LONGSHOT_QUEUE_STATE=d)
            base = {"PATH": "/usr/bin", "TMPDIR": d}
            self.assertEqual(q.job_env(base, "ab-main", "timing", s, 42)["LONGSHOT_BUILD_NAME"], "ab-main")
            self.assertEqual(q.job_env(base, "ab-main", "timing", s, 42, "main, Kokiri Forest")["LONGSHOT_BUILD_NAME"],
                             "main, Kokiri Forest")
            own = dict(base, LONGSHOT_BUILD_NAME="mine")
            self.assertEqual(q.job_env(own, "g", "shared", s, 42)["LONGSHOT_BUILD_NAME"], "mine")
            self.assertNotIn("LONGSHOT_BUILD_NAME", q.job_env(base, "b", "build", s, 42))

    def test_ram_file_system(self):
        table = [("/", "btrfs"), ("/tmp", "tmpfs"), ("/tmp/disk", "ext4")]
        self.assertTrue(common.on_ram("/tmp/x", table))
        self.assertFalse(common.on_ram("/tmp/disk/x", table))
        self.assertFalse(common.on_ram("/tmpx", table))

    def test_places_every_version_shares(self):
        with tempfile.TemporaryDirectory() as d:
            env = {k: v for k, v in os.environ.items()
                   if not k.startswith(("LONGSHOT_QUEUE_", "XDG_")) and k != "LONGSHOT_DEV_HOME"}
            env.update(XDG_RUNTIME_DIR=os.path.join(d, "run"), XDG_CACHE_HOME=os.path.join(d, "cache"),
                       XDG_CONFIG_HOME=os.path.join(d, "config"), XDG_DATA_HOME=os.path.join(d, "data"),
                       LOCALAPPDATA=os.path.join(d, "local"), APPDATA=os.path.join(d, "roaming"))
            with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(common, "WINDOWS", False):
                os.makedirs(os.path.join(d, "config", "longshot"))
                with open(os.path.join(d, "config", "longshot", "job_queue.json"), "w") as f:
                    json.dump({"LONGSHOT_QUEUE_BUILD_SLOTS": 3, "other": 1}, f)
                s = q.settings()
                self.assertEqual(s["LONGSHOT_QUEUE_BUILD_SLOTS"], "3")
                self.assertEqual(q.queue_dir(s), os.path.join(d, "run", "longshot-queue"))
                self.assertEqual(q.state_dir(s), os.path.join(d, "data", "longshot-dev", "queue"))
                os.makedirs(os.path.join(d, "cache", "longshot-queue"))   # (not migrated yet: read where it is)
                self.assertEqual(q.state_dir(s), os.path.join(d, "cache", "longshot-queue"))
                t = T(os.getpid(), "old-client", "build", "active", start=procs.proc_start(os.getpid()), ns=procs.pidns())
                q.write_ticket(q.queue_dir(s), t)
                self.assertTrue(os.path.isfile(os.path.join(q.queue_dir(s), "%d.json" % os.getpid())))
                self.assertEqual([x["name"] for x in q.read_tickets(q.queue_dir(s))], ["old-client"])
            with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(common, "WINDOWS", True):
                s = q.settings()
                self.assertEqual(q.state_dir(s), os.path.join(d, "local", "longshot-dev", "queue"))
                self.assertEqual(q.queue_dir(s), os.path.join(d, "local", "Longshot", "queue", "tickets"))
                os.makedirs(os.path.join(d, "local", "longshot-dev", "queue"))   # (migrated: the tickets stay)
                self.assertEqual(q.queue_dir(s), os.path.join(d, "local", "Longshot", "queue", "tickets"))

    def test_cpu_sets(self):
        s = dict(q.DEFAULTS)
        self.assertEqual(q.cpu_list("0-2,5"), {0, 1, 2, 5})
        self.assertEqual(q.cpu_text({0, 1, 2, 5}), "0-2,5")
        self.assertEqual(q.cpu_sets(s, domains=[frozenset({0})]), (None, None))   # (one L3 domain: no pinning)


class Memory(unittest.TestCase):
    """The PC's own memory, read on Linux and on Windows: a job waits while too little is free, and the third build slot
    opens only with room to spare (pressure, Linux's alone, left out: a busy PC's would decide it)"""

    def test_memory_is_read(self):
        info = q.meminfo()
        total, free = info.get("MemTotal", 0), info.get("MemAvailable", 0)
        self.assertGreater(total, 0, "this system's memory isn't read: no job waits for it")
        self.assertGreater(free, 0)
        self.assertLess(free, total)   # (a running PC uses some: the total read as available fails here)

    def test_a_job_waits_for_memory(self):
        with mock.patch.object(q, "pressure", return_value=None):
            short = dict(q.DEFAULTS, LONGSHOT_QUEUE_MIN_FREE_GB="1000000")   # (more than any PC has)
            self.assertIn("GB free", q.memory_short(short) or "")
            plenty = dict(q.DEFAULTS, LONGSHOT_QUEUE_MIN_FREE_GB="0", LONGSHOT_QUEUE_MAX_SWAP_GB="1000000")
            self.assertIsNone(q.memory_short(plenty))

    def test_third_build_slot_with_room(self):
        with mock.patch.object(q, "pressure", return_value=None):
            room = dict(q.DEFAULTS, LONGSHOT_QUEUE_BUILD_SLOTS="2", LONGSHOT_QUEUE_BUILD_SLOTS_MAX="3",
                        LONGSHOT_QUEUE_ROOMY_GB="0")
            self.assertEqual(q.slots_now(room)["build"], 3)
            self.assertEqual(q.slots_now(dict(room, LONGSHOT_QUEUE_ROOMY_GB="1000000"))["build"], 2)

    def pc(self, free_gb):
        """Windows' reader standing in for a 16 GB PC with free_gb available"""
        stack = contextlib.ExitStack()
        stack.enter_context(mock.patch.object(common, "WINDOWS", True))
        stack.enter_context(mock.patch.object(q, "pressure", return_value=None))
        stack.enter_context(mock.patch.object(q, "win_meminfo", return_value={"MemTotal": 16 << 30,
                                                                              "MemAvailable": int(free_gb * (1 << 30))}))
        return stack

    def test_the_floor_holds_a_job_only_beside_another(self):
        s = dict(q.DEFAULTS)   # (LONGSHOT_QUEUE_MIN_FREE_GB 6)
        build, light = T(2, "b1", "build"), T(3, "checks", "light")
        running = T(1, "b0", "build", "active")
        with self.pc(3):
            for me in (light, build, T(4, "shots", "shared")):   # (alone: waiting would wait for programs outside it)
                self.assertIsNone(q.memory_wait(s, [me, T(9, "behind", "build")], me), me["mode"])
            self.assertEqual(q.memory_wait(s, [running, build], build), "memory: 3.0 GB free (waits for 6)")
            self.assertIn("GB free", q.memory_wait(s, [running, light], light))
        with self.pc(7):   # (the memory came back)
            self.assertIsNone(q.memory_wait(s, [running, build], build))

    def test_no_third_build_without_room(self):
        s = dict(q.DEFAULTS, LONGSHOT_QUEUE_BUILD_SLOTS="2", LONGSHOT_QUEUE_BUILD_SLOTS_MAX="3")   # (ROOMY 14)
        with self.pc(10):
            self.assertEqual(q.slots_now(s)["build"], 2)
            ts = [T(1, "b0", "build", "active"), T(2, "b1", "build", "active"), T(3, "b2", "build")]
            self.assertIn("the 2 build slots", q.blocker(ts[2], ts, 10, q.slots_now(s)))
        with self.pc(15):
            self.assertEqual(q.slots_now(s)["build"], 3)

    def test_real_jobs(self):
        """A job alone starts though memory is short; one beside it waits, says why, and starts once it is alone"""
        with tempfile.TemporaryDirectory() as d:
            env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_QUEUE_", "LONGSHOT_JOB"))}
            env.update(LONGSHOT_QUEUE_DIR=os.path.join(d, "q"), LONGSHOT_QUEUE_STATE=os.path.join(d, "s"),
                       LONGSHOT_DEV_HOME=os.path.join(d, "home"), LONGSHOT_QUEUE_SCOPE="0",
                       LONGSHOT_QUEUE_MIN_FREE_GB="1000000")   # (more than any PC has)
            gate, said = os.path.join(d, "gate"), os.path.join(d, "said")
            open(gate, "w").close()
            log = open(said, "a")
            job = lambda name, *code: subprocess.Popen(
                [sys.executable, "-I", "-B", SCRIPT, "queue", "run", name, "--mode", "light", "--", sys.executable, "-c"]
                + list(code), env=env, stdout=subprocess.DEVNULL, stderr=log)
            hold = job("hold", "import os, sys, time\nwhile os.path.exists(sys.argv[1]): time.sleep(0.1)", gate)
            jobs = [hold]

            def why():   # (what the runners said and where their tickets stand, for a failure's message)
                log.flush()
                with open(said) as f:
                    return "%s; tickets %s" % (f.read().strip().replace("\n", " | "), [
                        (t["name"], t["state"]) for t in q.read_tickets(env["LONGSHOT_QUEUE_DIR"], clean=False)])
            try:
                end = time.time() + 30
                while not any(t["name"] == "hold" and t["state"] == "active"
                              for t in q.read_tickets(env["LONGSHOT_QUEUE_DIR"], clean=False)):
                    self.assertLess(time.time(), end, "a job alone waited for memory: " + why())
                    self.assertIsNone(hold.poll(), why())
                    time.sleep(0.1)
                beside = job("beside", "pass")
                jobs.append(beside)
                time.sleep(3)
                self.assertIsNone(beside.poll(), "a job beside another started though memory is short: " + why())
                os.remove(gate)
                self.assertEqual((hold.wait(30), beside.wait(30)), (0, 0), why())
                log.close()
                with open(said) as f:
                    self.assertIn("beside memory:", f.read())
            finally:
                for p in jobs:
                    if p.poll() is None:
                        p.kill()
                        p.wait()
                log.close()


class Order(unittest.TestCase):
    """The order `dev.py queue move` sets (<queue>/.order): placed jobs go first, in that order, before any priority; a timed
    run's group follows it; a pid used again by another job is not the placed one"""

    def test_placed_job_goes_first(self):
        ts = [T(1, "a", "gpu", t=0), T(2, "b", "gpu", t=1)]
        self.assertIn("queued ahead", q.blocker(ts[1], ts, 10, SLOTS))
        self.assertIsNone(q.blocker(ts[0], ts, 10, SLOTS))
        order = [q.order_key(ts[1]), q.order_key(ts[0])]
        self.assertIsNone(q.blocker(ts[1], ts, 10, SLOTS, order=order))
        self.assertIn("queued ahead", q.blocker(ts[0], ts, 10, SLOTS, order=order))

    def test_before_any_priority(self):
        high, placed = T(1, "h", "build", t=5, prio="high"), T(2, "p", "build", t=9, prio="low")
        order = [q.order_key(placed)]
        self.assertLess(q.rank(placed, 10, order), q.rank(high, 10, order))
        self.assertLess(q.rank(high, 10), q.rank(placed, 10))   # (no order: priority as before)

    def test_another_job_with_the_pid(self):
        t = T(2, "b", "gpu", t=1, start=500)
        self.assertIsNone(q.placed(t, ["2:499"]))   # (the placed job ended; a new one got its pid)
        self.assertEqual(q.placed(t, ["1:3", "2:500"]), 1)

    def test_timed_runs_of_a_group_follow_it(self):
        ts = [T(1, "fps-a", "timing", t=0), T(2, "fps-b", "timing", t=1)]
        self.assertIn("one timed run per group", q.blocker(ts[1], ts, 10, SLOTS))
        order = [q.order_key(ts[1])]
        self.assertIsNone(q.blocker(ts[1], ts, 10, SLOTS, order=order))
        self.assertIn("fps-b first", q.blocker(ts[0], ts, 10, SLOTS, order=order))


class Move(unittest.TestCase):
    """`dev.py queue move` over a queue folder of its own: the whole queue as it stands becomes the order, with the job
    where it was asked; a job queued later goes behind; a running job, an unknown or a doubled name are refused; --clear
    gives the order back. status's snapshot says each job's place, why it waits and whether it was placed"""

    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d, True)
        self.s = dict(q.DEFAULTS, LONGSHOT_QUEUE_DIR=self.d, LONGSHOT_QUEUE_STATE=self.d, LONGSHOT_QUEUE_MIN_FREE_GB="0")
        for p in (mock.patch.object(q, "alive", return_value=True), mock.patch.object(q, "game_procs", return_value=[]),
                  mock.patch.object(q, "heavy_procs", return_value=[]), mock.patch.object(q, "say")):
            p.start()
            self.addCleanup(p.stop)
        for t in (T(10, "r", "gpu", "active", t=0), T(11, "a", "gpu", t=1), T(12, "b", "gpu", t=2), T(13, "c", "gpu", t=3)):
            q.write_ticket(self.d, dict(t, start=7))

    def names(self):
        return [t["name"] for t in q.snapshot(self.s)["waiting"]]

    def test_move(self):
        self.assertEqual(self.names(), ["a", "b", "c"])
        q.move(self.s, "c", first=True)
        self.assertEqual(self.names(), ["c", "a", "b"])
        self.assertEqual(q.read_order(self.d), ["13:7", "11:7", "12:7"])
        with mock.patch.object(q, "alive", return_value=False):   # (every version reads *.json there as tickets)
            q.read_tickets(self.d)
        self.assertEqual(q.read_order(self.d), ["13:7", "11:7", "12:7"])
        q.write_ticket(self.d, dict(T(13, "c", "gpu", t=3), start=7))   # (the tickets read as dead came back)
        for t in (T(10, "r", "gpu", "active", t=0), T(11, "a", "gpu", t=1), T(12, "b", "gpu", t=2)):
            q.write_ticket(self.d, dict(t, start=7))
        q.move(self.s, "12", to=1)   # (by its id)
        self.assertEqual(self.names(), ["b", "c", "a"])
        q.move(self.s, "b", after="a")
        self.assertEqual(self.names(), ["c", "a", "b"])
        q.move(self.s, "b", before="c")
        self.assertEqual(self.names(), ["b", "c", "a"])
        q.move(self.s, "b", last=True)
        self.assertEqual(self.names(), ["c", "a", "b"])
        q.write_ticket(self.d, dict(T(14, "d", "gpu", t=0, prio="high"), start=7))   # (queued after the move: behind it)
        self.assertEqual(self.names(), ["c", "a", "b", "d"])
        snap = q.snapshot(self.s)
        self.assertEqual([(t["place"], t["placed"]) for t in snap["waiting"]], [(1, True), (2, True), (3, True), (4, False)])
        self.assertIn("the GPU: r (gpu)", snap["waiting"][0]["why"])
        q.move(self.s, clear=True)
        self.assertEqual(q.read_order(self.d), [])
        self.assertEqual(self.names(), ["d", "a", "b", "c"])

    def test_refused(self):
        for what in ("r", "nobody"):
            with self.assertRaises(SystemExit) as e:
                q.move(self.s, what, first=True)
            self.assertIn("runs already" if what == "r" else "no waiting job", str(e.exception))
        q.write_ticket(self.d, dict(T(15, "a", "gpu", t=4), start=7))
        with self.assertRaises(SystemExit) as e:
            q.move(self.s, "a", first=True)
        self.assertIn("give its id", str(e.exception))
        self.assertEqual(q.read_order(self.d), [])


def queue_env(d, **more):
    """A queue of its own in d, its own development folder (so its own job_queue.json), and no queue setting from here"""
    env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_QUEUE_", "LONGSHOT_JOB"))}
    env.update(LONGSHOT_QUEUE_DIR=os.path.join(d, "q"), LONGSHOT_QUEUE_STATE=os.path.join(d, "s"),
               LONGSHOT_DEV_HOME=os.path.join(d, "home"), LONGSHOT_QUEUE_SCOPE="0", LONGSHOT_QUEUE_MIN_FREE_GB="0",
               LONGSHOT_QUEUE_MAX_PRESSURE="100", LONGSHOT_QUEUE_MAX_SWAP_GB="100000", **more)
    return env


def write_settings(env, values):
    os.makedirs(os.path.join(env["LONGSHOT_DEV_HOME"], "config"), exist_ok=True)
    with open(os.path.join(env["LONGSHOT_DEV_HOME"], "config", "job_queue.json"), "w") as f:
        json.dump(values, f)


class StatusJson(unittest.TestCase):
    """`dev.py queue status --json` and `history --json`, as a tool reads them: the schema, the slots, and each setting
    with where it comes from (the environment over job_queue.json over the default)"""

    def test_fields(self):
        with tempfile.TemporaryDirectory() as d:
            env = queue_env(d, LONGSHOT_QUEUE_GPU_SHARED="5")
            write_settings(env, {"LONGSHOT_QUEUE_LIGHT_SLOTS": 7, "LONGSHOT_QUEUE_GPU_SHARED": 2})
            out = subprocess.run([sys.executable, "-I", "-B", SCRIPT, "queue", "status", "--json"], env=env,
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(out.returncode, 0, out.stderr)
            st = json.loads(out.stdout)
            self.assertEqual(st["schema"], 1)
            self.assertEqual((st["running"], st["waiting"], st["order"]), ([], [], []))
            self.assertEqual(st["slots"], {"build": 2, "light": 7, "shared": 5})
            self.assertEqual(st["settings"]["LONGSHOT_QUEUE_GPU_SHARED"], {"value": "5", "from": "environment"})
            self.assertEqual(st["settings"]["LONGSHOT_QUEUE_LIGHT_SLOTS"], {"value": "7", "from": "file"})
            self.assertEqual(st["settings"]["LONGSHOT_QUEUE_BUILD_SLOTS"], {"value": "2", "from": "default"})
            self.assertEqual(os.path.normcase(st["settings_file"]),
                             os.path.normcase(os.path.join(env["LONGSHOT_DEV_HOME"], "config", "job_queue.json")))
            for k in ("games", "memory", "disk_free_gb", "cpus", "measuring", "builds_outside", "queue", "state"):
                self.assertIn(k, st)
            out = subprocess.run([sys.executable, "-I", "-B", SCRIPT, "queue", "history", "--json"], env=env,
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual((out.returncode, json.loads(out.stdout)["jobs"]), (0, []), out.stderr)


class RealOrder(unittest.TestCase):
    """Real jobs on a queue of their own, on any OS: a job moved first starts first, and a waiting job reads
    job_queue.json again, so a slot opened there starts it without a restart"""

    def wait_for(self, qdir, test, what, secs=30):
        end = time.time() + secs
        while time.time() < end:
            ts = q.read_tickets(qdir, clean=False)
            if test(ts):
                return ts
            time.sleep(0.1)
        self.fail("never: %s (%s)" % (what, [(t["name"], t["state"]) for t in q.read_tickets(qdir, clean=False)]))

    def job(self, env, name, mode, *code):
        p = subprocess.Popen([sys.executable, "-I", "-B", SCRIPT, "queue", "run", name, "--mode", mode, "--",
                              sys.executable, "-c"] + list(code), env=env, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        self.addCleanup(lambda: p.poll() is None and (p.kill(), p.wait()))
        return p

    def test_moved_job_starts_first(self):
        with tempfile.TemporaryDirectory() as d:
            env, gate, log = queue_env(d), os.path.join(d, "gate"), os.path.join(d, "log")
            open(gate, "w").close()
            qdir = env["LONGSHOT_QUEUE_DIR"]
            hold = self.job(env, "hold", "gpu", "import os, sys, time\nwhile os.path.exists(sys.argv[1]): time.sleep(0.1)", gate)
            self.wait_for(qdir, lambda ts: any(t["name"] == "hold" and t["state"] == "active" for t in ts), "hold runs")
            write = "import sys; open(sys.argv[1], 'a').write(sys.argv[2] + '\\n')"
            a = self.job(env, "a", "gpu", write, log, "a")
            self.wait_for(qdir, lambda ts: any(t["name"] == "a" for t in ts), "a waits")
            b = self.job(env, "b", "gpu", write, log, "b")
            self.wait_for(qdir, lambda ts: any(t["name"] == "b" for t in ts), "b waits")
            out = subprocess.run([sys.executable, "-I", "-B", SCRIPT, "queue", "move", "b", "--first"], env=env,
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(out.returncode, 0, out.stderr)
            self.assertIn("b is 1 of 2 waiting", out.stderr)
            os.remove(gate)
            self.assertEqual((hold.wait(60), b.wait(60), a.wait(60)), (0, 0, 0))
            with open(log) as f:
                self.assertEqual(f.read().split(), ["b", "a"])

    def test_waiting_job_reads_the_settings_again(self):
        with tempfile.TemporaryDirectory() as d:
            env = queue_env(d)
            write_settings(env, {"LONGSHOT_QUEUE_LIGHT_SLOTS": 0})   # (not build's: a PC with room opens BUILD_SLOTS_MAX)
            qdir = env["LONGSHOT_QUEUE_DIR"]
            p = self.job(env, "late", "light", "pass")
            self.wait_for(qdir, lambda ts: any(t["name"] == "late" for t in ts), "late waits")
            time.sleep(1)
            self.assertIsNone(p.poll())   # (no light slot)
            write_settings(env, {"LONGSHOT_QUEUE_LIGHT_SLOTS": 1})
            self.assertEqual(p.wait(q.RELOAD + 20), 0)


@unittest.skipIf(os.name == "nt", "the shell commands below")
class RealQueue(unittest.TestCase):
    def run_two(self, mode):
        with tempfile.TemporaryDirectory() as d:
            env = dict(os.environ, LONGSHOT_QUEUE_DIR=os.path.join(d, "q"), LONGSHOT_QUEUE_STATE=os.path.join(d, "s"),
                       LONGSHOT_QUEUE_SCOPE="0", LONGSHOT_QUEUE_MIN_FREE_GB="0", LONGSHOT_QUEUE_MAX_PRESSURE="100",
                       LONGSHOT_QUEUE_MAX_SWAP_GB="100000")
            for k in ("LONGSHOT_JOB",):
                env.pop(k, None)
            marks = os.path.join(d, "marks")
            cmd = lambda n: [sys.executable, "-I", SCRIPT, "queue", "run", n, "--mode", mode, "--",
                             sys.executable, "-c", "import time; f=open(%r, 'a'); f.write('%s+ %%f\\n' %% time.time()); "
                             "f.flush(); time.sleep(1.5); f.write('%s- %%f\\n' %% time.time())" % (marks, n, n)]
            a = subprocess.Popen(cmd("a"), env=env, stderr=subprocess.DEVNULL)
            time.sleep(0.4)
            b = subprocess.Popen(cmd("b"), env=env, stderr=subprocess.DEVNULL)
            self.assertEqual((a.wait(30), b.wait(30)), (0, 0))
            with open(marks) as f:
                t = {line.split()[0]: float(line.split()[1]) for line in f}
            return t["b+"] < t["a-"]   # (b started while a still ran)

    def test_exclusive_one_at_a_time_shared_together(self):
        self.assertFalse(self.run_two("gpu"))
        self.assertTrue(self.run_two("shared"))


class WindowsPlayers(unittest.TestCase):
    """The Windows code over a made-up process table: Toolhelp's (pid: parent, program) and each process's command line and
    environment as its PEB holds them. Main returned "nobody" on Windows whatever ran"""
    PROCS = {   # (pid: (parent, program, command line, environment block; None: its memory can't be read))
        4: (0, "System", None, None),
        40: (4, "longshot.exe", '"C:\\Games\\Longshot\\longshot.exe"', "=C:=C:\\Games\0PATH=C:\\x\0"),
        41: (4, "Longshot.exe", "longshot.exe --x", "LONGSHOT_JOB=fps\0PATH=C:\\x\0"),
        42: (4, "longshot.exe", "longshot.exe --prepare-shaders", "PATH=C:\\x\0"),
        43: (4, "longshot.exe", None, None),
        50: (4, "python.exe", 'python.exe -I C:\\src\\nx2\\build.py --jobs 4', "PATH=C:\\x\0"),
        51: (4, "python.exe", "python.exe -I nx2/make_game.py", "LONGSHOT_JOB=b1\0"),
        52: (4, "python.exe", "python.exe -c pass", "PATH=C:\\x\0"),
        53: (60, "python.exe", "python.exe nx2/build.py", "PATH=C:\\x\0"),
        60: (4, "cmd.exe", "cmd /c x", "PATH=C:\\x\0"),
        61: (60, "notepad.exe", "notepad", "PATH=C:\\x\0"),
        62: (61, "conhost.exe", "conhost", "PATH=C:\\x\0"),   # (61 is a pid used again: started before its "parent")
    }
    BORN = {60: 10, 61: 15, 53: 20, 62: 1}

    def setUp(self):
        self.read = []
        self.PROCS = dict(self.PROCS)

        def params(pid):
            self.read.append(pid)
            p = self.PROCS.get(pid)
            return None if p is None or p[2] is None else (p[2], p[3] + "\0")
        split = lambda cmd: [a.strip('"') for a in cmd.split()]   # (CommandLineToArgvW enough for these)
        self.patches = [mock.patch.object(common, "WINDOWS", True),
                        mock.patch.object(procs, "_win_snapshot", lambda: {k: v[:2] for k, v in self.PROCS.items()}),
                        mock.patch.object(procs, "_win_params", params),
                        mock.patch.object(procs, "_win_split", split),
                        mock.patch.object(procs, "_win_start", lambda pid: self.BORN.get(pid, 0) if pid in self.PROCS else None),
                        mock.patch.dict(os.environ, {"LONGSHOT_QUEUE_PLAYING_FILE": ""})]
        for m in self.patches:
            m.start()
        self.s = dict(q.DEFAULTS)

    def tearDown(self):
        for m in reversed(self.patches):
            m.stop()

    def test_games(self):
        games = {g["pid"]: g["job"] for g in q.game_procs(self.s)}
        self.assertEqual(games, {40: "", 41: "fps", 42: "prepare", 43: None})
        self.assertFalse({4, 50, 60, 61} & set(self.read), "only the games' and pythons' memory is read")
        self.assertEqual(procs.env_of(40), {"PATH": "C:\\x"}, "the block's =C: entries are no variables")

    def test_playing(self):
        with mock.patch.object(q.time, "sleep"):
            self.assertTrue(q.user_playing(self.s), "a longshot.exe of nobody's job: someone is playing")
            del self.PROCS[40]
            self.assertFalse(q.user_playing(self.s), "a job's game, shader preparation, an unreadable one: nobody")

    def test_status(self):
        out = io.StringIO()
        with mock.patch.object(q, "read_tickets", lambda *a, **k: []), \
                contextlib.redirect_stdout(out):
            q.status(self.s)
        self.assertIn("playing: longshot.exe (pid 40)", out.getvalue())
        self.assertIn("game: Longshot.exe pid 41 under job fps", out.getvalue())
        self.assertIn("a build outside the queue: pid 50", out.getvalue())

    def test_builds_outside(self):
        self.assertEqual(q.heavy_procs(self.s), [50, 53])
        self.assertEqual(q.heavy_procs(self.s, procs.tree(60)), [50], "a job's tree is its own")

    def test_tree(self):
        self.assertEqual(sorted(procs.tree(60)), [53, 60, 61], "61's 62 is older than 61: a pid used again")


@unittest.skipUnless(os.name == "nt", "Windows' processes")
class WindowsPlayersReal(unittest.TestCase):
    """Real processes: a copy of ping.exe named longshot.exe, with and without LONGSHOT_JOB, read through Toolhelp and PEB"""
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.exe = os.path.join(self.d, "longshot.exe")
        shutil.copy(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "PING.EXE"), self.exe)
        self.procs = []

    def tearDown(self):
        for p in self.procs:
            p.kill()
            p.wait()
        shutil.rmtree(self.d, ignore_errors=True)

    def start(self, job=None, args=("-n", "60", "127.0.0.1")):
        env = {k: v for k, v in os.environ.items() if k != "LONGSHOT_JOB"}
        if job:
            env["LONGSHOT_JOB"] = job
        p = subprocess.Popen([self.exe, *args], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.procs.append(p)
        return p.pid

    def test_a_game_and_a_jobs_game(self):
        mine, jobs = self.start(), self.start(job="probe")
        time.sleep(0.5)
        s = dict(q.DEFAULTS)
        games = {g["pid"]: g for g in q.game_procs(s)}
        self.assertEqual((games[mine]["job"], games[jobs]["job"]), ("", "probe"))
        self.assertEqual(procs.argv_of(jobs)[1:], ["-n", "60", "127.0.0.1"])
        with mock.patch.dict(os.environ, {"LONGSHOT_QUEUE_PLAYING_FILE": ""}):
            self.assertTrue(q.user_playing(s))
        self.assertIn(jobs, procs.tree(os.getpid()), "the test's own children are in its tree")

    def test_a_build_outside_the_queue(self):
        script = os.path.join(self.d, "nx2", "build.py")
        os.makedirs(os.path.dirname(script))
        with open(script, "w") as f:
            f.write("import time\ntime.sleep(60)\n")
        p = subprocess.Popen([sys.executable, "-I", script])
        self.procs.append(p)
        time.sleep(0.5)
        self.assertIn(p.pid, q.heavy_procs(dict(q.DEFAULTS)))
        self.assertNotIn(p.pid, q.heavy_procs(dict(q.DEFAULTS), procs.tree(os.getpid())))


@unittest.skipUnless(os.name == "nt", "Windows' job object")
class WindowsTree(unittest.TestCase):
    """On Windows a job's command and what it starts end with the job (a real queue in a temporary folder): cancel ends the
    command's own children too, so does a runner killed outright (its job object), and a command that ends by itself leaves
    what it started running. Before the job object a cancelled job's children ran on: builds and games beside the next job"""
    GRAND = ("import os, sys, time; open(sys.argv[1] + '.tmp', 'w').write(str(os.getpid())); "
             "os.replace(sys.argv[1] + '.tmp', sys.argv[1]); time.sleep(120)")

    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.env = dict(os.environ, LONGSHOT_QUEUE_DIR=os.path.join(self.d, "q"), LONGSHOT_QUEUE_STATE=os.path.join(self.d, "s"),
                        LONGSHOT_QUEUE_SCOPE="0", LONGSHOT_QUEUE_MIN_FREE_GB="0", LONGSHOT_QUEUE_MAX_PRESSURE="100",
                        LONGSHOT_QUEUE_MAX_SWAP_GB="100000")
        for k in ("LONGSHOT_JOB",):
            self.env.pop(k, None)
        self.pidfile = os.path.join(self.d, "grandchild")
        self.grand = None

    def tearDown(self):
        if self.grand and procs._win_start(self.grand) is not None:
            subprocess.run(["taskkill", "/F", "/PID", str(self.grand)], capture_output=True)
        subprocess.run(["cmd", "/c", "rmdir", "/s", "/q", self.d], capture_output=True)

    def start(self, waits):
        """A runner whose command starts a grandchild, then waits for it (waits) or ends at once; the grandchild's pid"""
        inner = "import subprocess, sys; p = subprocess.Popen([sys.executable, '-c', %r, %r])%s" % (
            self.GRAND, self.pidfile, "; p.wait()" if waits else "")
        runner = subprocess.Popen([sys.executable, "-I", SCRIPT, "queue", "run", "tree", "--mode", "light", "--",
                                   sys.executable, "-c", inner], env=self.env, stderr=subprocess.DEVNULL)
        for _ in range(200):
            if os.path.exists(self.pidfile):
                break
            time.sleep(0.1)
        with open(self.pidfile) as f:
            self.grand = int(f.read())
        return runner

    def gone(self, pid):
        for _ in range(50):
            if procs._win_start(pid) is None:
                return True
            time.sleep(0.1)
        return False

    def test_cancel_ends_the_commands_children(self):
        runner = self.start(waits=True)
        subprocess.run([sys.executable, "-I", SCRIPT, "queue", "cancel", "tree"], env=self.env, capture_output=True, check=True)
        runner.wait(20)
        self.assertTrue(self.gone(self.grand), "the cancelled job's grandchild still runs")

    def test_a_runner_killed_outright_ends_them(self):
        runner = self.start(waits=True)
        runner.kill()   # (TerminateProcess: no finally runs, as cancel's os.kill did; only the job object is left to act)
        runner.wait(20)
        self.assertTrue(self.gone(self.grand), "a killed runner's grandchild still runs")

    def test_a_command_that_ends_leaves_what_it_started(self):
        runner = self.start(waits=False)
        self.assertEqual(runner.wait(30), 0)
        time.sleep(1)
        self.assertIsNotNone(procs._win_start(self.grand), "the job's end took what its command left running")


if __name__ == "__main__":
    unittest.main()
