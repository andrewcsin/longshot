"""co-op's direct paths through routers that are not the test's loopback: three real sessions (tests/coop_direct_test.c --lab,
built with libjuice) in network namespaces behind simulated routers, with a real relay (scripts/coop_relay.py) outside all of them.
Linux only; nothing is changed on this PC's own network and nothing needs root: the whole lab lives in a user and network
namespace made with `unshare -Urn`, and the test is skipped (it says why, and passes) where that is refused or `ip`, `nsenter`
or iptables's NAT and connection tracking cannot be used in it.

    internet (the relay, 10.0.k.1)  <->  router k (10.0.k.2 outside, 192.168.k.1 inside)  <->  player k (192.168.k.10), k = 1 to 3

Routers 1 and 2 are port-restricted cone NATs (iptables MASQUERADE keeps the source port, so a game's port has one outside port for
every destination, and only what the game sent to is let back in); router 3 gives a new outside port to every destination
(MASQUERADE --random), the kind through which two games cannot punch a hole to each other. The players are Alice (1), Bob (2) and
Carol (3), joined in that order, all three accepting each other, coop_direct=on, the relay's own address their only STUN server:

  * Alice and Bob find a direct path: their LAN addresses mean nothing to each other, so the pair can only be the public addresses
    the relay's STUN answers told each of them (`srflx/srflx`), and their messages go over it, none through the relay.
  * The pairs with Carol find nothing (20 s in the game, 8 s here), stay on the relay, and nothing sent to or by Carol is lost
    or goes over a pair.
  * The relay sees the routers' outside addresses and no inside one: it is outside both.

Run again with the full output for the sessions' own lines (tests/coop_direct_test.c prints one per check).

    python -I -B tests/test_coop_ice_nat.py [--cc gcc]
"""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "network namespaces: Linux only"}

ROOT = Path(__file__).resolve().parents[1]
RELAY = ROOT / "scripts" / "coop_relay.py"
SKIPPED = 77   # (the lab's own exit code for "this PC cannot make it")
SITES = ((1, "alice", "easy"), (2, "bob", "easy"), (3, "carol", "hard"))
PORT = 24680


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(*cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60, **kw)


class Skip(Exception):
    pass


