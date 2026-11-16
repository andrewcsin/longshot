"""scripts/coop_netsim.py, the lag and loss proxy for two-game co-op runs on one PC.

The scheduler with made-up times (a link's release times for lag, jitter, loss, duplicates, reordering, a slow link with a
queue, and stalls; the same seed gives the same plan), the option parsing, a real proxy over loopback UDP in front of an echo
server (round trip, total loss, a game of its own towards the other side for each game address and the same address for as long
as the game sends, bytes passed on as they are, counts and the JSON file, the counts of a game that went idle kept in the
totals), the command line (the line that says where it listens, a counts file written while it runs and at the end, the final
report on SIGTERM), and the real co-op relay (scripts/coop_relay.py) behind two proxies: both games join a room and
exchange messages through lag, jitter and loss, which only works when the relay sees the same address for a game all the
time, and the share that arrives is the one the conditions say.

The scheduler and the proxy are adapted from daurosk/oot-remake-multiplayer's tools/netsim (its notice is in the script);
these tests are written again for this proxy.

python -I -B tests/test_coop_netsim.py
"""
import json
import os
import random
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "coop_netsim.py"
sys.path.insert(0, str(ROOT / "scripts"))
import coop_netsim as netsim  # noqa: E402
import coop_relay as cr  # noqa: E402
from coop_netsim import Conditions, Link  # noqa: E402


def link(seed=1, **kw):
    return Link(Conditions(**kw), random.Random(seed), start=0.0)


