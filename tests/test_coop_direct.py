"""co-op's direct paths (host/coop_path.c, host/coop_ice_juice.c and their seam in host/coop.c), in sessions, without the game:
tests/coop_direct_test.c, compiled with host/coop.c, host/coop_net.c, host/coop_relay.c, host/coop_proto.c and Monocypher, runs
sessions through scripts/coop_relay.py over loopback UDP, one process for each of these runs:

  off          the setting off, and on with no backend in the build: no agent, no PATH message, no thread added
  fake         three sessions and a stand-in for the ICE library whose wire the test controls (tests/coop_ice_fake.c): nothing
               before anyone accepts anyone, a refusal for a player that did not accept, a pair that comes up, one lost when its
               wire is blocked and found again when it opens, consent withdrawn, a member that joins again, hostile datagrams over
               a pair; also with 30 % of what comes from the relay thrown away
  settings     the process's own session reads coop_direct from the environment: on, probe, a value nobody knows, off, unset: the line
               that says what it is, and what the session says in a room; tab: unset, then changed in the room as the Co-op tab's row does
               coop_stun_public (unset, off, a list with entries that cannot be used, a list of nothing usable): what the session says it
               will do with its public STUN servers, never an entry or an address
  cpu          the session thread's CPU with no pair, an idle pair and a pair with traffic (printed; none a busy loop)
  hosted       the room's relay runs on the maker's PC (the process's session) and a second session joins: no pair is made, either way
  on           four sessions and the same stand-in with coop_direct=on: a message goes over a pair once a PROBE came back and the relay
               carries none of it, an ALL message is split by member, a wire blocked one way or both falls back to the relay within the
               silence time with nothing lost and the copies that came by both routes counted as path duplicates and not as lost, a
               wire that opens and closes every 2 s makes and closes no agent, 30 % lost never takes the pair down, consent withdrawn
               between two steps sends the next message through the relay, a flood of good frames is cut by the member's budget
  real         the same pair with libjuice (host/coop_ice_juice.c) over loopback and a STUN server of the fixture: a host pair, the
               server asked once for each agent, no agent, thread or socket left when the sessions leave; and with coop_direct=on,
               messages over the three pairs; and with a public STUN server of the fixture in Alice's and Bob's fallback list, which names
               a public address: asked once for each of the two, from the one socket each player's agents share (the port the first
               server saw), both take its answer, and no thread is left when the sessions leave (the lookup thread ends when it is idle)

The fixture is compiled with AddressSanitizer and UBSan, and (the fake and the real runs) with ThreadSanitizer, where the compiler
has them: libjuice calls back on a thread of its own. In probe mode a direct pair is found and proved with a PROBE and its ECHO,
and every game message still goes through the relay, which each run checks; in on mode the messages go over a pair once it is
proved. The build wiring is checked as text: the game registers libjuice, nx2/build.py compiles it for Linux and for Windows, the
AppImage source tree carries it. tests/test_coop_ice_nat.py runs the same fixture in a NAT lab.

The runs are independent processes (one fixture and one relay each, three or four sessions in the fixture, each with threads of its own),
and some of them are slow (AddressSanitizer, ThreadSanitizer) and wait on timers of the product: a pair is suspect after 1.5 s without a
datagram. Starting all of them at once on a PC with fewer cores than threads made the timers fire by chance, so at most --jobs of them run
at a time: by default the number of cores divided by the most sessions a run has (four), and at least one; COOP_DIRECT_JOBS sets it
without the option. The runs with the most sessions are the longest and start first.

    python -I -B tests/test_coop_direct.py [--cc gcc] [--only off|fake|on|settings|hosted|cpu|real] [--jobs N]
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import random
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import importlib.util

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
MONOCYPHER = ROOT / "third_party" / "monocypher"
JUICE = ROOT / "third_party" / "libjuice"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


session = load("direct_session", ROOT / "tests" / "test_coop_session.py")   # RelayProc, free_udp_port
DEFINES = ["-DUSE_NETTLE=0", "-DJUICE_STATIC", "-DRELEASE=1", "-DNO_SERVER", "-DJUICE_ENABLE_LOCALHOST_ADDRESS=1"]
SOURCES = ["tests/coop_direct_test.c", "tests/coop_ice_fake.c", "host/coop.c", "host/coop_net.c", "host/coop_relay.c",
           "host/coop_portmap.c", "host/coop_upnp.c", "host/coop_proto.c", "host/coop_path.c"]
MOST_SESSIONS = 4   # (the most sessions one run has: the "on" runs; each session has a thread of its own, and so has each pair's agent)
PORTS = object()    # (in a run's arguments: the first of 64 UDP ports in a row that are free when the run starts, not when it was planned)


def cores():
    """The cores this process may run on."""
    try:
        return len(os.sched_getaffinity(0))
    except AttributeError:   # (Windows, macOS)
        return os.cpu_count() or 1


def default_jobs():
    """How many runs at a time: the cores divided by the sessions of the biggest run, and one at least."""
    return max(1, cores() // MOST_SESSIONS)


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=900, **kw)


def first_line(r):
    return ((r.stdout + r.stderr).strip().splitlines() or [""])[-1]


def check_wiring():
    """The build as text: what a test cannot link, the game's own build, has to be right too."""
    main_c = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    sets = [m.start() for m in re.finditer(re.escape("coop_set_direct(&coop_path_ops, &coop_ice_juice);"), main_c)]
    calls = [m.start() for m in re.finditer(re.escape("coop_init();"), main_c)]
    if len(sets) != 1 or len(calls) != 1 or sets[0] > calls[0]:
        raise SystemExit("FAIL: host/hos_main.c must register the path layer and libjuice with coop_set_direct(&coop_path_ops, &coop_ice_juice) once, before coop_init()")
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    for needle, why in (
            ("def juice_jobs(", "nx2/build.py has no juice_jobs: libjuice would not be compiled"),
            ("juice_jobs(cc,", "nx2/build.py never calls juice_jobs"),
            ('JUICE_HOST = ("coop_ice_juice.c",)', "nx2/build.py does not give host/coop_ice_juice.c libjuice's headers"),
            ('"-DJUICE_STATIC"', "nx2/build.py does not compile libjuice as a static library (-DJUICE_STATIC)"),
            ('"-DNO_SERVER"', "nx2/build.py compiles libjuice's server, which co-op never uses (-DNO_SERVER)"),
            ('"-DUSE_NETTLE=0"', "nx2/build.py does not compile libjuice without Nettle (-DUSE_NETTLE=0)"),
            ('"-DWIN32_LEAN_AND_MEAN"', "nx2/build.py does not compile libjuice for Windows with WIN32_LEAN_AND_MEAN")):
        if needle not in build:
            raise SystemExit("FAIL: " + why)
    if "-DJUICE_ENABLE_LOCALHOST_ADDRESS" in build:
        raise SystemExit("FAIL: nx2/build.py compiles libjuice with loopback candidates (JUICE_ENABLE_LOCALHOST_ADDRESS is for tests only)")
    appimage = (ROOT / "scripts" / "linux" / "appimage.sh").read_text(encoding="utf-8")
    if 'cp -a third_party/libjuice "$T/third_party/"' not in appimage:
        raise SystemExit("FAIL: scripts/linux/appimage.sh does not copy third_party/libjuice into the source tree (host/coop_ice_juice.c includes its header)")
    # the Windows part of the statement continues on the next lines
    tail = build[build.index("HOST_LIBS = "):].split("\n\n", 1)[0]
    if '"-lws2_32"' not in tail or '"-lbcrypt"' not in tail:
        raise SystemExit("FAIL: nx2/build.py's Windows HOST_LIBS lack -lws2_32 and -lbcrypt (libjuice needs both)")


