"""The router mapping of the direct paths' UDP port (coop_portmap with coop_direct probe or on): sessions with an ICE backend, the
gateway played on loopback, and no router.

tests/coop_direct_test.c --portmap (host/coop.c, host/coop_path.c, host/coop_portmap.c, the fake backend of tests/coop_ice_fake.c, and for
--real host/coop_ice_juice.c with libjuice) runs with HOS_COOP_PORTMAP and HOS_COOP_PORTMAP_TEST_GATEWAY set; this file is the gateway
(tests/test_coop_portmap.py's authored PCP/NAT-PMP responder) and reads what it was asked, at the phases the fixture reports:

  fake         two players, the fake backend, coop_direct=probe and on: in a room and accepted by nobody, nothing is asked; accepted both
               ways, one MAP for exactly each player's agent port (300 s, its own nonce) and the public answer offered to the other player
               as a server-reflexive candidate (the fake counts the checks it refused to send to it: no packet goes to the answer's address);
               renewed with the same nonce while the agents live; the mapping of a player whose last agent closed (acceptance withdrawn) is
               removed with its nonce and port, the other's when its own agent is gone; a new MAP, new nonce, for the ports of the agents
               that come back; every removal when the sessions end; no address in the log
  pmp          the same with a gateway that speaks NAT-PMP only
  refused      a gateway that refuses: the pairs still come up, nothing is offered, the lines say the relay carries the game
  switch off   HOS_COOP_PORTMAP unset, 0, or coop_direct off or no backend: not one datagram to the gateway, pairs or no pairs
  hosted       the maker of a room whose relay runs on its PC asks for the relay's port and nothing else: its joiner makes no agent
  game         the game's own session, on the coop thread of host/coop.c: switched off in a room it asks its mapping removed and its thread
               does not end before the gateway's answer has been read
  real         three players on libjuice: all of a player's agents share one socket, so one MAP for each player, for the port the process
               really has bound, and its removal when the player leaves (the fixture counts the sockets of its own process in the ten
               ports of each player: other processes bind there by chance, and quiet_ports keeps the process's own sockets out of them)

    python -I -B tests/test_coop_portmap_ice.py [--cc gcc] [--only fake|pmp|refused|off|hosted|game|real]
"""
import argparse
import concurrent.futures
import importlib.util
import os
from pathlib import Path
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


portmap = load("portmap_ice_gateway", ROOT / "tests" / "test_coop_portmap.py")   # Gateway
direct = load("portmap_ice_direct", ROOT / "tests" / "test_coop_direct.py")      # compile_fixture, free_ports, the relay's process
session = direct.session
LIFETIME = 8   # (seconds granted: the renewals come in 4 to 5)


def quiet_ports(count, apart_from=None):
    """The first of count UDP ports in a row, free at this moment and below the range the kernel picks from for a socket that names no
    port (net.ipv4.ip_local_port_range, 32768 to 60999 unless set). The fixture counts the sockets its process has bound in the ten ports
    of each player and expects one: a session's socket to its relay and the gateway client's, which name no port, are in that process
    too, and any one of them can take a port of a window that libjuice has not bound. direct.free_ports takes its ports from 20000 to
    60000, two thirds of them inside that range. Not above it: the gateway of run_real answers a mapping with its port + 1000.
    apart_from: the first port of another run's ports, which these must not meet."""
    try:
        low = int(Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split()[0])
    except (OSError, ValueError, IndexError):
        low = 32768
    if low - count < 20000:   # (a range that starts so low that no ports are quiet: as many as before)
        return direct.free_ports(count)
    for _ in range(200):
        first = random.randrange(20000, low - count + 1)
        if apart_from is not None and abs(first - apart_from) < count:
            continue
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
    raise SystemExit("FAIL: no run of %d free UDP ports below the kernel's own range" % count)


def make_gateway(**kwargs):
    """The authored responder, deaf to what is no mapping request: other processes share loopback, and a relay of theirs that still has a
    member at a port this one has just been given sends that port its roster."""
    return portmap.Gateway(tolerant=True, **kwargs)