class SchedulerTest(unittest.TestCase):
    def test_quiet_link_passes_at_once(self):
        lk = link()
        self.assertEqual(lk.plan(1.0, 100), [1.0])
        self.assertTrue(Conditions().quiet())
        self.assertFalse(Conditions(loss=1).quiet())

    def test_fixed_lag(self):
        lk = link(lag=75)
        for i in range(10):
            (out,) = lk.plan(i * 0.016, 100)
            self.assertAlmostEqual(out - i * 0.016, 0.075)

    def test_jitter_within_bounds_and_in_order(self):
        lk = link(lag=100, jitter=30)
        last = 0.0
        for i in range(2000):
            now = i * 0.001
            (out,) = lk.plan(now, 100)
            self.assertGreaterEqual(out, last)   # never out of order
            self.assertGreaterEqual(out - now, 0.070 - 1e-9)
            last = out
        # packets 1 ms apart with +-30 ms are held behind earlier ones: the delay never goes past lag + jitter
        self.assertLessEqual(lk.stats.delay_max, 130 + 1e-6)

    def test_loss_rate(self):
        lk = link(seed=7, loss=10)
        n = 20000
        sent = sum(len(lk.plan(i * 0.001, 50)) for i in range(n))
        self.assertAlmostEqual(lk.stats.lost / n, 0.10, delta=0.01)
        self.assertEqual(sent + lk.stats.lost, n)

    def test_full_loss_and_none(self):
        self.assertEqual(link(loss=100).plan(0, 10), [])
        self.assertEqual(link(loss=0).plan(0, 10), [0])

    def test_duplicates(self):
        lk = link(seed=3, dup=100, lag=10)
        out = lk.plan(0.0, 10)
        self.assertEqual(len(out), 2)
        self.assertEqual(lk.stats.dups, 1)
        self.assertEqual(lk.stats.sent, 2)

    def test_reorder_comes_after_later_packets(self):
        lk = link(seed=5, lag=20, reorder=100, reorder_gap=50)
        (a,) = lk.plan(0.0, 10)
        lk.c = Conditions(lag=20)   # the next one is not held back
        (b,) = lk.plan(0.010, 10)
        self.assertGreater(a, b)
        self.assertEqual(lk.stats.reordered, 1)

    def test_rate_spaces_packets(self):
        lk = link(rate=80, queue=1000)   # 80 kbit/s: a 1000-byte packet takes 100 ms on the wire
        outs = [lk.plan(0.0, 1000)[0] for _ in range(3)]
        for got, want in zip(outs, (0.1, 0.2, 0.3)):
            self.assertAlmostEqual(got, want)

    def test_rate_queue_drops(self):
        lk = link(rate=80, queue=150)
        results = [lk.plan(0.0, 1000) for _ in range(4)]
        self.assertEqual([len(r) for r in results], [1, 1, 0, 0])   # 0 and 100 ms of waiting fit in 150; 200 does not
        self.assertEqual(lk.stats.queue_drops, 2)

    def test_stall_windows(self):
        lk = link(spike=500, every=10)
        self.assertIsNone(lk.stall_end(5.0))   # none in the first period
        self.assertIsNone(lk.stall_end(9.99))
        self.assertAlmostEqual(lk.stall_end(10.0), 10.5)
        self.assertAlmostEqual(lk.stall_end(20.2), 20.5)
        self.assertIsNone(lk.stall_end(20.5))

    def test_stall_holds_then_releases_together(self):
        lk = link(lag=20, spike=500, every=10)
        outs = [lk.plan(10.0 + i * 0.05, 100)[0] for i in range(10)]   # 10.00 .. 10.45
        for o in outs:
            self.assertAlmostEqual(o, 10.52)   # sent in the stall: out at its end plus the lag, in order
        self.assertEqual(lk.stats.stalled, 10)
        lk2 = link(lag=50, spike=500, every=10)
        (o,) = lk2.plan(9.99, 100)   # in flight when the stall starts: held to its end
        self.assertAlmostEqual(o, 10.5)
        self.assertAlmostEqual(lk.plan(11.0, 100)[0], 11.02)   # after it: as before

    def test_same_seed_same_plan(self):
        def run(seed):
            lk = link(seed=seed, lag=50, jitter=20, loss=5, dup=2, reorder=3)
            return [tuple(lk.plan(i * 0.016, 200)) for i in range(500)]
        self.assertEqual(run(11), run(11))
        self.assertNotEqual(run(11), run(12))

    def test_a_pair_under_150_ms_each_way_80_ms_and_5_percent_loss(self):
        """The conditions the pair session runs under (--lag 300 --jitter 80 --loss 5: 150 ms each way, give or take 80, 5% lost each
        way): a position stream at 15 Hz for an hour."""
        a = argparse_args(lag=300, jitter=80, loss=5)
        up, down = netsim.build_conditions(a)
        self.assertEqual((up.lag, up.jitter, up.loss), (150, 80, 5))
        self.assertEqual((down.lag, down.jitter, down.loss), (150, 80, 5))
        for conditions in (up, down):
            lk = Link(conditions, random.Random(4), start=0.0)
            n = 15 * 3600
            kept = sum(len(lk.plan(i / 15.0, 100)) for i in range(n))
            # (the share lost within six standard deviations of 5%)
            self.assertAlmostEqual(lk.stats.lost / n, 0.05, delta=6 * (0.05 * 0.95 / n) ** 0.5)
            self.assertEqual(kept + lk.stats.lost, n)
            self.assertLessEqual(lk.stats.delay_max, 150 + 80 + 1e-6)   # (never past lag + jitter)
            self.assertGreaterEqual(lk.stats.delay_sum / lk.stats.sent, 140)   # about the lag, held up a little by order


def argparse_args(**kw):
    import argparse
    base = dict(lag=0, jitter=0, loss=0, dup=0, reorder=0, rate=0, queue=500, spike="", up="", down="")
    base.update(kw)
    return argparse.Namespace(**base)