def juice_objects(cc, folder, extra, flags):
    """libjuice's objects (the library as it is, no warnings turned into errors) in folder; the process result."""
    sources = sorted(str(p) for p in (JUICE / "src").glob("*.c"))
    return run([cc, "-std=gnu11", "-O1", "-g", "-w", *DEFINES, *flags, *extra, "-I" + str(JUICE / "include"), "-I" + str(JUICE / "include" / "juice"),
                "-I" + str(JUICE / "src"), "-c", *sources], cwd=str(folder))


def compile_fixture(cc, folder, label, sanitizer, with_juice):
    """(path of the fixture, flags) or None when this compiler cannot make it with sanitizer (never for the plain build)."""
    exe = folder / ("coop_direct_test_%s%s" % (label, ".exe" if os.name == "nt" else ""))
    if os.name == "nt":   # (mingw's printf takes its own stdio; Winsock and BCryptGenRandom are coop_net.c's and the library's)
        flags, libs = ["-D__USE_MINGW_ANSI_STDIO=1", "-D_CRT_SECURE_NO_WARNINGS", "-DWIN32_LEAN_AND_MEAN"], ["-lws2_32", "-lbcrypt", "-liphlpapi", "-lwinmm"]   # (winmm: the --cpu run raises the timer as the game does)
    else:
        flags, libs = ["-pthread"], []
    extra = sanitizer if os.name != "nt" else []
    mono = folder / ("monocypher_%s.o" % label)
    r = run([cc, "-std=c99", "-O2", "-w", "-c", str(MONOCYPHER / "monocypher.c"), "-o", str(mono), *extra])
    objects = [str(mono)]
    sources = [str(ROOT / s) for s in SOURCES]
    includes = ["-I" + str(ROOT / "host"), "-I" + str(ROOT / "tests")]
    defines = []
    if r.returncode == 0 and with_juice:
        objdir = folder / ("juice_" + label)
        objdir.mkdir()
        r = juice_objects(cc, objdir, extra, flags)
        objects += sorted(str(p) for p in objdir.glob("*.o"))
        sources.append(str(ROOT / "host" / "coop_ice_juice.c"))
        includes += ["-I" + str(JUICE / "include")]
        defines += ["-DJUICE_STATIC", "-DCOOP_TEST_JUICE"]
    if r.returncode == 0:
        r = run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *includes, *defines, *flags, *extra, *sources, *objects,
                 "-o", str(exe), *libs])
    if r.returncode:
        if not extra:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile (%s)" % label)
        print("(not with %s: %s: no %s runs)" % (" ".join(extra), first_line(r), label))
        return None
    print("compiled %s%s" % (label, " with " + " ".join(extra) if extra else ""))
    return exe


