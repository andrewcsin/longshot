"""scripts/forge.py search, game-free and offline: the HTTP layer (forge.api) is a stand-in Forgejo that serves the
issue listing (pull requests and issues together, newest first, 50 a page) and fails on anything else, and a real
request fails the test. Every word or quoted phrase must be in the title or the description, in any case (a switch
name, a function name, plain words; a phrase across a line break too); each hit prints its number, PR or issue, its
state (open, wip, merged, closed), author and title, and the description around the first match; --state picks open
(the default), closed or all, --mine asks the listing for yours, --limit stops early and says so, and nothing found is
said plainly with exit code 0.

    python -I -B tests/test_forge_search.py
"""
import contextlib
import importlib.util
import io
import unittest
import urllib.parse
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]

spec = importlib.util.spec_from_file_location("forge", ROOT / "scripts" / "forge.py")
forge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(forge)

LISTING = "/repos/MagicBeanDev/Longshot/issues"


class Forgejo:
    """The issue listing, over items kept in memory: what forge.py search reads"""

    def __init__(self):
        self.items, self.queries = [], []

    def add(self, number, title, body, user="alice", state="open", pr=None):
        item = {"number": number, "title": title, "body": body, "state": state, "user": {"login": user},
                "html_url": "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/%d" % number}
        if pr is not None:
            item["pull_request"] = dict({"merged": False, "draft": title.startswith("WIP:")}, **pr)
        self.items.append(item)
        self.items.sort(key=lambda i: -i["number"])
        return item

    def __call__(self, method, path, body=None):
        if (method, path) == ("GET", "/user"):
            return {"login": "alice"}
        where, _, query = path.partition("?")
        assert (method, where) == ("GET", LISTING), (method, path)
        q = dict(urllib.parse.parse_qsl(query))
        self.queries.append(q)
        assert "q" not in q and "type" not in q, q   # (the whole listing: both kinds, matched here)
        found = [i for i in self.items if q["state"] in ("all", i["state"])
                 and q.get("created_by") in (None, i["user"]["login"])]
        limit, page = int(q["limit"]), int(q["page"])
        return found[(page - 1) * limit:page * limit]


def no_network(*args, **kwargs):
    raise AssertionError("a real request in a test: %r" % (args,))