class ParseTest(unittest.TestCase):
    def test_spike(self):
        self.assertEqual(netsim.parse_spike("500/10"), (500.0, 10.0))
        for bad in ("500", "x/1", "2000/1", "5/0"):
            with self.assertRaises(ValueError):
                netsim.parse_spike(bad)

    def test_direction(self):
        base = Conditions(lag=50, loss=1)
        d = netsim.parse_direction("lag=300, loss=5,spike=200/4", base)
        self.assertEqual((d.lag, d.loss, d.spike, d.every, d.jitter), (300, 5, 200, 4, 0))
        self.assertEqual(base.lag, 50)   # base untouched
        for bad in ("lag", "speed=1", "loss=120", "lag=-1"):
            with self.assertRaises(ValueError):
                netsim.parse_direction(bad, base)

    def test_lag_is_round_trip(self):
        up, down = netsim.build_conditions(argparse_args(lag=200, jitter=10, loss=2, spike="500/10", down="loss=0"))
        self.assertEqual((up.lag, up.loss, up.spike), (100, 2, 500))
        self.assertEqual((down.lag, down.loss, down.jitter), (100, 0, 10))

    def test_addresses(self):
        self.assertEqual(netsim._addr("24681", "127.0.0.1"), ("127.0.0.1", 24681))
        self.assertEqual(netsim._addr("0.0.0.0:7", "127.0.0.1"), ("0.0.0.0", 7))
        self.assertEqual(netsim._addr("localhost:24680", "127.0.0.1"), ("localhost", 24680))


class EchoCase(unittest.TestCase):
    """A UDP echo server standing for the relay; what source addresses it saw."""

    def setUp(self):
        self.server = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.server.bind(("127.0.0.1", 0))
        self.server.settimeout(0.2)
        self.stop = False
        self.seen = []
        self.echo = threading.Thread(target=self._echo, daemon=True)
        self.echo.start()
        self.lines = []
        self.addCleanup(self._cleanup)

    def _cleanup(self):
        self.stop = True
        self.echo.join(2)
        self.server.close()

    def _echo(self):
        while not self.stop:
            try:
                data, addr = self.server.recvfrom(65535)
            except socket.timeout:
                continue
            except OSError:
                return
            self.seen.append(addr)
            self.server.sendto(b"echo:" + data, addr)

    def proxy(self, up, down, seed=1, seconds=6.0, idle=30.0):
        p = netsim.Proxy(("127.0.0.1", 0), self.server.getsockname(), up, down, seed, self.lines.append, idle=idle)
        t = threading.Thread(target=p.run, kwargs={"seconds": seconds, "report_every": 0}, daemon=True)
        t.start()
        self.addCleanup(lambda: (p.stop(), t.join(10), p.close()))
        return p

    def client(self):
        c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        c.settimeout(3)
        self.addCleanup(c.close)
        return c


