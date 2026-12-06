"""A capture's GPU wait for its late pages is timed apart from its other work, and the 600-take log line names it.

Before, the wait sat inside "retires and stamps": with a small mirror budget (RX_VK_MIRROR_MB=1024 on an 8 GB card) that
part read 2.4-3 ms a capture, six captures a frame, and nothing said it was the replay thread waiting for the GPU (issue 995).

python -I -B tests/test_capture_wait_log.py
"""
from pathlib import Path
import re
import unittest
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


class CaptureWaitLogTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        mem = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
        cls.take = block(mem, "bool take_capture(")

    def test_the_late_page_wait_is_timed_on_its_own(self):
        late = block(self.take, "if (c->late_value && c->map)")
        # (the write-back waited for: c->late_value, or the texture storage's alone when the rest is left to its reads,
        # RX_VK_LATE_DEFER)
        self.assertIn("uint64_t wait = c->late_value;", late)
        self.assertIn("wait = late_defer_split(*c, deferred, deferred_pv);", late)
        wait = late.index("vk_timeline_wait(wait, WaitWho::take);")
        self.assertRegex(late[:wait], r"const auto (\w+) = std::chrono::steady_clock::now\(\);")
        self.assertIn("st_tk_late +=", late[wait:])
        self.assertIn("st_tk_late_n++", late[wait:])

    def test_retires_and_stamps_start_after_the_lock(self):
        lock = self.take.index("std::lock_guard lk(pools_mu);")
        self.assertIn("st_tk_lock +=", self.take[lock:lock + 300])
        self.assertRegex(self.take, r"st_tk_stamp \+= std::chrono::duration<double, std::milli>\(tk1 - tk_locked\)")

    def test_the_log_line_names_the_wait_and_resets_it(self):
        line = re.search(r'logf\("vk: a capture taken \(ms\):.*?\);', self.take, re.S).group(0)
        self.assertIn("GPU wait for late pages", line)
        self.assertIn("pools lock", line)
        self.assertIn("st_tk_late / 600", line)
        self.assertRegex(self.take, r"st_tk_late = st_tk_lock = 0, st_tk_late_n = 0;")

    def test_each_wait_says_who_waited(self):
        # (the map-change proposal 04's A0: the six waits on the timeline for write-back, each with its own WaitWho, so a
        # timeout's line and the waits' counts every 600 takes say which one it was)
        mem = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
        calls = re.findall(r"\bvk_timeline_wait\(([^;]*?)\)[,;]", mem)
        self.assertEqual(len(calls), 6, calls)
        who = [re.search(r"WaitWho::(\w+)$", c.strip()) for c in calls]
        self.assertTrue(all(who), calls)
        self.assertEqual(len({w.group(1) for w in who}), 6, "two waits say the same WaitWho: " + ", ".join(calls))
        internal = (ROOT / "gpu" / "vk" / "vk_internal.h").read_text(encoding="utf-8")
        members = re.search(r"enum class WaitWho : uint8_t \{([^}]*)\};", internal).group(1).replace(" ", "").split(",")
        self.assertEqual(members[-1], "count")
        self.assertEqual({w.group(1) for w in who}, set(members[:-1]))
        # (the names the lines print: one for each, in the enum's order)
        replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
        names = re.search(r"static const char\* const names\[\] = \{([^}]*)\};", block(replay, "const char* vk_wait_who_name(WaitWho who) {"))
        self.assertEqual([n.strip().strip('"') for n in names.group(1).split(",")], members[:-1])
        # (the timeout's line names it, and the wait is timed and counted by it)
        wait = block(replay, "void vk_timeline_wait(uint64_t v, WaitWho who) {")
        self.assertIn("const WaitTimed timed{who};", wait)
        self.assertEqual(wait.count("wait_timed_out(v, who, "), 2)
        said = block(replay, "void wait_timed_out(uint64_t v, WaitWho who, bool queue) {")
        self.assertIn("timed out (done %llu; by %s%s%s)", said)
        self.assertIn("v > s ? \", never submitted\" : \"\"", said)
        # (and the takes' line every 600 is followed by the waits' line)
        self.assertIn("timeline_waits_line();", self.take)
        line = block(mem, "void timeline_waits_line() {")
        self.assertIn("vk_timeline_wait_counts(n, ns, out);", line)
        self.assertIn('"vk: timeline waits for write-back (600 takes):"', line)


if __name__ == "__main__":
    unittest.main()