class Search(unittest.TestCase):
    def setUp(self):
        self.forgejo = Forgejo()
        for p in (mock.patch.object(forge, "api", self.forgejo),
                  mock.patch.object(forge, "token", lambda: {"login": "alice", "access_token": "t"}),
                  mock.patch.object(forge.auth, "forge_request", no_network),
                  mock.patch.object(forge.auth, "forge_session", no_network),
                  mock.patch.object(forge.urllib.request, "urlopen", no_network)):
            p.start()
            self.addCleanup(p.stop)

    def run_forge(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = forge.main(["search"] + list(argv))
        return code, out.getvalue(), err.getvalue()

    def test_a_switch_name_in_a_description(self):
        self.forgejo.add(521, "WIP: perf(vk): keep opaque ASTC textures as BC1, half of BC3",
                         "**Type:** perf\n\n## Why\nOpaque ASTC textures take half the memory as BC1.\n\n"
                         "## Flags and settings\n| `RX_VK_ASTC_BC1` | 1 | 0 turns it back to BC3 for every texture |\n",
                         user="mooki", pr={})
        self.forgejo.add(522, "fix(vk): the menu", "Nothing about it.", pr={})
        self.forgejo.add(523, "Game: blocky textures", "Is rx_vk_astc_bc1 on by default?", user="bob")
        code, out, err = self.run_forge("RX_VK_ASTC_BC1")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out, (
            "#523   issue  open    bob              Game: blocky textures\n"
            "       Is rx_vk_astc_bc1 on by default?\n"
            "#521   PR     wip     mooki            WIP: perf(vk): keep opaque ASTC textures as BC1, half of BC3\n"
            "       | `RX_VK_ASTC_BC1` | 1 | 0 turns it back to BC3 for every texture |\n"
            "2 found in open pull requests and issues.\n"))
        self.assertEqual({q["state"] for q in self.forgejo.queries}, {"open"})

    def test_every_word_and_phrase_must_match(self):
        self.forgejo.add(10, "WIP: feat(vk): mesh shaders for the terrain",
                         "Draws the terrain with\nmesh  shaders where the driver has them.", pr={})
        self.forgejo.add(11, "perf(vk): fewer shaders", "A mesh of changes.", pr={})
        self.forgejo.add(12, "fix(vk): x", "calls `vk_upload_texture()` once a frame", pr={})
        out = self.run_forge("mesh shaders")[1]   # (one phrase, across the line break and the two spaces)
        self.assertIn("#10 ", out)
        self.assertNotIn("#11 ", out)
        self.assertIn("1 found", out)
        out = self.run_forge("mesh", "SHADERS")[1]   # (two words, each anywhere)
        self.assertIn("#10 ", out)
        self.assertIn("#11 ", out)
        self.assertIn("       A mesh of changes.\n", out)
        out = self.run_forge("vk_upload_texture")[1]
        self.assertIn("#12    PR     open    alice            fix(vk): x\n       calls `vk_upload_texture()` once a frame\n",
                      out)

    def test_a_long_description_shows_the_words_around_the_match(self):
        before = " ".join("word%d" % i for i in range(40))
        after = " ".join("more%d" % i for i in range(40))
        self.forgejo.add(7, "fix: x", before + " the RX_VK_FOO switch " + after, pr={})
        line = self.run_forge("rx_vk_foo")[1].splitlines()[1]
        self.assertTrue(line.startswith("       ...word"), line)
        self.assertIn(" the RX_VK_FOO switch more0 ", line)
        self.assertTrue(line.endswith("..."), line)
        self.assertLessEqual(len(line), 7 + 120 + 6)
        self.assertNotIn("word0 ", line)

    def test_a_title_match_shows_no_line(self):
        self.forgejo.add(8, "Tool: forge.py search", "", pr=None)
        self.assertEqual(self.run_forge("forge.py")[1],
                         "#8     issue  open    alice            Tool: forge.py search\n"
                         "1 found in open pull requests and issues.\n")

    def test_states(self):
        self.forgejo.add(1, "fix: merged one", "RX_VK_X", state="closed", pr={"merged": True})
        self.forgejo.add(2, "fix: closed one", "RX_VK_X", state="closed", pr={})
        self.forgejo.add(3, "Idea: closed issue", "RX_VK_X", state="closed")
        self.forgejo.add(4, "[WIP] fix: wip one", "RX_VK_X", pr={"draft": True})
        out = self.run_forge("RX_VK_X", "--state", "all")[1]
        self.assertEqual([line[:21] for line in out.splitlines() if line.startswith("#")],
                         ["#4     PR     wip    ", "#3     issue  closed ", "#2     PR     closed ",
                          "#1     PR     merged "])
        self.assertIn("4 found in all pull requests and issues.", out)
        out = self.run_forge("RX_VK_X", "--state", "closed")[1]
        self.assertIn("3 found in closed pull requests and issues.", out)
        self.assertEqual([q["state"] for q in self.forgejo.queries], ["all"] * 4 + ["closed"] * 4)   # (4 pages at once)

    def test_mine_and_limit_and_paging(self):
        for n in range(1, 131):
            self.forgejo.add(n, "fix: change %d" % n, "touches RX_VK_Y" if n % 2 else "nothing",
                             user="alice" if n % 3 else "bob", pr={})
        code, out, _ = self.run_forge("rx_vk_y")
        self.assertEqual(code, 0)
        self.assertIn("The newest 50 found in open pull requests and issues; there may be more (--limit 0 for all).",
                      out)
        self.assertEqual(sum(line.startswith("#") for line in out.splitlines()), 50)
        out = self.run_forge("rx_vk_y", "--limit", "0")[1]
        self.assertIn("65 found in open pull requests and issues.", out)
        self.assertEqual({int(q["page"]) for q in self.forgejo.queries[-4:]}, {1, 2, 3, 4})
        out = self.run_forge("rx_vk_y", "--mine", "--limit", "0")[1]
        self.assertEqual(self.forgejo.queries[-1]["created_by"], "alice")
        self.assertIn("43 found in your open pull requests and issues.", out)
        self.assertNotIn("bob", out)

    def test_nothing_found(self):
        self.forgejo.add(1, "fix: x", "y", pr={})
        self.assertEqual(self.run_forge("RX_VK_NOPE", "two words"),
                         (0, 'nothing found for "RX_VK_NOPE" "two words" in open pull requests and issues.\n', ""))
        self.assertEqual(self.run_forge("RX_VK_NOPE", "--mine", "--state", "closed")[1],
                         'nothing found for "RX_VK_NOPE" in your closed pull requests and issues.\n')
        code, _, err = self.run_forge("  ")
        self.assertEqual(code, 1)
        self.assertIn("what to search for", err)


if __name__ == "__main__":
    unittest.main()