class ProxyTest(EchoCase):
    def test_round_trip_lag_and_a_path_of_its_own_for_each_game(self):
        p = self.proxy(Conditions(lag=60), Conditions(lag=40))
        c, c2 = self.client(), self.client()
        t0 = time.monotonic()
        c.sendto(b"hi", ("127.0.0.1", p.port()))
        data, source = c.recvfrom(100)
        rtt = (time.monotonic() - t0) * 1000
        self.assertEqual(data, b"echo:hi")
        self.assertEqual(source, ("127.0.0.1", p.port()))   # (the answer comes from the proxy's port: that is the address the game sent to)
        self.assertGreaterEqual(rtt, 95)   # 60 up + 40 down
        self.assertLess(rtt, 3000)
        c2.sendto(b"two", ("127.0.0.1", p.port()))
        self.assertEqual(c2.recvfrom(100)[0], b"echo:two")
        self.assertEqual(len(p.clients), 2)
        self.assertEqual(len(set(self.seen)), 2)   # the relay sees two members, not one

    def test_the_relay_sees_the_same_address_for_a_game_as_long_as_it_sends(self):
        p = self.proxy(Conditions(lag=10, jitter=5), Conditions(lag=10, jitter=5))
        c, c2 = self.client(), self.client()
        for i in range(30):
            for game in (c, c2):
                game.sendto(b"%d" % i, ("127.0.0.1", p.port()))
            time.sleep(0.01)
        for game in (c, c2):
            for _ in range(30):
                game.recvfrom(100)
        self.assertEqual(len(set(self.seen)), 2)
        self.assertEqual(len(self.seen), 60)
        self.assertNotIn(c.getsockname(), self.seen)   # (it is the proxy's own socket towards the relay, never the game's address)

    def test_bytes_are_passed_on_as_they_are(self):
        p = self.proxy(Conditions(), Conditions())
        c = self.client()
        rng = random.Random(9)
        for size in (0, 1, 24, 1200, 1472, 9000, 65000):
            payload = bytes(rng.getrandbits(8) for _ in range(size))
            c.sendto(payload, ("127.0.0.1", p.port()))
            self.assertEqual(c.recvfrom(65535)[0], b"echo:" + payload)

    def test_total_loss_down(self):
        p = self.proxy(Conditions(), Conditions(loss=100))
        c = self.client()
        c.settimeout(0.5)
        c.sendto(b"x", ("127.0.0.1", p.port()))
        with self.assertRaises(socket.timeout):
            c.recvfrom(100)
        (_, up, down, _), = p.clients.values()
        self.assertEqual((up.stats.sent, down.stats.lost), (1, 1))

    def test_counts_and_the_json_file(self):
        p = self.proxy(Conditions(lag=5), Conditions(lag=5, loss=100))
        c = self.client()
        c.settimeout(0.2)
        for i in range(20):
            c.sendto(b"%d" % i, ("127.0.0.1", p.port()))
        time.sleep(0.5)
        stats = p.stats()
        self.assertEqual((stats["up"]["packets"], stats["up"]["sent"], stats["up"]["lost"]), (20, 20, 0))
        self.assertEqual((stats["down"]["packets"], stats["down"]["lost"], stats["down"]["sent"]), (20, 20, 0))
        self.assertEqual((stats["games_seen"], stats["games_now"], len(stats["games"])), (1, 1, 1))
        self.assertEqual(stats["relay"], "%s:%d" % self.server.getsockname())
        self.assertIn("lag 5 ms", stats["up_conditions"])
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "stats.json")
            netsim.write_stats(path, p)
            with open(path, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["up"]["packets"], 20)
            self.assertEqual(os.listdir(tmp), ["stats.json"])   # (written whole and put in place: no half file is left)

    def test_a_game_that_went_idle_is_still_counted(self):
        p = self.proxy(Conditions(), Conditions(), idle=0.3)
        c = self.client()
        c.sendto(b"a", ("127.0.0.1", p.port()))
        self.assertEqual(c.recvfrom(100)[0], b"echo:a")
        deadline = time.monotonic() + 8
        while p.clients and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertEqual(len(p.clients), 0)
        stats = p.stats()
        self.assertEqual((stats["games_seen"], stats["games_now"], stats["up"]["packets"], stats["down"]["packets"]), (1, 0, 1, 1))
        c.sendto(b"b", ("127.0.0.1", p.port()))   # (a game that comes back is a new one: its path begins again)
        self.assertEqual(c.recvfrom(100)[0], b"echo:b")
        self.assertEqual(p.stats()["up"]["packets"], 2)


