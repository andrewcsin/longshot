"""PCP/NAT-PMP against authored UDP gateways on loopback only, plus hosted session/menu lifetime.

No router access: every process gets a loopback-only override; malformed overrides must fail closed.
--without-host-mapping compiles the same fixture with the production start call removed (negative proof).
"""
import argparse
import importlib.util
import os
from pathlib import Path
import queue
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
PUBLIC = "8.8.4.4"  # Authored response bytes only: never a packet destination.
MAPPED_PORT = 45678


class Gateway:
    """A responder, not a second client implementation. Retains every received datagram for assertions."""
    def __init__(self, mode="pcp", address=PUBLIC, lifetime=300, tolerant=False):
        self.mode, self.address, self.lifetime = mode, address, lifetime
        # tolerant: a datagram that is no mapping request is kept apart (foreign), not answered and not an error. Other processes share
        # loopback: a relay of theirs that still has a member at the port this one has just been given sends it its roster
        self.tolerant, self.foreign = tolerant, []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(.05)
        self.endpoint = "127.0.0.1:%d" % self.sock.getsockname()[1]
        self.packets, self.errors = [], []
        self.last = None
        self.reply_hook = None
        self.external = lambda internal: MAPPED_PORT   # the external port granted for an internal one (a test sets its own)
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def response(self, data):
        if len(data) == 60 and data[:2] == b"\x02\x01":
            assert data[36] == 17 and struct.unpack_from("!H", data, 40)[0] != 0
            assert data[8:24] == b"\0" * 10 + b"\xff\xff\x7f\0\0\x01"
            if self.mode.startswith("pmp"):
                return struct.pack("!BBHI", 0, 129, 1, 123)
            result = 2 if self.mode == "refuse" else 0
            life = self.lifetime if struct.unpack_from("!I", data, 4)[0] else 0
            reply = bytearray(data)
            reply[1], reply[3] = 129, result
            struct.pack_into("!II", reply, 4, life, 123)
            reply[12:24] = b"\0" * 12
            struct.pack_into("!H", reply, 42, self.external(struct.unpack_from("!H", data, 40)[0]))
            reply[44:60] = b"\0" * 10 + b"\xff\xff" + socket.inet_aton(self.address)
            return bytes(reply)
        if data == b"\0\0":
            return struct.pack("!BBHI4s", 0, 128, 2 if self.mode == "pmp-address-refuse" else 0,
                               123, socket.inet_aton(self.address))
        if len(data) == 12 and data[:2] == b"\0\x01":
            _, _, _, internal, external, lifetime = struct.unpack("!BBHHHI", data)
            assert internal and (lifetime or external == 0)
            return struct.pack("!BBHIHHI", 0, 129, 2 if self.mode == "pmp-refuse" else 0,
                               123, internal, self.external(internal) if lifetime else 0, self.lifetime if lifetime else 0)
        raise AssertionError("unexpected request: " + data.hex())

    @staticmethod
    def recognized(data):
        return (len(data) == 60 and data[:2] == b"\x02\x01") or data == b"\0\0" or (len(data) == 12 and data[:2] == b"\0\x01")

    def run(self):
        while not self.stop.is_set():
            try:
                data, source = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                return
            if self.tolerant and not self.recognized(data):
                self.foreign.append(data)
                continue
            self.packets.append((data, source))
            self.last = (data, source)
            try:
                reply = self.response(data)
                if self.mode == "silent":
                    continue
                if self.reply_hook:
                    replies = self.reply_hook(data, reply)
                else:
                    replies = [reply]
                for answer in replies:
                    self.sock.sendto(answer, source)
            except Exception as error:
                self.errors.append(repr(error))

    def maps(self, deleting=False):
        return [(b, a) for b, a in self.packets if
                (len(b) == 60 and bool(struct.unpack_from("!I", b, 4)[0]) != deleting) or
                (len(b) == 12 and bool(struct.unpack_from("!I", b, 8)[0]) != deleting)]

    def close(self):
        self.stop.set()
        self.thread.join(2)
        self.sock.close()
        assert not self.thread.is_alive()
        assert not self.errors, self.errors


