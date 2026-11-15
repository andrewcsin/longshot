"""A hosted game maps its relay's port through UPnP at its real default gateway, and unmaps it, in a network namespace: no test override.

Linux only; nothing is changed on this PC's own network and nothing needs root: the lab lives in a user and network namespace made with
`unshare -Urn`, and the test is skipped (it says why, and passes) where that is refused or `ip`, `nsenter` or a veth cannot be made.

    router (192.168.1.1: the fake IGD of tests/test_coop_upnp.py, PCP and NAT-PMP answered "unsupported")
        |  a veth pair
    the game (192.168.1.10, default route via 192.168.1.1: tests/coop_portmap_test.c, hosting a room, HOS_COOP_PORTMAP=1)

Nothing names the router to the game: it reads its default gateway from the route table, asks PCP and NAT-PMP at 192.168.1.1:5351,
searches UPnP at 192.168.1.1:1900, fetches the description from 192.168.1.1:5000 and maps with its own LAN address (192.168.1.10,
not 127.0.0.1) as the internal client. Two routers: one that answers the unicast search, and one that answers only the multicast
group (the game's second search; its answer is taken from the gateway alone). Leaving the room, in both, removes the mapping.

    python -I -B tests/test_coop_upnp_ns.py [--cc gcc]
"""
import argparse
import importlib.util
import json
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
SKIPPED = 77   # (the lab's own exit code for "this PC cannot make it")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def run(*cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60, **kw)


class Skip(Exception):
    pass