class CommandLineTest(EchoCase):
    def start(self, *args):
        p = subprocess.Popen([sys.executable, "-I", "-B", str(SCRIPT), "--listen", "127.0.0.1:0", "--relay",
                              "127.0.0.1:%d" % self.server.getsockname()[1], *args], stdout=subprocess.PIPE, text=True)
        self.addCleanup(p.stdout.close)
        self.addCleanup(p.wait, 10)
        self.addCleanup(p.kill)
        line = p.stdout.readline()
        match = re.search(r"listening on 127\.0\.0\.1:(\d+)", line)
        self.assertTrue(match, line)
        return p, int(match.group(1))

    def test_it_says_where_it_listens_and_writes_its_counts(self):
        with tempfile.TemporaryDirectory() as tmp:
            stats = os.path.join(tmp, "stats.json")
            p, port = self.start("--lag", "20", "--loss", "0", "--seconds", "3", "--report-every", "1", "--stats", stats, "--name", "B",
                                 "--seed", "5")
            self.assertTrue(os.path.exists(stats))   # (written at the start)
            c = self.client()
            for i in range(10):
                c.sendto(b"%d" % i, ("127.0.0.1", port))
                c.recvfrom(100)
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline:   # (a report while it runs)
                with open(stats, encoding="utf-8") as f:
                    if json.load(f)["up"]["packets"] == 10:
                        break
                time.sleep(0.1)
            out = p.stdout.read()
            self.assertEqual(p.wait(10), 0)
            with open(stats, encoding="utf-8") as f:
                final = json.load(f)
            self.assertEqual((final["up"]["packets"], final["down"]["packets"], final["games_seen"]), (10, 10, 1))
            self.assertIn("netsim B:", out)
            self.assertIn("up:   in 10, out 10, lost 0", out)
            self.assertIn("relay %s" % ("127.0.0.1:%d" % self.server.getsockname()[1]), "listening on 127.0.0.1:%d, relay 127.0.0.1:%d" % (
                port, self.server.getsockname()[1]))

    @unittest.skipIf(os.name == "nt", "SIGTERM ends a Windows process without a handler")
    def test_sigterm_ends_it_with_the_final_report_and_the_counts(self):
        with tempfile.TemporaryDirectory() as tmp:
            stats = os.path.join(tmp, "stats.json")
            p, port = self.start("--report-every", "0", "--stats", stats)
            c = self.client()
            for i in range(5):
                c.sendto(b"%d" % i, ("127.0.0.1", port))
                c.recvfrom(100)
            os.kill(p.pid, signal.SIGTERM)
            out = p.stdout.read()
            self.assertEqual(p.wait(10), 0)
            self.assertIn("up:   in 5, out 5", out)
            with open(stats, encoding="utf-8") as f:
                self.assertEqual(json.load(f)["up"]["packets"], 5)

    def test_options_are_checked(self):
        for args in (["--loss", "120"], ["--lag", "-5"], ["--spike", "5"], ["--up", "speed=1"]):
            r = subprocess.run([sys.executable, "-I", "-B", str(SCRIPT), "--listen", "0", "--relay", "127.0.0.1:1", *args],
                               capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 2, args)


def handshake(sock, port, intent, secret, name, key_of=cr.room_locator):
    """CONNECT, the CHALLENGE, CONNECT with its cookie, JOINED: each step asked again when a datagram was lost on the way."""
    loc, cid, session = key_of(secret), random.getrandbits(64), random.getrandbits(64)

    def ask(data, want):
        for _ in range(12):
            sock.sendto(data, ("127.0.0.1", port))
            sock.settimeout(1.0)
            try:
                while True:
                    dg = cr.parse(sock.recvfrom(2048)[0])
                    if dg is not None and dg.type == want:
                        return dg
            except socket.timeout:
                continue
        raise AssertionError("no answer through the proxy")

    ch = ask(cr.pack(cr.T_CONNECT, 0, 0, 0, 1, cr.pack_connect(intent, 0, loc, cid, session, 1, name), loc), cr.T_CHALLENGE)
    cookie = cr.parse_challenge(ch.payload)[1]
    return ask(cr.pack(cr.T_CONNECT, 0, 0, 0, 1, cr.pack_connect(intent, 0, loc, cid, session, 1, name, cookie), loc), cr.T_JOINED)