def requests(gateway, deleting=False):
    """The MAP requests the gateway got (creations and renewals, or removals), parsed: kind, internal port, lifetime, PCP's nonce."""
    out = []
    for data, _ in gateway.maps(deleting):
        if len(data) == 60:
            out.append({"kind": "pcp", "internal": struct.unpack_from("!H", data, 40)[0], "life": struct.unpack_from("!I", data, 4)[0], "nonce": data[24:36]})
        else:
            out.append({"kind": "pmp", "internal": struct.unpack_from("!H", data, 4)[0], "life": struct.unpack_from("!I", data, 8)[0], "nonce": None})
    return out


def until(condition, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if condition():
            return
        time.sleep(.02)
    raise AssertionError("never: " + what)


def play(exe, args, gateway, handlers, env=None, relay_env=None):
    """One run of the fixture with its relay: (exit code, its lines, what went wrong at a phase). handlers: phase name -> f(ports) where
    ports is every PORTS line so far (lists of ints); an AssertionError there is kept and the run goes on."""
    relay = session.RelayProc(session.free_udp_port())
    relay.start()
    run_env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
    run_env.update({"HOS_COOP_PORTMAP_TEST_GATEWAY": gateway.endpoint, "COOP_TEST_VERBOSE": "1"})
    run_env.update(env or {})
    p = subprocess.Popen([str(exe)] + args + ["--relay", "127.0.0.1:%d" % relay.port], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, bufsize=1, cwd=str(ROOT), env=run_env)
    timer = threading.Timer(600, p.kill)
    timer.start()
    lines, ports, problems = [], [], []
    try:
        for line in p.stdout:
            line = line.rstrip("\n")
            lines.append(line)
            if line.startswith("PORTS "):
                ports.append([int(x) for x in line.split()[1:]])
            elif line.startswith("PHASE "):
                name = line[6:]
                try:
                    if name in handlers:
                        handlers[name](ports)
                except Exception as error:   # (an AssertionError of the handler, or the run's own surprise: kept, and the run goes on)
                    problems.append("at phase %s: %s: %s" % (name, type(error).__name__, error))
                p.stdin.write("go\n")
                p.stdin.flush()
        code = p.wait()
    finally:
        timer.cancel()
        p.stdout.close()
        p.stdin.close()
        relay.stop()
    return code, lines, problems


def verdict(name, code, lines, problems, extra=()):
    """(name, passed, text) of one run."""
    text = "\n".join(lines)
    ok = code == 0 and "coop-direct-test: passed" in text and not problems and not extra
    head = "--- %s: %s (exit %d)" % (name, "passed" if ok else "FAILED", code)
    if not ok or os.environ.get("COOP_TEST_VERBOSE"):
        return name, ok, head + "\n" + text + "".join("\nPROBLEM " + p for p in list(problems) + list(extra))
    return name, ok, head


def log_lines(lines):
    return [line for line in lines if line.startswith("coop: ")]


# ---- fake backend: two players

def run_fake(exe, name, on, pmp=False, refuse=False):
    g = make_gateway(mode="refuse" if refuse else "pmp" if pmp else "pcp", lifetime=LIFETIME)
    g.external = lambda internal: internal + 1000
    seen = {}
    want = "pmp" if pmp else "pcp"   # (a NAT-PMP gateway is first asked in PCP, which it answers as not supported: that request is not a mapping)
    ask = lambda deleting=False: [r for r in requests(g, deleting) if r["kind"] == want]

    def room(ports):
        time.sleep(.3)
        assert not g.packets, "in a room, accepted by nobody, the gateway was asked: %r" % g.packets

    def mapped(ports):
        pa, pb = ports[-1]
        if refuse:
            until(lambda: {r["internal"] for r in ask()} == {pa, pb}, 10, "a request for each agent's port")
            return
        until(lambda: len(ask()) >= 2, 10, "a MAP for each agent")
        first = ask()
        assert sorted(r["internal"] for r in first) == sorted([pa, pb]), "asked for %r, the agents are bound to %r" % ([r["internal"] for r in first], [pa, pb])
        assert [r["life"] for r in first] == [300, 300], "a 300-second lease: %r" % [r["life"] for r in first]
        if not pmp:
            assert first[0]["nonce"] != first[1]["nonce"], "each mapping has a nonce of its own"
        seen["creates"] = {r["internal"]: r for r in first}

    def direct_up(ports):
        if refuse:
            return
        until(lambda: len(ask()) >= 4, 20, "each mapping renewed")
        for r in ask()[2:]:
            first = seen["creates"][r["internal"]]
            assert r["nonce"] == first["nonce"] and r["life"] == 300, "a renewal is the creation again: %r" % r
        assert not ask(True), "nothing is removed while the agents live"

    def withdrawn(ports):
        if refuse:
            return
        pa, pb = ports[0]
        until(lambda: ask(True), 5, "a removal after the first agent closed")
        first = ask(True)[0]
        assert first["internal"] == pa and first["life"] == 0 and first["nonce"] == seen["creates"][pa]["nonce"], \
            "the first removal is the closed agent's port, with its nonce: %r" % first

    def released(ports):
        if refuse:
            return
        pa, pb = ports[0]
        until(lambda: len({r["internal"] for r in ask(True)}) >= 2, 10, "the other removal after its agent closed")
        deletes = {r["internal"]: r for r in ask(True)}
        assert set(deletes) == {pa, pb}, "removals for %r, mapped %r" % (sorted(deletes), [pa, pb])
        for port, r in deletes.items():
            assert r["nonce"] == seen["creates"][port]["nonce"], "a removal carries its creation's nonce"
        seen["asked"], seen["deleted"] = len(ask()), len(ask(True))

    def again(ports):
        if refuse:
            return
        pc, pd = ports[-1]
        until(lambda: len(ask()) >= seen["asked"] + 2, 10, "a MAP for each of the agents that came back")
        fresh = ask()[seen["asked"]:]
        assert sorted(r["internal"] for r in fresh[:2]) == sorted([pc, pd]), "asked for %r, the new agents are bound to %r" % ([r["internal"] for r in fresh], [pc, pd])
        if not pmp:
            old = {r["nonce"] for r in seen["creates"].values()}
            assert all(r["nonce"] not in old for r in fresh[:2]), "a new agent, a new mapping, a new nonce"
        seen["again"] = {r["internal"]: r for r in fresh[:2]}

    def ended(ports):
        if refuse:
            return
        until(lambda: len({r["internal"] for r in ask(True)[seen["deleted"]:]}) >= 2, 10, "a removal for each new mapping when the sessions end")
        deletes = {r["internal"]: r for r in ask(True)[seen["deleted"]:]}
        assert set(deletes) == set(seen["again"]), "removals for %r, mapped %r" % (sorted(deletes), sorted(seen["again"]))
        for port, r in deletes.items():
            assert r["nonce"] == seen["again"][port]["nonce"], "a removal carries its creation's nonce"

    handlers = {"room": room, "mapped": mapped, "direct": direct_up, "withdrawn": withdrawn, "released": released, "again": again, "ended": ended}
    args = ["--portmap", "--offer", "0" if refuse else "1", "--ext-add", "1000"] + (["--on"] if on else [])
    try:
        code, lines, problems = play(exe, args, g, handlers, env={"HOS_COOP_PORTMAP": "1"})
    finally:
        try:
            g.close()
        except AssertionError as error:
            problems = [str(error)]
    extra = []
    log = log_lines(lines)
    extra += ["the router's address is in a log line: %r" % l for l in log if "8.8.4.4" in l]
    extra += ["a line of the relay's kind: %r" % l for l in log if "hosting" in l or "manual forwarding" in l]
    if refuse:
        if not any("direct paths: gateway refused automatic mapping; the relay carries the game" in l for l in log):
            extra.append("no line says the gateway refused and the relay carries the game")
    else:
        mapped_lines = [l for l in log if "is mapped to this game; offered to accepted members" in l]
        if len(mapped_lines) != 4:
            extra.append("%d lines say a port was mapped (2 players, twice)" % len(mapped_lines))
        confirmed = [l for l in log if "direct paths: UDP mapping removal confirmed by the gateway" in l]
        if len(confirmed) != 4:
            extra.append("%d removals were confirmed (4 mappings)" % len(confirmed))
        mapped_ports = {int(l.split("router UDP port ")[1].split()[0]) for l in mapped_lines}
        if not mapped_ports or any(p < 1000 for p in mapped_ports):
            extra.append("the lines name the router's returned port: %r" % mapped_ports)
    return verdict(name, code, lines, problems, extra)


# ---- the switch off, and no agents

def run_off(exe, name, setting, args):
    g = make_gateway(lifetime=LIFETIME)
    g.external = lambda internal: internal + 1000
    env = {} if setting is None else {"HOS_COOP_PORTMAP": setting}
    problems = []
    try:
        code, lines, problems = play(exe, args, g, {}, env=env)
        time.sleep(.3)   # (a datagram the gateway has not read yet)
        n = len(g.packets)
        if n:
            problems.append("%d datagrams reached the gateway" % n)
    finally:
        try:
            g.close()
        except AssertionError as error:
            problems.append(str(error))
    extra = ["a mapper spoke: %r" % l for l in log_lines(lines) if "UDP mapping" in l or "gateway" in l]
    return verdict(name, code, lines, problems, extra)


# ---- a maker that hosts the relay

def run_hosted(exe, name):
    g = make_gateway(lifetime=300)
    g.external = lambda internal: internal + 1000
    problems = []
    try:
        code, lines, problems = play(exe, ["--hosted"], g, {}, env={"HOS_COOP_PORTMAP": "1"})
        relay_port = [int(l.split()[-1]) for l in lines if l.startswith("coop-direct-test: relay port ")]
        time.sleep(.3)   # (the removal at the maker's shutdown, if the gateway has not read it yet)
        asked = requests(g)
        if len(relay_port) != 1 or [r["internal"] for r in asked] != relay_port:
            problems.append("the gateway was asked for %r, the maker's relay is on %r (and nothing else is to be mapped)" % ([r["internal"] for r in asked], relay_port))
        if len(requests(g, True)) != len(asked):
            problems.append("%d removals for %d mappings" % (len(requests(g, True)), len(asked)))
    finally:
        try:
            g.close()
        except AssertionError as error:
            problems.append(str(error))
    extra = ["a line of the direct paths' mapper: %r" % l for l in log_lines(lines) if "direct paths: " in l and ("mapp" in l or "gateway" in l)]
    return verdict(name, code, lines, problems, extra)

# ---- the game's own session, on the coop thread of host/coop.c, switched off in a room

def run_game(exe, name):
    g = make_gateway(lifetime=300)
    g.external = lambda internal: internal + 1000
    seen = {}

    def up(ports):
        pa, pg = ports[-1]
        until(lambda: len(requests(g)) >= 2, 10, "a MAP for the game's agent and Alice's")
        asked = requests(g)
        assert sorted(r["internal"] for r in asked) == sorted([pa, pg]), "asked for %r, the agents are bound to %r" % ([r["internal"] for r in asked], [pa, pg])
        seen.update(pa=pa, pg=pg, creates={r["internal"]: r for r in asked})

    def off(ports):
        until(lambda: requests(g, True), 5, "the removal of the game's mapping")
        deletes = requests(g, True)
        assert [r["internal"] for r in deletes] == [seen["pg"]], "only the game's mapping was asked removed: %r" % [r["internal"] for r in deletes]
        assert deletes[0]["nonce"] == seen["creates"][seen["pg"]]["nonce"], "with its nonce"

    def ended(ports):
        until(lambda: len(requests(g, True)) >= 2, 5, "Alice's removal when her session ends")
        deletes = {r["internal"]: r for r in requests(g, True)}
        assert set(deletes) == {seen["pa"], seen["pg"]}, "removals for %r" % sorted(deletes)
        assert deletes[seen["pa"]]["nonce"] == seen["creates"][seen["pa"]]["nonce"], "with her nonce"

    problems = []
    try:
        code, lines, problems = play(exe, ["--portmap", "--game"], g, {"up": up, "off": off, "ended": ended}, env={"HOS_COOP_PORTMAP": "1"})
    finally:
        try:
            g.close()
        except AssertionError as error:
            problems.append(str(error))
    return verdict(name, code, lines, problems, ["a line has the router's address: %r" % l for l in log_lines(lines) if "8.8.4.4" in l])



# ---- libjuice: three players

def run_real(exe, name, on, ports):
    g = make_gateway(address="100.64.1.2", lifetime=300)   # (a shared-range answer: never offered, so no check is ever sent to it)
    g.external = lambda internal: internal + 1000
    seen = {}

    def room(ports_):
        time.sleep(.3)
        assert not g.packets, "in a room, accepted by nobody, the gateway was asked: %r" % g.packets

    def direct_up(ports_):
        mine = ports_[-1]
        until(lambda: len(requests(g)) >= 3, 10, "a MAP for each of the three players")
        time.sleep(.5)
        asked = requests(g)
        assert len(asked) == 3, "one MAP for each player, whatever its number of pairs: %d" % len(asked)
        assert sorted(r["internal"] for r in asked) == sorted(mine), "asked for %r, libjuice's sockets are bound to %r" % ([r["internal"] for r in asked], mine)
        assert not g.maps(True), "nothing is removed while the agents live"
        seen["creates"] = {r["internal"]: r for r in asked}

    def left(ports_):
        until(lambda: len(requests(g, True)) >= 3, 10, "a removal for each player that left")
        for r in requests(g, True):
            assert r["life"] == 0 and r["nonce"] == seen["creates"][r["internal"]]["nonce"], "a removal carries its creation's nonce and port: %r" % r

    problems = []
    try:
        code, lines, problems = play(exe, ["--portmap", "--real", "--ports", str(ports)] + (["--on"] if on else []), g,
                                     {"room": room, "direct": direct_up, "left": left}, env={"HOS_COOP_PORTMAP": "1"})
    finally:
        try:
            g.close()
        except AssertionError as error:
            problems.append(str(error))
    log = log_lines(lines)
    extra = ["a line has the router's address: %r" % l for l in log if "100.64" in l]
    if sum("the router's answer is private/shared/non-public; not offered" in l for l in log) != 3:
        extra.append("three lines say the answer is not offered")
    return verdict(name, code, lines, problems, extra)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--only", choices=("fake", "pmp", "refused", "off", "hosted", "game", "real"))
    a = p.parse_args()
    asan = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    wants = lambda *names: not a.only or a.only in names
    runs = []
    with tempfile.TemporaryDirectory(prefix="longshot-portmap-ice-") as temp:
        temp = Path(temp)
        if wants("fake", "pmp", "refused", "off", "hosted", "game"):
            plain = direct.compile_fixture(a.cc, temp, "asan", asan, False) or direct.compile_fixture(a.cc, temp, "plain", [], False)
            if wants("fake"):
                runs += [lambda: run_fake(plain, "fake, coop_direct=probe", False), lambda: run_fake(plain, "fake, coop_direct=on", True)]
                tsan = direct.compile_fixture(a.cc, temp, "tsan", ["-fsanitize=thread"], False) if os.name != "nt" else None
                if tsan:
                    runs.append(lambda: run_fake(tsan, "fake, coop_direct=probe, ThreadSanitizer", False))
            if wants("pmp"):
                runs.append(lambda: run_fake(plain, "fake, a NAT-PMP gateway", False, pmp=True))
            if wants("refused"):
                runs.append(lambda: run_fake(plain, "fake, a gateway that refuses", False, refuse=True))
            if wants("off"):
                runs += [lambda: run_off(plain, "switch unset", None, ["--portmap", "--offer", "0"]),
                         lambda: run_off(plain, "HOS_COOP_PORTMAP=0", "0", ["--portmap", "--offer", "0"]),
                         lambda: run_off(plain, "switch on, coop_direct off", "1", ["--off"])]
            if wants("hosted"):
                runs.append(lambda: run_hosted(plain, "hosted relay"))
            if wants("game"):
                runs.append(lambda: run_game(plain, "the game's own session, switched off in a room"))
        if wants("real") and sys.platform.startswith("linux"):   # (the ports a process has bound are read from /proc)
            real = direct.compile_fixture(a.cc, temp, "juice", ["-fsanitize=address"], True) or direct.compile_fixture(a.cc, temp, "juice_plain", [], True)
            first = quiet_ports(64)
            runs.append(lambda: run_real(real, "real, libjuice, coop_direct=probe", False, first))
            second = quiet_ports(64, apart_from=first)
            runs.append(lambda: run_real(real, "real, libjuice, coop_direct=on", True, second))
        if not runs:
            raise SystemExit("nothing to run here")
        with concurrent.futures.ThreadPoolExecutor(len(runs)) as pool:
            results = list(pool.map(lambda r: r(), runs))
    failed = [name for name, ok, _ in results if not ok]
    for _, _, text in results:
        print(text)
    if failed:
        print("FAIL: " + ", ".join(failed))
        return 1
    print("PASS: the router mapping of the direct paths' port, %d runs" % len(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