class Lab:
    """The two namespaces. Everything here runs as root of the user and network namespace `unshare -Urn` made."""

    def __init__(self):
        self.holders = {}

    def hold(self, name):
        self.holders[name] = subprocess.Popen(["unshare", "-n", "sleep", "900"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def pid(self, name):
        return str(self.holders[name].pid)

    def prefix(self, name):
        return ["nsenter", "-t", self.pid(name), "-n"]

    def ns(self, name, *cmd):
        r = run(*self.prefix(name), *cmd)
        if r.returncode:
            raise Skip("%s in %s: %s" % (" ".join(cmd), name, (r.stdout + r.stderr).strip().splitlines()[-1:] or r.returncode))

    def here(self, *cmd):
        r = run(*cmd)
        if r.returncode:
            raise Skip("%s: %s" % (" ".join(cmd), (r.stdout + r.stderr).strip().splitlines()[-1:] or r.returncode))

    def build(self):
        self.hold("router"), self.hold("host")
        own = os.readlink("/proc/self/ns/net")
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and any(os.readlink("/proc/%s/ns/net" % self.pid(n)) == own for n in self.holders):
            time.sleep(0.05)
        if any(os.readlink("/proc/%s/ns/net" % self.pid(n)) == own for n in self.holders):
            raise Skip("`unshare -n` made no network namespace")
        for n in self.holders:
            self.ns(n, "ip", "link", "set", "lo", "up")
        self.here("ip", "link", "add", "vr", "type", "veth", "peer", "name", "eth0", "netns", self.pid("host"))
        self.here("ip", "link", "set", "vr", "netns", self.pid("router"))
        self.ns("router", "ip", "addr", "add", "192.168.1.1/24", "dev", "vr")
        self.ns("router", "ip", "link", "set", "vr", "up")
        self.ns("host", "ip", "addr", "add", "192.168.1.10/24", "dev", "eth0")
        self.ns("host", "ip", "link", "set", "eth0", "up")
        self.ns("host", "ip", "route", "add", "default", "via", "192.168.1.1")
        self.ns("host", "ping", "-c", "1", "-W", "2", "192.168.1.1")

    def close(self):
        for p in self.holders.values():
            p.kill()
            p.wait()


class Router:
    """The fake IGD of tests/test_coop_upnp.py, running in the router's namespace; its mapping table and requests are read over its stdin."""

    def __init__(self, lab, *flags):
        script = ROOT / "tests" / "test_coop_upnp.py"
        self.proc = subprocess.Popen([*lab.prefix("router"), sys.executable, "-I", "-B", str(script), "--serve", "--bind", "192.168.1.1",
                                      "--ssdp-port", "1900", "--http-port", "5000", "--pcp-port", "5351", "--group", "192.168.1.1", *flags],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
        line = self.proc.stdout.readline()
        if not line.startswith("READY"):
            self.proc.kill()
            raise Skip("the fake router did not start: " + line + self.proc.stdout.read())

    def ask(self, text):
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()
        lines = []
        while True:
            line = self.proc.stdout.readline().rstrip("\n")
            if not line:
                raise AssertionError("the fake router ended: " + "\n".join(lines))
            if line == "DONE":
                return lines
            lines.append(line)

    def table(self):
        return json.loads([l for l in self.ask("table") if l.startswith("TABLE ")][0][6:])

    def seen(self):
        lines = self.ask("log")
        searches = [l for l in lines if l.startswith("SEARCHES ")][0].split()
        requests = ["GET" if l.startswith("REQUEST GET") else l.split(" ")[2] for l in lines if l.startswith("REQUEST ")]
        return requests, int(searches[1]), int(searches[2])

    def close(self):
        try:
            self.proc.stdin.write("quit\n")
            self.proc.stdin.flush()
            self.proc.wait(5)
        except (OSError, subprocess.TimeoutExpired):
            self.proc.kill()


def scenario(lab, name, exe, upnp, flags, expect_multicast):
    upnp_tests = upnp
    router = Router(lab, *flags)
    try:
        fixture = upnp_tests.PortmapFixture(exe, None, host=True, prefix=lab.prefix("host"))
        try:
            status = fixture.until("internet can try", timeout=40)
            table = router.table()
            requests, unicast, multicast = router.seen()
            assert status.startswith("hosting: players on the internet can try 8.8.4.4:"), status
            assert len(table) == 1, table
            (key, entry), = table.items()
            port, proto = key.split("/")
            assert proto == "UDP" and entry["client"] == "192.168.1.10" and entry["internal"] == int(port) and entry["lease"] == 600, table
            assert entry["description"] == "Longshot co-op" and entry["remote"] == "", entry
            assert requests == ["GET", "GetExternalIPAddress", "AddPortMapping"], requests
            assert unicast >= 3, (unicast, multicast)
            assert (multicast >= 3) == expect_multicast and (expect_multicast or multicast == 0), (unicast, multicast)
            fixture.command("leave")
            fixture.until("you left", timeout=10)
            assert router.table() == {}, router.table()
            logs = fixture.close()
            assert "coop: hosting: PCP and NAT-PMP are not available; trying UPnP on the same gateway" in logs, logs
            assert "coop: hosting: UPnP UDP mapping, lease 600 seconds; renewed while hosting" in logs, logs
            assert "coop: hosting: UDP mapping removal confirmed by the gateway" in logs, logs
            print("PASS %s: mapped %s/UDP for 192.168.1.10 through the route table's gateway after %d unicast and %d multicast searches; "
                  "%s; leaving removed it" % (name, port, unicast, multicast, " ".join(requests)))
        finally:
            try:
                fixture.close()
            except AssertionError:
                pass
    finally:
        router.close()


def inside(exe):
    lab = Lab()
    try:
        try:
            lab.build()
        except (Skip, OSError) as e:
            print("SKIP: the lab cannot be made here: %s" % (e,))
            return SKIPPED
        upnp = load("upnp_for_ns", ROOT / "tests" / "test_coop_upnp.py")
        try:
            scenario(lab, "unicast router", exe, upnp, (), False)
            scenario(lab, "multicast-only router", exe, upnp, ("--multicast-only",), True)
        except Skip as e:
            print("SKIP: " + str(e))
            return SKIPPED
        except AssertionError as e:
            print("FAIL: %s" % (e,))
            return 1
        return 0
    finally:
        lab.close()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--inside", metavar="EXE", help=argparse.SUPPRESS)
    a = p.parse_args()
    if a.inside:
        return inside(a.inside)
    if not sys.platform.startswith("linux"):
        print("SKIP: network namespaces: Linux only")
        return 0
    missing = [t for t in ("unshare", "nsenter", "ip", "ping") if not shutil.which(t)]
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
    upnp = load("upnp_for_ns_compile", ROOT / "tests" / "test_coop_upnp.py")
    with tempfile.TemporaryDirectory(prefix="longshot-upnp-ns-") as temp:
        exe = upnp.compile_portmap(a.cc, Path(temp))
        r = subprocess.run(["unshare", "-Urn", sys.executable, "-I", "-B", str(Path(__file__).resolve()), "--inside", str(exe)], timeout=600)
        if r.returncode == SKIPPED:
            return 0
        return 1 if r.returncode else 0


if __name__ == "__main__":
    sys.exit(main())