class Fixture:
    def __init__(self, exe, gateway, host=False, setting="1", ini="0", override=None, join=False, ice=False, trace=False):
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
        if trace:
            env["HOS_COOP_TRACE"] = "1"
        env["HOS_COOP_PORTMAP_TEST_GATEWAY"] = gateway.endpoint if override is None else override
        if setting is not None:
            env["HOS_COOP_PORTMAP"] = setting
        self.proc = subprocess.Popen([str(exe), "join" if join else "host" if host else "ice" if ice else "direct", ini], env=env,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        self.status, self.state = "", None
        self.external, self.released, self.elapsed = None, None, None   # (the direct paths' flavour: its answer, release, and what a release cost)
        self.logs = ""
        self.closed = False

    def read(self):
        for line in self.proc.stdout:
            self.lines.put(line.rstrip("\n"))
        self.lines.put(None)

    def command(self, command="step 0"):
        self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.lines.get(timeout=5)
            if line is None:
                raise AssertionError("fixture exited: " + self.proc.stderr.read())
            if line.startswith("STATUS "):
                self.status = line[7:]
            elif line.startswith("STATE "):
                self.state = int(line[6:])
            elif line.startswith("EXTERNAL "):
                self.external = None if line == "EXTERNAL none" else line[9:]
            elif line.startswith("RELEASED "):
                self.released = int(line[9:])
            elif line.startswith("ELAPSED "):
                self.elapsed = int(line[8:])
            elif line == "DONE":
                return self.status

    def until(self, text, now=0, timeout=5):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            status = self.command("step %d" % now)
            if text in status:
                return status
            time.sleep(.01)
        raise AssertionError("status never contained %r: %r" % (text, self.status))

    def close(self):
        if self.closed:
            return self.logs
        if self.proc.poll() is None:
            self.proc.stdin.write("finish\n")
            self.proc.stdin.flush()
            self.proc.stdin.close()
        rc = self.proc.wait(timeout=8)
        self.reader.join(2)
        self.logs = self.proc.stderr.read()
        self.proc.stdout.close()
        self.proc.stderr.close()
        self.closed = True
        assert rc == 0, self.logs
        return self.logs


class PortmapTests(unittest.TestCase):
    exe = None

    def pair(self, **kwargs):
        gateway_keys = {k: kwargs.pop(k) for k in list(kwargs) if k in ("mode", "address", "lifetime")}
        g = Gateway(**gateway_keys)
        self.addCleanup(g.close)
        f = Fixture(self.exe, g, **kwargs)
        self.addCleanup(f.close)
        return g, f

    def test_pcp_success_renewal_removal(self):
        g, f = self.pair()
        self.assertEqual(f.until("internet can try"), "hosting: players on the internet can try 8.8.4.4:45678")
        self.assertEqual(len(g.maps()), 1)
        f.until("internet can try", now=190000)
        end = time.monotonic() + 3
        while len(g.maps()) < 2 and time.monotonic() < end:
            f.command("step 190000")
            time.sleep(.01)
        self.assertEqual(len(g.maps()), 2)
        first, renewal = [b for b, _ in g.maps()]
        self.assertEqual(first[24:36], renewal[24:36])
        self.assertEqual(struct.unpack_from("!H", renewal, 42)[0], MAPPED_PORT)
        self.assertEqual(renewal[44:60], b"\0" * 10 + b"\xff\xff" + socket.inet_aton(PUBLIC))
        self.assertIn("removal confirmed", f.close())
        self.assertEqual(len(g.maps(True)), 1)

    def test_the_log_never_holds_the_mapped_address_and_the_trace_does(self):
        # (the Co-op tab's row says the address; the log goes into crash reports and bug reports, so it says only that one was granted,
        # unless HOS_COOP_TRACE=1)
        g, f = self.pair()
        self.assertEqual(f.until("internet can try"), "hosting: players on the internet can try 8.8.4.4:45678")
        logs = f.close()
        self.assertNotIn("8.8.4.4", logs)
        self.assertNotIn("45678", logs)
        self.assertEqual(logs.count("coop: hosting: a public address was granted; the Co-op tab shows it (HOS_COOP_TRACE=1 logs it)"), 1, logs)
        g, f = self.pair(trace=True)
        f.until("internet can try")
        logs = f.close()
        self.assertEqual(logs.count("coop: hosting: players on the internet can try 8.8.4.4:45678"), 1, logs)
        self.assertNotIn("a public address was granted", logs)

    def test_nat_pmp_success_renewal_removal(self):
        g, f = self.pair(mode="pmp")
        f.until("internet can try")
        self.assertEqual([len(b) for b, _ in g.packets], [60, 2, 12])
        g.address = "1.1.1.1"
        self.assertIn("1.1.1.1:45678", f.until("1.1.1.1", now=151000))
        self.assertEqual(struct.unpack_from("!H", g.maps()[-1][0], 6)[0], MAPPED_PORT)
        self.assertIn("NAT-PMP UDP mapping", f.close())
        self.assertEqual(len(g.maps(True)), 1)
        self.assertEqual(g.maps(True)[0][0][6:12], b"\0" * 6)

    def test_refused(self):
        for mode in ("refuse", "pmp-refuse", "pmp-address-refuse"):
            with self.subTest(mode=mode):
                g, f = self.pair(mode=mode)
                f.until("refused")
                count = len(g.packets)
                f.command("step 1000000")
                self.assertEqual(len(g.packets), count)
                f.close()

    def test_timeout_and_lost_create_cleanup(self):
        g, f = self.pair(mode="silent")
        for now in (0, 4000, 12000, 30000, 31000, 33000, 36000):
            f.command("step %d" % now)
            time.sleep(.02)
        self.assertIn("timed out", f.status)
        self.assertEqual(len(g.packets), 6)
        self.assertIn("no confirmation", f.close())
        self.assertTrue(g.maps(True), "delete even when creation's answer was lost")

    def test_non_public_external_addresses(self):
        for ip in ("10.4.5.6", "172.16.0.1", "172.31.255.254", "192.168.1.1", "100.64.0.1",
                   "100.127.255.254", "127.0.0.1", "169.254.1.2", "0.0.0.0", "224.0.0.1", "203.0.113.1"):
            with self.subTest(ip=ip):
                g, f = self.pair(address=ip)
                self.assertIn(ip, f.until("non-public"))
                self.assertNotIn("internet can try", f.status)
                logs = f.close()
                self.assertNotIn(ip, logs)
                self.assertEqual(logs.count("coop: hosting: the router's answer is private/shared/non-public; internet forwarding will not work "
                                            "(the Co-op tab shows it)"), 1, logs)
        for ip in ("100.63.255.254", "100.128.0.1", "172.15.0.1", "172.32.0.1"):
            with self.subTest(public_boundary=ip):
                g, f = self.pair(address=ip)
                f.until("internet can try")
                f.close()

    def test_hostile_replies(self):
        g, f = self.pair(mode="silent")
        f.command()
        end = time.monotonic() + 3
        while g.last is None and time.monotonic() < end:
            time.sleep(.01)
        request, source = g.last
        good = g.response(request)
        bad = [good[:n] for n in range(60)] + [good + b"x", good + b"x" * 4000]
        for offset in (0, 1, 24, 35, 36, 40, 41):
            b = bytearray(good)
            b[offset] ^= 1
            bad.append(bytes(b))
        for b in bad:
            g.sock.sendto(b, source)
            f.command()
            self.assertNotIn("internet can try", f.status)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as outsider:
            outsider.bind(("127.0.0.1", 0))
            outsider.sendto(good, source)
        f.command()
        self.assertNotIn("internet can try", f.status)
        g.mode = "pcp"
        g.sock.sendto(good, source)
        f.until("internet can try")

    def test_nat_pmp_wrong_port_and_lengths(self):
        g, f = self.pair(mode="pmp")
        def malformed(data, reply):
            if len(data) != 12 or not struct.unpack_from("!I", data, 8)[0]:
                return [reply]
            b = bytearray(reply)
            b[8] ^= 1
            return [reply[:12], reply + b"x" * 4096, bytes(b)]
        g.reply_hook = malformed
        for _ in range(20):
            f.command()
            time.sleep(.01)
        self.assertNotIn("internet can try", f.status)
        request, source = g.last
        self.assertEqual(len(request), 12)
        g.sock.sendto(g.response(request), source)
        f.until("internet can try")

    def test_overlong_lease_is_removed(self):
        g, f = self.pair(lifetime=86400)
        f.until("short lease")
        self.assertNotIn("internet can try", f.status)
        self.assertIn("86400 seconds", f.close())
        self.assertGreaterEqual(len(g.maps(True)), 1)

    def test_expired_lease_not_advertised(self):
        g, f = self.pair(lifetime=8)
        f.until("internet can try")
        g.mode = "silent"
        f.command("step 5000")
        self.assertIn("expired", f.command("step 9000"))
        self.assertNotIn("internet can try", f.status)

    def test_off_and_environment_precedence(self):
        for setting, ini in ((None, "0"), ("0", "1"), ("false", "1"), (" Off ", "1"), ("no", "1"), ("", "0")):
            with self.subTest(setting=setting, ini=ini):
                g, f = self.pair(setting=setting, ini=ini)
                self.assertEqual(f.command(), "")
                self.assertEqual(f.close(), "")
                self.assertFalse(g.packets)
        g, f = self.pair(setting=None, ini="1")
        f.until("internet can try")

    def test_invalid_test_gateway_never_falls_back(self):
        for address in ("", "192.168.1.1:5351", "localhost:5351", "127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:9x"):
            with self.subTest(address=address):
                g, f = self.pair(override=address)
                self.assertIn("no mapping packets sent", f.command())
                f.close()
                self.assertFalse(g.packets)

    def test_host_session_menu_leave_off_exit(self):
        g, f = self.pair(host=True)
        f.until("internet can try")
        f.command("leave")
        f.until("you left")
        self.assertEqual(len(g.maps(True)), 1)
        f.command("make")
        f.until("internet can try")
        f.command("off")
        self.assertEqual(f.command(), "")
        self.assertEqual(len(g.maps(True)), 2)
        f.command("on")
        f.command("make")
        f.until("internet can try")
        self.assertIn("removal confirmed", f.close())
        self.assertEqual(len(g.maps(True)), 3)

    def test_host_without_mapping_sends_nothing(self):
        g, f = self.pair(host=True, setting="0")
        end = time.monotonic() + 3
        while f.state != 3 and time.monotonic() < end:
            f.command()
            time.sleep(.01)
        self.assertEqual(f.state, 3)
        f.close()
        self.assertFalse(g.packets)

    def test_join_never_maps_even_with_host_and_mapping_on(self):
        g, f = self.pair(join=True)   # (HOS_COOP_HOST=1 and HOS_COOP_PORTMAP=1, but the session Joins a room elsewhere)
        end = time.monotonic() + 2
        while time.monotonic() < end:
            self.assertNotIn("hosting", f.command())
            time.sleep(.01)
        self.assertEqual(f.state, 2)   # (connecting to a relay that is not there: no room, no relay of its own)
        logs = f.close()
        self.assertNotIn("hosting on this PC", logs)
        self.assertNotIn("UDP mapping", logs)
        self.assertFalse(g.packets)

    # ---- the same mapper for the direct paths' ICE socket (coop_portmap_new_direct): its own words, the returned port and
    # ---- never an address in a status or a log line, and a removal that does not hold the session's thread

    def test_ice_pcp_offers_the_returned_address_and_writes_none_down(self):
        g, f = self.pair(ice=True)
        status = f.until("is mapped to this game")
        self.assertEqual(status, "direct paths: router UDP port 45678 is mapped to this game; offered to accepted members")
        self.assertEqual(f.external, "8.8.4.4:45678")
        (request, _), = g.maps()
        self.assertEqual(struct.unpack_from("!H", request, 40)[0], 24690)   # the socket's own port, as it was given
        self.assertEqual(struct.unpack_from("!I", request, 4)[0], 300)
        logs = f.close()
        self.assertIn("direct paths: PCP UDP mapping, lease 300 seconds; renewed while the direct paths are open", logs)
        self.assertIn("direct paths: UDP mapping removal confirmed by the gateway", logs)
        self.assertNotIn("hosting", logs)
        self.assertNotIn("8.8.4.4", logs + status)

    def test_ice_nat_pmp(self):
        g, f = self.pair(ice=True, mode="pmp")
        f.until("is mapped to this game")
        self.assertEqual(f.external, "8.8.4.4:45678")
        self.assertEqual([len(b) for b, _ in g.packets], [60, 2, 12])
        logs = f.close()
        self.assertIn("direct paths: NAT-PMP UDP mapping, lease 300 seconds", logs)
        self.assertNotIn("8.8.4.4", logs)
        self.assertEqual(len(g.maps(True)), 1)

    def test_ice_private_answers_are_not_offered(self):
        for ip in ("10.4.5.6", "192.168.1.1", "100.64.0.1", "127.0.0.1", "203.0.113.1"):
            with self.subTest(ip=ip):
                g, f = self.pair(ice=True, address=ip)
                self.assertEqual(f.until("not offered"), "direct paths: the router's answer is private/shared/non-public; not offered")
                self.assertIsNone(f.external)
                self.assertNotIn(ip, f.close())

    def test_ice_failures_say_the_relay_carries_the_game(self):
        for mode in ("refuse", "pmp-refuse", "pmp-address-refuse"):
            with self.subTest(mode=mode):
                g, f = self.pair(ice=True, mode=mode)
                f.until("refused")
                self.assertEqual(f.status, "direct paths: gateway refused automatic mapping; the relay carries the game")
                self.assertIsNone(f.external)
                logs = f.close()
                self.assertNotIn("manual forwarding", logs + f.status)
                self.assertNotIn("hosting", logs)
        g, f = self.pair(ice=True, mode="silent")
        for now in (0, 4000, 12000, 30000, 31000, 33000, 36000):
            f.command("step %d" % now)
            time.sleep(.02)
        self.assertEqual(f.status, "direct paths: gateway mapping timed out; the relay carries the game")
        self.assertIsNone(f.external)
        logs = f.close()
        self.assertIn("direct paths: UDP mapping removal requested; no confirmation", logs)
        self.assertNotIn("manual forwarding", logs)

    def test_ice_release_asks_removal_and_does_not_wait_for_it(self):
        g, f = self.pair(ice=True)
        f.until("is mapped to this game")
        g.mode = "silent"   # (a gateway that never answers the removal)
        f.command("release 1000")
        self.assertLess(f.elapsed, 60)   # (a thread that waited for the reply would be held up to 100 ms)
        self.assertEqual(f.released, 0)
        self.assertIsNone(f.external, "a mapping being removed is not offered")
        end = time.monotonic() + 3
        while not g.maps(True) and time.monotonic() < end:
            time.sleep(.01)
        self.assertEqual(len(g.maps(True)), 1)
        f.command("step 1050")
        self.assertEqual(f.released, 0)
        f.command("step 1101")
        self.assertEqual(f.released, 1)
        self.assertIn("direct paths: UDP mapping removal requested; no confirmation", f.close())
        first, delete = g.maps()[0][0], g.maps(True)[0][0]
        self.assertEqual(delete[24:36], first[24:36], "the removal carries the creation's nonce")
        self.assertEqual(struct.unpack_from("!H", delete, 40)[0], 24690)
        self.assertEqual(len(g.maps()), 1, "nothing was asked for again")

    def test_ice_release_confirmed_by_the_gateway(self):
        g, f = self.pair(ice=True)
        f.until("is mapped to this game")
        f.command("release 1000")
        end = time.monotonic() + 3
        while not f.released and time.monotonic() < end:
            f.command("step 1001")
            time.sleep(.01)
        self.assertEqual(f.released, 1)
        self.assertIn("direct paths: UDP mapping removal confirmed by the gateway", f.close())
        self.assertEqual((len(g.maps()), len(g.maps(True))), (1, 1))

    def test_ice_release_with_nothing_asked_is_over_at_once(self):
        g, f = self.pair(ice=True)
        f.command("release 0")   # (never stepped: no socket, nothing was asked of the gateway)
        self.assertEqual(f.released, 1)
        f.close()
        self.assertFalse(g.packets)

    def test_ice_release_of_an_unanswered_creation_still_asks_removal(self):
        g, f = self.pair(ice=True, mode="silent")
        f.command("step 0")
        end = time.monotonic() + 3
        while not g.maps() and time.monotonic() < end:
            time.sleep(.01)
        f.command("release 10")
        end = time.monotonic() + 3
        while not g.maps(True) and time.monotonic() < end:
            time.sleep(.01)
        self.assertEqual(len(g.maps(True)), 1)
        f.command("step 111")
        self.assertEqual(f.released, 1)

    def test_ice_expired_lease_is_not_offered(self):
        g, f = self.pair(ice=True, lifetime=8)
        f.until("is mapped to this game")
        self.assertEqual(f.external, "8.8.4.4:45678")
        g.mode = "silent"
        f.command("step 5000")   # (the renewal is asked and not answered: the lease still holds)
        self.assertEqual(f.external, "8.8.4.4:45678")
        f.command("step 9000")
        self.assertIsNone(f.external)
        self.assertEqual(f.status, "direct paths: the router's mapping expired; no mapped address is offered")

    def test_ice_off_makes_no_mapper(self):
        g, f = self.pair(ice=True, setting="0")
        self.assertEqual(f.command(), "")
        self.assertIsNone(f.external)
        self.assertEqual(f.released, 1)
        f.command("release 5")
        f.close()
        self.assertFalse(g.packets)


def compile_fixture(cc, folder, source=ROOT, without=False):
    flags = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    libs = ["-lws2_32", "-lbcrypt", "-liphlpapi"] if os.name == "nt" else ["-pthread"]
    mono = folder / "mono.o"
    exe = folder / "portmap.exe"
    relay = source / "host/coop_relay.c"
    if without:
        text = relay.read_text()
        old = "r->portmap = coop_portmap_new(r->port);"
        assert old in text
        relay = folder / "without.c"
        relay.write_text(text.replace(old, "r->portmap = NULL;").replace('"../gpu/vk/compat/longshot_env.h"',
                         '"%s"' % (source / "gpu/vk/compat/longshot_env.h").as_posix()))
    commands = [
        [cc, "-std=c99", "-O2", "-w", "-c", str(source / "third_party/monocypher/monocypher.c"), "-o", str(mono)] + flags,
        [cc, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(source / "host"),
         str(ROOT / "tests/coop_portmap_test.c"), str(source / "host/coop.c"), str(source / "host/coop_net.c"),
         str(source / "host/coop_portmap.c"), str(source / "host/coop_upnp.c"), str(relay), str(source / "host/coop_menu.c"),
         str(source / "host/coop_proto.c"), str(mono), "-o", str(exe)] + flags + libs,
    ]
    for command in commands:
        subprocess.run(command, check=True, timeout=180)
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or "clang")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--without-host-mapping", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-portmap-") as tmp:
        PortmapTests.exe = compile_fixture(args.cc, Path(tmp), args.source_root, args.without_host_mapping)
        if args.without_host_mapping:
            suite = unittest.TestSuite([PortmapTests("test_host_session_menu_leave_off_exit")])
        else:
            suite = unittest.defaultTestLoader.loadTestsFromTestCase(PortmapTests)
        result = unittest.TextTestRunner(verbosity=2).run(suite)
        return not result.wasSuccessful()


if __name__ == "__main__":
    sys.exit(main())
