"""Soaks of the co-op session layer through the relay script and the hosted C relay: hundreds of joins and leaves, a relay killed
and started again, members that end without a goodbye; the sessions' threads, files, sockets and memory and the relay's tables
counted as they go. Not part of tests/run_all.py (it takes minutes): run it by hand, e.g.

    python -I -B tests/soak_coop.py --relay script --scenario cycle --cycles 500 --build asan --out /tmp/soak1
    python -I -B tests/soak_coop.py --relay c --scenario restart --cycles 50 --build plain --out /tmp/soak2

    --relay script|c       scripts/coop_relay.py (through tests/soak_relay.py) or host/coop_relay.c (the fixture's --serve-soak)
    --scenario             cycle | newroom | restart | restartn (the relay restarts with a full room: --members M joiners) | vanish | gone (the room is
                           really gone after a restart: no storm of asking) | nomaker (a removal where the relay has no maker) (tests/coop_soak_test.c)
    --build                plain | asan (AddressSanitizer, UBSan, LeakSanitizer) | tsan (ThreadSanitizer); the client's and the C relay's
    --raise-joins          the network's join budget 1000 a second instead of 1 in 3 s (SOAK_JOIN_RATE); the default budget is the relay's own
    --relay-args           more options for the script ("--rooms-per-network 100000 --max-rooms 100000")
    --down                 restart: how long the relay stays down each time, in seconds, cycled ("0.05,0.5,2")
    --skew MS              restart: the maker's session takes the relay as lost this much later than the joiner's (+: the joiner asks for the room first), or earlier (-)
    --max-back MS          restart: both must be back in the room within this long of the relay's return
    --window S             gone with --retry 1: how long the session that keeps its room is watched (25)
    --linger S             after the client ends, keep sampling the relay for up to S s, to see its rooms close by themselves

It writes OUT/result.json (every sample, the rates and the verdict), OUT/client.log (the sessions' own log) and OUT/relay.log.
Linux only. Exit 0 when the fixture passed, nothing grew and nothing was left behind."""
import argparse
import json
import os
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FLAGS = {"plain": [], "asan": ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], "tsan": ["-fsanitize=thread"]}


def compile_fixture(build, folder, direct=False):
    """The fixture's path. direct: with host/coop_path.c, host/coop_ice_juice.c and libjuice's objects (as tests/test_coop_direct.py's real run)."""
    flags = FLAGS[build]
    suffix = "-direct" if direct else ""
    mono = folder / ("mono-%s.o" % build)
    exe = folder / ("soak-%s%s" % (build, suffix))
    run = lambda cmd, **kw: subprocess.run(cmd, capture_output=True, text=True, timeout=900, **kw)
    r = run(["gcc", "-std=c99", "-O2", "-w", "-c", str(ROOT / "third_party/monocypher/monocypher.c"), "-o", str(mono)] + flags)
    objects, extra_sources, extra_flags = [str(mono)], [], []
    if direct and r.returncode == 0:
        juice = ROOT / "third_party" / "libjuice"
        objdir = folder / ("juice-" + build)
        objdir.mkdir(exist_ok=True)
        defines = ["-DUSE_NETTLE=0", "-DJUICE_STATIC", "-DRELEASE=1", "-DNO_SERVER", "-DJUICE_ENABLE_LOCALHOST_ADDRESS=1"]
        r = run(["gcc", "-std=gnu11", "-O1", "-g", "-w", *defines, *flags, "-pthread", "-I" + str(juice / "include"), "-I" + str(juice / "include" / "juice"),
                 "-I" + str(juice / "src"), "-c", *sorted(str(p) for p in (juice / "src").glob("*.c"))], cwd=str(objdir))
        objects += sorted(str(p) for p in objdir.glob("*.o"))
        extra_sources = [str(ROOT / "host/coop_path.c"), str(ROOT / "host/coop_ice_juice.c")]
        extra_flags = ["-DCOOP_SOAK_DIRECT", "-DJUICE_STATIC", "-I" + str(juice / "include")]
    if r.returncode == 0:
        r = run(["gcc", "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "host"), "-I" + str(ROOT / "tests"),
                 *extra_flags, str(ROOT / "tests/coop_soak_test.c"), str(ROOT / "host/coop.c"), str(ROOT / "host/coop_net.c"), str(ROOT / "host/coop_portmap.c"), str(ROOT / "host/coop_upnp.c"),
                 str(ROOT / "host/coop_proto.c"), *extra_sources, *objects, "-o", str(exe)] + flags + ["-pthread"])
    if r.returncode:
        raise SystemExit("the fixture does not compile:\n" + r.stdout + r.stderr)
    return exe