def free_ports(count):
    """The first of count UDP ports in a row, free at this moment."""
    for _ in range(200):
        first = random.randrange(20000, 60000 - count)
        held = []
        try:
            for port in range(first, first + count):
                s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                held.append(s)
                s.bind(("127.0.0.1", port))
            return first
        except OSError:
            continue
        finally:
            for s in held:
                s.close()
    raise SystemExit("FAIL: no run of %d free UDP ports" % count)


def run_mode(exe, name, args, env=None):
    """One run of the fixture: (name, passed, its output)."""
    relay = session.RelayProc(session.free_udp_port())
    relay.start()
    cmd = [str(exe)] + args + ["--relay", "127.0.0.1:%d" % relay.port]
    started = time.monotonic()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=str(ROOT), env=dict(os.environ, **(env or {})))
    timer = threading.Timer(600, p.kill)
    timer.start()
    try:
        lines = [line.rstrip() for line in p.stdout]
        code = p.wait()
    finally:
        timer.cancel()
        p.stdout.close()
        relay.stop()
    text = "\n".join(lines)
    ok = code == 0 and "coop-direct-test: passed" in text
    head = "--- %s: %s in %.1f s (exit %d)" % (name, "passed" if ok else "FAILED", time.monotonic() - started, code)
    if not ok or os.environ.get("COOP_TEST_VERBOSE"):
        text += "\n--- the relay's log ---\n" + "\n".join(relay.log[-200:])
    return name, ok, head + "\n" + text