class Lab:
    """The namespaces and what is in them. Everything here runs as root of the user and network namespace `unshare -Urn` made."""

    def __init__(self):
        self.holders = {}   # name -> a process that keeps a network namespace of its own alive

    def hold(self, name):
        self.holders[name] = subprocess.Popen(["unshare", "-n", "sleep", "900"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def pid(self, name):
        return str(self.holders[name].pid)

    def ns(self, name, *cmd):
        r = run("nsenter", "-t", self.pid(name), "-n", *cmd)
        if r.returncode:
            raise Skip("%s in %s: %s" % (" ".join(cmd), name, (r.stdout + r.stderr).strip().splitlines()[-1:] or r.returncode))
        return r

    def here(self, *cmd):
        r = run(*cmd)
        if r.returncode:
            raise Skip("%s: %s" % (" ".join(cmd), (r.stdout + r.stderr).strip().splitlines()[-1:] or r.returncode))

    def build(self):
        for k, _, _ in SITES:
            self.hold("nat%d" % k), self.hold("host%d" % k)
        deadline = time.monotonic() + 5
        own = os.readlink("/proc/self/ns/net")
        while time.monotonic() < deadline and any(os.readlink("/proc/%s/ns/net" % self.pid(n)) == own for n in self.holders):
            time.sleep(0.05)   # (each holder is in its own namespace once `unshare` has run)
        if any(os.readlink("/proc/%s/ns/net" % self.pid(n)) == own for n in self.holders):
            raise Skip("`unshare -n` made no network namespace")
        self.here("ip", "link", "set", "lo", "up")
        for n in self.holders:
            self.ns(n, "ip", "link", "set", "lo", "up")
        self.here("sysctl", "-qw", "net.ipv4.ip_forward=1")   # (this namespace is the internet: it carries one router's traffic to the other)
        for k, _, kind in SITES:
            nat, host = "nat%d" % k, "host%d" % k
            self.here("ip", "link", "add", "v%d" % k, "type", "veth", "peer", "name", "wan%d" % k, "netns", self.pid(nat))
            self.here("ip", "link", "add", "lan%d" % k, "type", "veth", "peer", "name", "eth%d" % k, "netns", self.pid(host))
            self.here("ip", "link", "set", "lan%d" % k, "netns", self.pid(nat))
            self.here("ip", "addr", "add", "10.0.%d.1/24" % k, "dev", "v%d" % k)
            self.here("ip", "link", "set", "v%d" % k, "up")
            self.ns(nat, "ip", "addr", "add", "10.0.%d.2/24" % k, "dev", "wan%d" % k)
            self.ns(nat, "ip", "addr", "add", "192.168.%d.1/24" % k, "dev", "lan%d" % k)
            self.ns(nat, "ip", "link", "set", "wan%d" % k, "up")
            self.ns(nat, "ip", "link", "set", "lan%d" % k, "up")
            self.ns(nat, "ip", "route", "add", "default", "via", "10.0.%d.1" % k)
            self.ns(nat, "sysctl", "-qw", "net.ipv4.ip_forward=1")
            self.ns(host, "ip", "addr", "add", "192.168.%d.10/24" % k, "dev", "eth%d" % k)
            self.ns(host, "ip", "link", "set", "eth%d" % k, "up")
            self.ns(host, "ip", "route", "add", "default", "via", "192.168.%d.1" % k)
            # nothing new comes in from outside (what the router did not see go out first is dropped); what goes out is rewritten
            self.ns(nat, "iptables", "-A", "FORWARD", "-i", "wan%d" % k, "-m", "conntrack", "--ctstate", "NEW", "-j", "DROP")
            self.ns(nat, "iptables", "-A", "INPUT", "-i", "wan%d" % k, "-m", "conntrack", "--ctstate", "NEW", "-j", "DROP")
            rule = ["iptables", "-t", "nat", "-A", "POSTROUTING", "-o", "wan%d" % k, "-j", "MASQUERADE"]
            self.ns(nat, *rule, *(["--random"] if kind == "hard" else []))
        # a router really rewrites a game's datagram: one that goes from player 1's LAN to the internet must come out as 10.0.1.2
        self.ns("host1", "ping", "-c", "1", "-W", "2", "10.0.1.1")

    def close(self):
        for p in self.holders.values():
            p.kill()
            p.wait()


def start_relay():
    p = subprocess.Popen([sys.executable, "-I", str(RELAY), "--host", "0.0.0.0", "--port", str(PORT), "--log-joins", "--log-addrs"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    line = p.stdout.readline()
    if "listening" not in line:
        p.kill()
        raise RuntimeError("the relay did not start: " + line)
    log = [line.rstrip()]

    def read():
        try:
            for l in p.stdout:
                log.append(l.rstrip())
        except (OSError, ValueError):
            pass
    t = threading.Thread(target=read, daemon=True)
    t.start()
    return p, log


def inside(exe, workdir):
    """In the namespace: the lab, the relay, the three players; the result is this process's exit code."""
    lab = Lab()
    try:
        try:
            lab.build()
        except (Skip, OSError) as e:
            print("SKIP: the lab cannot be made here: %s" % (e,))
            return SKIPPED
        relay, relay_log = start_relay()
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")
        procs = {}
        try:
            for k, role, _ in SITES:
                procs[role] = subprocess.Popen(["nsenter", "-t", lab.pid("host%d" % k), "-n", exe, "--lab", role, "--dir", workdir, "--ports", "24690",
                                                "--relay", "10.0.%d.1:%d" % (k, PORT)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
            outputs, codes = {}, {}
            for role, p in procs.items():
                try:
                    outputs[role], _ = p.communicate(timeout=300)
                except subprocess.TimeoutExpired:
                    p.kill()
                    outputs[role], _ = p.communicate()
                    outputs[role] += "\n(killed after 300 s)"
                codes[role] = p.returncode
        finally:
            for p in procs.values():
                if p.poll() is None:
                    p.kill()
            relay.kill()
            relay.wait()
        for role in procs:
            print("--- %s: exit %d" % (role, codes[role]))
            print(outputs[role].rstrip())
        failed = [r for r in procs if codes[r] != 0 or "coop-direct-test: passed" not in outputs[r]]
        needed = ["lab alice: direct with member 2: srflx/srflx", "lab bob: direct with member 1: srflx/srflx", "lab alice: relay with member 3",
                  "lab bob: relay with member 3", "lab carol: relay with member 1", "lab carol: relay with member 2"]
        for line in needed:
            if not any(line in o for o in outputs.values()):
                failed.append("missing: " + line)
        text = "\n".join(relay_log)
        for outside in ("10.0.1.2", "10.0.2.2", "10.0.3.2"):
            if outside not in text:
                failed.append("the relay never saw %s" % outside)
        if "192.168." in text:
            failed.append("the relay saw an address of a network behind a router")
        if failed:
            print("--- the relay's log ---\n" + text)
            print("FAIL: " + ", ".join(failed))
            return 1
        print("PASS: Alice and Bob, behind port-restricted routers, found a direct path (srflx/srflx) with the relay outside both; the pairs with "
              "Carol, behind a router that picks a port for every destination, stayed on the relay with nothing lost")
        return 0
    finally:
        lab.close()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--inside", nargs=2, metavar=("EXE", "DIR"), help=argparse.SUPPRESS)
    a = p.parse_args()
    if a.inside:
        return inside(*a.inside)
    if not sys.platform.startswith("linux"):
        print("SKIP: network namespaces: Linux only")
        return 0
    missing = [t for t in ("unshare", "nsenter", "ip", "iptables", "sysctl", "ping") if not shutil.which(t)]
    if missing:
        print("SKIP: this PC lacks %s" % ", ".join(missing))
        return 0
    try:
        r = run("unshare", "-Urn", "true")
    except (OSError, subprocess.TimeoutExpired) as e:
        print("SKIP: unshare -Urn failed: %s" % e)
        return 0
    if r.returncode:
        print("SKIP: this PC does not allow an unprivileged user and network namespace (unshare -Urn): %s" % (r.stdout + r.stderr).strip())
        return 0
    direct = load("direct_for_nat_lab", ROOT / "tests" / "test_coop_direct.py")
    with tempfile.TemporaryDirectory(prefix="longshot-coop-nat-") as temp:
        temp = Path(temp)
        exe = direct.compile_fixture(a.cc, temp, "juice_lab", ["-fsanitize=address"] if os.name != "nt" else [], True) or \
            direct.compile_fixture(a.cc, temp, "juice_lab_plain", [], True)
        work = temp / "signals"
        work.mkdir()
        r = subprocess.run(["unshare", "-Urn", sys.executable, "-I", "-B", str(Path(__file__).resolve()), "--inside", str(exe), str(work)], timeout=600)
        if r.returncode == SKIPPED:
            return 0
        return 1 if r.returncode else 0


if __name__ == "__main__":
    sys.exit(main())