class RelayBehindProxiesTest(unittest.TestCase):
    """The real co-op relay, a proxy in front of each of two games, the second game joining the room of the first."""

    def test_two_games_through_lag_jitter_and_loss(self):
        relay = cr.Relay()
        thread, stop, relay_port = cr.run_in_thread(relay)
        self.addCleanup(thread.join, 3)
        self.addCleanup(stop.set)
        lines = []
        proxies, threads = [], []
        for seed in (1, 2):
            p = netsim.Proxy(("127.0.0.1", 0), ("127.0.0.1", relay_port), Conditions(lag=20, jitter=10), Conditions(lag=20, jitter=10),
                             seed, lines.append)
            t = threading.Thread(target=p.run, kwargs={"seconds": 60.0, "report_every": 0}, daemon=True)
            t.start()
            proxies.append(p)
            threads.append(t)
        self.addCleanup(lambda: [(p.stop(), t.join(5), p.close()) for p, t in zip(proxies, threads)])
        socks = []
        for _ in range(2):
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(("127.0.0.1", 0))
            self.addCleanup(s.close)
            socks.append(s)
        a, b = socks
        secret = cr.random_secret()
        key = cr.room_locator(secret)
        ja = handshake(a, proxies[0].port(), cr.INTENT_CREATE, secret, b"A")
        jb = handshake(b, proxies[1].port(), cr.INTENT_JOIN, secret, b"B")
        self.assertEqual((ja.payload[0], jb.payload[0]), (1, 2))   # (member 1 and member 2: two games, two addresses, behind one relay)
        addrs = list(relay.by_addr)   # (the address the relay knows each member by)
        self.assertEqual(len(set(addrs)), 2)
        self.assertNotIn(a.getsockname(), addrs)   # (what the relay knows is the proxy's socket towards it)
        self.assertNotIn(b.getsockname(), addrs)
        # now the loss: 5% of the datagrams each way in each proxy, and the delay as set
        for p in proxies:
            p.up_c.loss = p.down_c.loss = 5.0
        n = 400
        sent_at, got = {}, {}
        done = threading.Event()

        def receive():   # (while the games send: a socket nobody reads loses the datagrams that do not fit its buffer)
            b.settimeout(0.2)
            while not done.is_set():
                try:
                    dg = cr.parse(b.recvfrom(2048)[0])
                except socket.timeout:
                    continue
                if dg is not None and dg.type == cr.T_DATA:
                    got.setdefault(int.from_bytes(dg.payload[1:5], "little"), time.monotonic())

        reader = threading.Thread(target=receive, daemon=True)
        reader.start()
        for i in range(n):
            sent_at[i] = time.monotonic()
            a.sendto(cr.pack(cr.T_DATA, ja.room, 1, cr.DST_ALL, 100 + i, b"\x01" + i.to_bytes(4, "little"), key), ("127.0.0.1", proxies[0].port()))
            time.sleep(0.005)
        time.sleep(1.0)   # (what is still on its way: at most 60 ms and a retry of the timer)
        done.set()
        reader.join(5)
        got = {i: t - sent_at[i] for i, t in got.items()}
        # (two lossy legs, A up and B down: 0.95 * 0.95 = 90.25% arrive; within five standard deviations)
        mean, sigma = n * 0.9025, (n * 0.9025 * 0.0975) ** 0.5
        self.assertAlmostEqual(len(got), mean, delta=5 * sigma, msg="arrived: %d of %d" % (len(got), n))
        self.assertGreaterEqual(min(got.values()), 0.018)   # (20 ms a way in each proxy, each leg at least 10 ms: the lag is there)
        up_a = proxies[0].stats()["up"]
        self.assertGreaterEqual(up_a["packets"], n)   # (everything A sent went in at the proxy)
        self.assertGreater(up_a["lost"], 0)
        # the relay took every datagram of a game from the address it joined with: none from a stranger, none from no member
        self.assertEqual((relay.stats["wrong_addr"], relay.stats["no_member"], relay.stats["bad_tag"]), (0, 0, 0))
        self.assertEqual(set(relay.by_addr), set(addrs))


class NoticeTest(unittest.TestCase):
    def test_the_script_keeps_its_notice_and_the_ledger_names_it(self):
        head = SCRIPT.read_text(encoding="utf-8").split('"""', 1)[0]
        flat = " ".join(line.lstrip("# ").strip() for line in head.splitlines())   # (the comment's own words, its line breaks gone)
        self.assertIn("Adapted from daurosk/oot-remake-multiplayer tools/netsim/netsim.py at 866b2b86, used with the author's permission. "
                      "That file has no notice of its own: it comes from his project, which is licensed under the GPL version 3 "
                      "(its LICENSE file) and whose other files are marked GPL-3.0-or-later.", flat)
        self.assertNotIn("confirmation pending", head)
        coop = (ROOT / "docs" / "coop.md").read_text(encoding="utf-8")
        self.assertRegex(coop, r"(?m)^\| `scripts/coop_netsim\.py` \| `tools/netsim/netsim\.py` \|.*\| used with the author's permission \|$")


if __name__ == "__main__":
    unittest.main()