def start_run(run):
    """One planned run, started: the ports it needs are looked for now, not when the run was planned."""
    name, exe, args, env, _ = run
    return run_mode(exe, name, [str(free_ports(64)) if x is PORTS else x for x in args], env)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--only", choices=("off", "fake", "on", "settings", "hosted", "cpu", "real"))
    p.add_argument("--jobs", type=int, default=int(os.environ.get("COOP_DIRECT_JOBS") or 0),
                   help="runs at a time (default: the cores divided by %d, and one at least; COOP_DIRECT_JOBS sets it too)" % MOST_SESSIONS)
    a = p.parse_args()
    jobs = a.jobs if a.jobs > 0 else default_jobs()
    check_wiring()
    asan = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    wants = lambda *names: not a.only or a.only in names
    runs = []   # (name, fixture, arguments, environment, sessions the run has)
    with tempfile.TemporaryDirectory(prefix="longshot-coop-direct-") as temp:
        temp = Path(temp)
        if wants("off", "fake", "on", "settings", "hosted", "cpu"):
            plain = compile_fixture(a.cc, temp, "asan", asan, False) or compile_fixture(a.cc, temp, "plain", [], False)
            runs += [("off", plain, ["--off"], None, 2), ("fake, 0 % lost", plain, ["--fake", "--drop", "0"], None, 3),
                     ("fake, 30 % lost", plain, ["--fake", "--drop", "30"], None, 3), ("on, 0 % lost", plain, ["--on", "--drop", "0"], None, 4),
                     ("on, 30 % lost", plain, ["--on", "--drop", "30"], None, 4)]
            runs.append(("hosted, coop_direct=on", plain, ["--hosted"], None, 2))
            runs.append(("cpu, a direct pair", plain, ["--cpu"], None, 2))
            for value in ("on", "probe", "maybe", "off", "unset", "tab"):   # (one process each: the process's session reads its settings once)
                runs.append(("settings, coop_direct=" + value, plain, ["--settings", value], None, 1))
            for value in ("unset", "off", "list", "none"):   # (coop_stun_public: what the session says it will do with its public STUN servers)
                runs.append(("settings, coop_stun_public=" + value, plain, ["--stun-public", value], None, 1))
            tsan = compile_fixture(a.cc, temp, "tsan", ["-fsanitize=thread"], False) if os.name != "nt" else None
            if tsan:
                runs.append(("fake, ThreadSanitizer", tsan, ["--fake", "--drop", "0"], None, 3))
                runs.append(("on, ThreadSanitizer", tsan, ["--on", "--drop", "0"], None, 4))
        if wants("real"):
            real = compile_fixture(a.cc, temp, "juice", ["-fsanitize=address"] if os.name != "nt" else [], True) or \
                compile_fixture(a.cc, temp, "juice_plain", [], True)
            runs.append(("real, libjuice", real, ["--real", "--ports", PORTS], None, 3))
            runs.append(("real on, libjuice", real, ["--real", "--on", "--ports", PORTS], None, 3))
            runs.append(("real, public STUN fallback, libjuice", real, ["--real", "--public", "--ports", PORTS], None, 3))
            real_tsan = compile_fixture(a.cc, temp, "juice_tsan", ["-fsanitize=thread"], True) if os.name != "nt" else None
            if real_tsan:
                # libjuice (upstream, unmodified) fills a static CRC table at its first use without a lock, and every port range has a
                # thread of its own: this fixture's three players in one process have three, the game one. The same values are written.
                supp = temp / "tsan-libjuice.supp"
                supp.write_text("race:crc32_table\nrace:juice_crc32\n", encoding="utf-8")
                for name, extra in (("real, libjuice, ThreadSanitizer", []), ("real on, libjuice, ThreadSanitizer", ["--on"]),
                                    ("real, public STUN fallback, libjuice, ThreadSanitizer", ["--public"])):
                    runs.append((name, real_tsan, ["--real", *extra, "--ports", PORTS], {"TSAN_OPTIONS": "suppressions=%s exitcode=66" % supp}, 3))
        runs = [r for r in runs if not a.only or r[0].startswith(a.only)]
        # (the runs with the most sessions are the longest: they start first, so that no long one begins last and runs on alone; the
        # results are printed in the order of the plan)
        started = sorted(range(len(runs)), key=lambda i: -runs[i][4])
        with concurrent.futures.ThreadPoolExecutor(max(1, min(jobs, len(runs)))) as pool:
            futures = {i: pool.submit(start_run, runs[i]) for i in started}
            results = [futures[i].result() for i in range(len(runs))]
    failed = [name for name, ok, _ in results if not ok]
    for _, _, text in results:
        print(text)
    if failed:
        print("FAIL: " + ", ".join(failed))
        return 1
    print("PASS: co-op's direct paths, %d runs, %d at a time" % (len(results), min(jobs, len(runs))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