def free_ports(count):
    """The first of count UDP ports in a row, free at this moment."""
    import random
    import socket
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
    raise SystemExit("no free UDP ports")


def free_port():
    import socket
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def proc_info(pid):
    """Threads, open files, sockets and resident memory of a process, from /proc; {} when it is gone."""
    out = {}
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    out["rss_kb"] = int(line.split()[1])
                elif line.startswith("Threads:"):
                    out["threads"] = int(line.split()[1])
        names = os.listdir("/proc/%d/fd" % pid)
        out["fds"] = len(names)
        out["sockets"] = sum(os.readlink("/proc/%d/fd/%s" % (pid, n)).startswith("socket:") for n in names if os.path.exists("/proc/%d/fd/%s" % (pid, n)))
    except OSError:
        pass
    return out


class Relay:
    def __init__(self, kind, port, exe, build, relay_args, env):
        self.kind, self.port, self.exe, self.build, self.extra, self.env = kind, port, exe, build, relay_args, env
        self.p, self.log, self.stats, self.reader, self.starts = None, [], [], None, 0

    def command(self):
        if self.kind == "script":
            return [sys.executable, "-I", str(ROOT / "tests/soak_relay.py"), "--host", "127.0.0.1", "--port", str(self.port), "--log-joins"] + self.extra
        return [str(self.exe), "--serve-soak", str(self.port)]

    def _read(self, out):
        try:
            for line in out:
                line = line.rstrip()
                if line.startswith("relay-stat "):
                    self.stats.append(json.loads(line[len("relay-stat "):]))
                else:
                    self.log.append("%.3f %s" % (time.time(), line))
        except (OSError, ValueError):
            pass

    def start(self):
        env = dict(os.environ, **self.env)
        self.p = subprocess.Popen(self.command(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
        self.starts += 1
        ready = self.p.stdout.readline()
        self.log.append("%.3f %s" % (time.time(), ready.rstrip()))
        if "listening" not in ready:
            raise SystemExit("the relay did not start: " + ready)
        self.reader = threading.Thread(target=self._read, args=(self.p.stdout,), daemon=True)
        self.reader.start()

    def kill(self):
        if self.p:
            self.p.kill()
            self.p.wait()
            self.reader.join(5)
            self.p.stdout.close()
            self.log.append("%.3f (the relay was killed)" % time.time())
            self.p = None

    def stop(self):
        """SIGTERM: a normal exit (the C relay's sanitizers read its heap then); returns its exit code."""
        if not self.p:
            return None
        self.p.send_signal(signal.SIGTERM)
        try:
            code = self.p.wait(30)
        except subprocess.TimeoutExpired:
            self.p.kill()
            code = self.p.wait()
        self.reader.join(5)
        self.p.stdout.close()
        self.p = None
        return code

    def sample(self, timeout=10):
        """The relay's own tables (SIGUSR1) and its process's threads, files, sockets and memory."""
        before = len(self.stats)
        info = proc_info(self.p.pid)
        self.p.send_signal(signal.SIGUSR1)
        end = time.time() + timeout
        while len(self.stats) == before and time.time() < end:
            time.sleep(0.02)
        tables = dict(self.stats[-1]) if len(self.stats) > before else {}
        info.update({k: v for k, v in tables.items() if k not in info})
        info["t"] = time.time()
        return info


def slope(points):
    """Least-squares slope of [(x, y)] (y per x), or None."""
    n = len(points)
    if n < 3:
        return None
    mx, my = sum(x for x, _ in points) / n, sum(y for _, y in points) / n
    den = sum((x - mx) ** 2 for x, _ in points)
    return sum((x - mx) * (y - my) for x, y in points) / den if den else None


def analyse(samples, series):
    """Per series, the value after the first fifth of the cycles (warm-up), at the end, the change and the slope per 100 cycles."""
    out = {}
    if len(samples) < 4:
        return out
    warm = samples[max(1, len(samples) // 5)]
    for name, get in series.items():
        pts = [(s["cycle"], get(s)) for s in samples if get(s) is not None]
        if len(pts) < 4:
            continue
        w = next((v for c, v in pts if c >= warm["cycle"]), pts[0][1])
        sl = slope([p for p in pts if p[0] >= warm["cycle"]])
        out[name] = {"warm": w, "end": pts[-1][1], "change": pts[-1][1] - w, "per_100_cycles": None if sl is None else round(sl * 100, 2),
                     "max": max(v for _, v in pts)}
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--relay", choices=("script", "c"), required=True)
    ap.add_argument("--scenario", choices=("cycle", "newroom", "roomlimit", "names", "restart", "restartn", "vanish", "gone", "nomaker"), required=True)
    ap.add_argument("--cycles", type=int, default=100)
    ap.add_argument("--every", type=int, default=0, help="sample every K cycles (default: cycles/25)")
    ap.add_argument("--build", choices=tuple(FLAGS), default="plain")
    ap.add_argument("--direct", choices=("probe", "on"), help="the sessions look for a direct path to each member they accept (libjuice over loopback; coop_direct=probe or on)")
    ap.add_argument("--real-timing", action="store_true", help="the game's own ping, silence and retry times instead of the tests' short ones")
    ap.add_argument("--raise-joins", action="store_true")
    ap.add_argument("--relay-args", default="")
    ap.add_argument("--down", default="0.05,0.5,2")
    ap.add_argument("--skew", type=int, default=0)
    ap.add_argument("--max-back", type=int, default=0)
    ap.add_argument("--window", type=int, default=25)
    ap.add_argument("--retry", type=int, default=None, help="the sessions keep their room (HOS_COOP_AUTO): default 1 for restart and vanish, 0 (the Co-op tab's) for the others")
    ap.add_argument("--members", type=int, default=7)
    ap.add_argument("--linger", type=int, default=0)
    ap.add_argument("--out", required=True)
    ap.add_argument("--exe", help="a fixture already compiled by compile_fixture (the same --build and --direct): not compiled again")
    a = ap.parse_args()
    if sys.platform != "linux":
        raise SystemExit("Linux only")
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    every = a.every or max(1, a.cycles // 25)
    exe = Path(a.exe) if a.exe else compile_fixture(a.build, out, direct=bool(a.direct))
    env = {"SOAK_JOIN_RATE": "1000"} if a.raise_joins else {}
    if a.build == "asan":
        env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=0"
    port = free_port()
    relay = Relay(a.relay, port, exe, a.build, a.relay_args.split(), env)
    relay.start()
    cmd = [str(exe), "--soak", a.scenario, "--server", "127.0.0.1:%d" % port, "--cycles", str(a.cycles), "--every", str(every), "--log",
           str(out / "client.log"), "--retry", str(a.retry if a.retry is not None else int(a.scenario in ("restart", "restartn", "vanish"))), "--members", str(a.members),
           "--skew", str(a.skew), "--max-back", str(a.max_back), "--window", str(a.window)] + (
        ["--real-timing"] if a.real_timing else []) + (["--direct", a.direct, "--ports", str(free_ports(64))] if a.direct else [])
    t_start = time.time()
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=dict(os.environ, **env))
    timer = threading.Timer(3 * 3600, p.kill)
    timer.start()
    samples, lines, cycle_rows, restarts, direct_rows = [], [], [], [], []
    down = [float(x) for x in a.down.split(",")]
    base = None
    try:
        for line in p.stdout:
            line = line.rstrip()
            lines.append(line)
            if line.startswith("soak-stat "):
                fields = dict(f.split("=", 1) for f in line.split()[2:] if "=" in f)
                tag = line.split()[1]
                row = {"tag": tag, "cycle": int(fields["cycle"]), "client": {k: int(v) for k, v in fields.items() if k != "cycle"}}
                if tag != "baseline":
                    row["relay"] = relay.sample() if relay.p else {}
                    samples.append(row)
                else:
                    base = row["client"]
            elif line.startswith("soak-cycle "):
                cycle_rows.append(line)
            elif line.startswith("soak-direct "):
                direct_rows.append(line)
            elif "relay stats now" in line:   # (scenario gone: what the relay counted since it was started again)
                counted = relay.sample().get("stats", {}) if relay.p else {}
                p.stdin.write("stats rx=%d join_charges=%d repeats=%d\n" % (counted.get("rx", -1), counted.get("join_charges", -1), counted.get("repeats", -1)))
                p.stdin.flush()
            elif "restart the relay now" in line:
                wait = down[len(restarts) % len(down)]
                relay.kill()
                time.sleep(wait)
                relay.start()
                restarts.append(wait)
                p.stdin.write("restarted\n")
                p.stdin.flush()
            elif line.startswith(("soak-end", "soak-maker-case", "soak-name", "soak-roomlimit", "soak-gone", "soak-nomaker", "FAIL", "coop-session-test:")) or "Sanitizer" in line or line.startswith("==") or "runtime error" in line:
                print(line, flush=True)
        code = p.wait()
    finally:
        timer.cancel()
        p.stdin.close()
        p.stdout.close()
    wall = time.time() - t_start
    final = relay.sample() if relay.p else {}
    lingering = []
    if a.linger and relay.p:
        end = time.time() + a.linger
        while time.time() < end and (final.get("rooms") or final.get("members_total")):
            time.sleep(20)
            final = relay.sample()
            lingering.append({"t": round(time.time() - t_start), "rooms": final.get("rooms"), "members_total": final.get("members_total"),
                              "by_addr": final.get("by_addr"), "sessions": final.get("sessions"), "rss_kb": final.get("rss_kb")})
    relay_code = relay.stop() if relay.p else None
    (out / "relay.log").write_text("\n".join(relay.log) + "\n")
    relay_sanitizer = [l for l in relay.log if "Sanitizer" in l or "runtime error" in l or l.split(" ", 1)[-1].startswith("==")]
    cl = {"heap": lambda s: s["client"].get("heap"), "rss_kb": lambda s: s["client"].get("rss_kb"), "threads": lambda s: s["client"].get("threads"),
          "fds": lambda s: s["client"].get("fds"), "sockets": lambda s: s["client"].get("sockets")}
    rl = {k: (lambda k: lambda s: s["relay"].get(k))(k) for k in ("rss_kb", "threads", "fds", "sockets", "rooms", "locators", "by_addr", "prefix_rooms",
                                                                   "join_buckets", "challenge_buckets", "reply_buckets", "failed", "members_total",
                                                                   "members_live", "sessions", "blocks", "networks", "banned")}
    result = {
        "relay": a.relay, "scenario": a.scenario, "cycles": a.cycles, "build": a.build, "real_timing": a.real_timing, "raise_joins": a.raise_joins,
        "relay_args": a.relay_args, "wall_s": round(wall, 1), "client_exit": code, "relay_exit_on_sigterm": relay_code, "relay_starts": relay.starts,
        "restarts": restarts, "baseline": base, "client_growth": analyse([s for s in samples if s["tag"] == "cycle"], cl),
        "relay_growth": analyse([s for s in samples if s["tag"] == "cycle"], rl),
        "relay_final": final, "lingering": lingering, "relay_sanitizer": relay_sanitizer, "samples": samples, "cycle_rows": cycle_rows, "direct_rows": direct_rows, "tail": lines[-12:]}
    (out / "result.json").write_text(json.dumps(result, indent=1) + "\n")
    print("soak: %s relay, %s, %d cycles, %s build: client exit %s in %.0f s; result in %s" % (a.relay, a.scenario, a.cycles, a.build, code, wall, out / "result.json"))
    for k, v in {**{"client " + k: v for k, v in result["client_growth"].items()}, **{"relay " + k: v for k, v in result["relay_growth"].items()}}.items():
        print("  %-24s warm %s -> end %s (change %s, %s per 100 cycles)" % (k, v["warm"], v["end"], v["change"], v["per_100_cycles"]))
    print("  relay at the end: " + json.dumps({k: v for k, v in final.items() if k != "stats"}))
    if lingering:
        print("  relay after the client ended: " + json.dumps(lingering[:1] + lingering[-1:]))
    if relay_sanitizer:
        print("  the relay's sanitizer output:\n    " + "\n    ".join(relay_sanitizer[:10]))
    return 0 if code == 0 and not relay_sanitizer and (a.relay != "c" or relay_code in (0, None)) else 1


if __name__ == "__main__":
    sys.exit(main())
