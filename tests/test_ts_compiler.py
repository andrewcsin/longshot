"""Game-free: a player's build gets the game's TypeScript compiler (liblongshot_ts.a), or stops saying why; never a game
whose TypeScript mods, the built-in Discord one too, silently do not start.

- the plan (scripts/longshot_ts.py plan): LONGSHOT_TS_A used as given (the release paths) or refused when unusable, none
  a JavaScript-only build that asked for it; with the sources here an archive is used only when its stamp is these
  sources' key (missing, stale, no stamp: built), the tree's or the cache's; with no sources (the AppImage's and the
  Builder's tools), the archive they carry, else an error;
- the key (source_key): the same for the same sources, another for a changed source file, crate checksum or Rust;
- ensure: builds into the cache when it must, with the Rust fetched first; offline (the Rust's download fails) or a
  failed build stops with what is missing and what to do, no archive made; fetch_only fetches and builds nothing; an
  archive that fits is used with nothing fetched;
- the pinned Rust (rust_downloads): every part of every host and target a static.rust-lang.org .tar.xz URL with a
  SHA-256;
- the wiring: nx2/make_game.py asks before the game is read (fetch_only) and at the compile, and hands nx2/build.py the
  answer as LONGSHOT_TS_A; nx2/build.py's ts_library asks nx2/ts_compiler.py and returns None only with a warning.

    python -I tests/test_ts_compiler.py
"""
import contextlib
import io
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import longshot_ts  # noqa: E402

KEY = "k" * 64


def plan(environ=None, in_tree=None, key=KEY, cache="/c", have=(), stamps=None):
    """plan with archives that are there (have) and their stamps (stamps: path -> key)"""
    stamps = stamps or {}
    with mock.patch.object(longshot_ts, "read_stamp", lambda p: stamps.get(p)):
        return longshot_ts.plan("linux", environ or {}, in_tree or "/t/host/ts/lib/linux/liblongshot_ts.a", key, cache,
                                ok=lambda p: p in have)


class Plan(unittest.TestCase):
    TREE = "/t/host/ts/lib/linux/liblongshot_ts.a"

    def cached(self, key=KEY):
        return longshot_ts.cached_path("/c", "linux", key)

    def test_missing_is_built(self):
        action, lib, why = plan()
        self.assertEqual(action, "build")
        self.assertEqual(lib, self.cached())
        self.assertIn("no archive", why)

    def test_present_with_its_stamp_is_used(self):
        self.assertEqual(plan(have={self.TREE}, stamps={self.TREE: KEY})[:2], ("use", self.TREE))
        self.assertEqual(plan(have={self.cached()}, stamps={self.cached(): KEY})[:2], ("use", self.cached()))

    def test_stale_is_built_again(self):
        # (a pull request's tools keep the nightly's archive: built from other sources, its stamp says so)
        action, lib, why = plan(have={self.TREE}, stamps={self.TREE: "o" * 64})
        self.assertEqual((action, lib), ("build", self.cached()))
        self.assertIn("other sources", why)
        # (the cache's archive of earlier sources neither)
        old = self.cached("o" * 64)
        self.assertEqual(plan(have={old}, stamps={old: "o" * 64})[0], "build")

    def test_no_stamp_is_built_again(self):
        # (an archive is never used only because it is there while the sources are: the nightly's has no stamp)
        action, _, why = plan(have={self.TREE})
        self.assertEqual(action, "build")
        self.assertIn("does not say", why)

    def test_given_is_used_as_given(self):
        # (the release paths: LONGSHOT_TS_A names the archive CI built; no stamp asked for, nothing built again)
        self.assertEqual(plan({"LONGSHOT_TS_A": "/ci/liblongshot_ts.a"}, have={"/ci/liblongshot_ts.a"})[:2],
                         ("use", "/ci/liblongshot_ts.a"))
        action, _, why = plan({"LONGSHOT_TS_A": "/ci/missing.a"})
        self.assertEqual(action, "error")
        self.assertIn("/ci/missing.a", why)

    def test_none_is_asked_for_and_warned(self):
        action, lib, why = plan({"LONGSHOT_TS_A": "none"}, have={self.TREE}, stamps={self.TREE: KEY})
        self.assertEqual((action, lib), ("none", None))
        self.assertIn("Discord", why)

    def test_without_sources(self):
        # (the AppImage's and the Builder's tools: no vendored crates, the archive the release built)
        self.assertEqual(plan(key=None, have={self.TREE})[:2], ("use", self.TREE))
        action, _, why = plan(key=None)
        self.assertEqual(action, "error")
        self.assertIn("sources", why)


class Key(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="longshot-ts-key-")
        self.addCleanup(tmp.cleanup)
        t = Path(tmp.name)
        self.crate, self.vendor = t / "host/ts", t / "third_party/oxc/vendor"
        (self.crate / "src").mkdir(parents=True)
        (self.crate / "Cargo.toml").write_text("[package]\n")
        (self.crate / "Cargo.lock").write_text("# lock\n")
        (self.crate / "src/lib.rs").write_text("fn a() {}\n")
        (self.vendor / "oxc-1.0.0").mkdir(parents=True)
        (self.vendor / "oxc-1.0.0/.cargo-checksum.json").write_text('{"files":{"a":"1"},"package":"p"}')

    def key(self):
        return longshot_ts.source_key("linux", str(self.crate), str(self.vendor))

    def test_present_and_changes(self):
        self.assertTrue(longshot_ts.sources_present(str(self.crate), str(self.vendor)))
        k = self.key()
        self.assertEqual(k, self.key())
        self.assertNotEqual(k, longshot_ts.source_key("windows", str(self.crate), str(self.vendor)))
        (self.crate / "src/lib.rs").write_text("fn b() {}\n")
        k2 = self.key()
        self.assertNotEqual(k, k2)
        (self.vendor / "oxc-1.0.0/.cargo-checksum.json").write_text('{"files":{"a":"2"},"package":"p"}')
        k3 = self.key()
        self.assertNotEqual(k2, k3)
        with mock.patch.object(longshot_ts.renhdrum, "RUST_VERSION", "0.0.1"):
            self.assertNotEqual(k3, self.key())

    def test_absent(self):
        shutil.rmtree(self.vendor)
        self.assertFalse(longshot_ts.sources_present(str(self.crate), str(self.vendor)))

    def test_the_checkouts_own(self):
        self.assertTrue(longshot_ts.sources_present())
        self.assertRegex(longshot_ts.source_key("linux"), r"^[0-9a-f]{64}$")


class Ensure(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="longshot-ts-ensure-")
        self.addCleanup(tmp.cleanup)
        self.cache = os.path.join(tmp.name, "work", "longshot_ts")
        self.tree = os.path.join(tmp.name, "tree", longshot_ts.NAME)   # (no archive in the tree)
        self.builds, self.fetches = [], []
        for p in (mock.patch.object(longshot_ts, "default_out", lambda target: self.tree),
                  mock.patch.object(longshot_ts, "sources_present", lambda: True),
                  mock.patch.object(longshot_ts, "source_key", lambda target: KEY),
                  mock.patch.object(longshot_ts, "usable", lambda p, target: os.path.isfile(p)),
                  mock.patch.object(longshot_ts.renhdrum, "host", lambda: "linux")):
            p.start()
            self.addCleanup(p.stop)

    def ensure(self, environ=None, ready=False, offline=False, broken=False, **kw):
        def toolchain(cache, target):
            self.fetches.append(cache)
            if offline:   # (as install's fail() after helpers.download's OSError)
                raise SystemExit(1)
            return os.path.join(cache, "bin")

        def build(a):
            self.builds.append(a)
            if broken:
                raise SystemExit(1)
            os.makedirs(os.path.dirname(a.out), exist_ok=True)
            Path(a.out).write_bytes(b"archive")
            longshot_ts.write_stamp(a.out, a.key)
            return 0
        out = io.StringIO()
        with mock.patch.object(longshot_ts, "toolchain", toolchain), mock.patch.object(longshot_ts, "cmd_build", build), \
                mock.patch.object(longshot_ts, "rust_ready", lambda cache, target: ready), \
                contextlib.redirect_stdout(out):
            try:
                return longshot_ts.ensure("linux", self.cache, environ or {}, **kw), out.getvalue()
            except SystemExit as e:
                return e, out.getvalue()

    def test_missing_fetches_then_builds_into_the_cache(self):
        lib, said = self.ensure()
        self.assertEqual(lib, longshot_ts.cached_path(self.cache, "linux", KEY))
        self.assertEqual(Path(lib).read_bytes(), b"archive")
        self.assertEqual(longshot_ts.read_stamp(lib), KEY)
        self.assertEqual(len(self.fetches), 1)
        self.assertIn("about %d MB" % longshot_ts.DOWNLOAD_MB, said)
        # (the next build: used as it is, nothing fetched or built)
        self.fetches.clear()
        self.builds.clear()
        self.assertEqual(self.ensure(ready=True)[0], lib)
        self.assertEqual((self.fetches, self.builds), ([], []))

    def test_stale_in_the_tree_is_built_again(self):
        os.makedirs(os.path.dirname(self.tree))
        Path(self.tree).write_bytes(b"nightly's")
        lib, _ = self.ensure(ready=True)
        self.assertEqual(len(self.builds), 1)
        self.assertNotEqual(lib, self.tree)
        longshot_ts.write_stamp(self.tree, "o" * 64)
        self.builds.clear()
        shutil.rmtree(os.path.join(self.cache, "lib"))
        self.assertNotEqual(self.ensure(ready=True)[0], self.tree)
        self.assertEqual(len(self.builds), 1)
        longshot_ts.write_stamp(self.tree, KEY)   # (scripts/longshot_ts.py build from these sources)
        self.builds.clear()
        self.assertEqual(self.ensure(ready=True)[0], self.tree)
        self.assertEqual(self.builds, [])

    def test_offline_stops_and_says_what_to_do(self):
        e, _ = self.ensure(offline=True)
        self.assertIsInstance(e, SystemExit)
        self.assertIsInstance(e.code, str)
        for words in ("internet", "LONGSHOT_TS_A=none", "Discord", longshot_ts.renhdrum.DIST):
            self.assertIn(words, e.code)
        self.assertEqual(self.builds, [])
        self.assertFalse(os.path.exists(os.path.join(self.cache, "lib")))
        # (before the game is read too)
        e, _ = self.ensure(offline=True, fetch_only=True)
        self.assertIsInstance(e, SystemExit)

    def test_failed_build_stops(self):
        e, _ = self.ensure(ready=True, broken=True)
        self.assertIsInstance(e, SystemExit)
        self.assertIn("did not build", e.code)
        self.assertIn("LONGSHOT_TS_A=none", e.code)

    def test_fetch_only_and_dry_run_build_nothing(self):
        self.assertEqual(self.ensure(fetch_only=True)[0], None)
        self.assertEqual((len(self.fetches), self.builds), (1, []))
        self.fetches.clear()
        lib, said = self.ensure(dry_run=True)
        self.assertEqual((self.fetches, self.builds), ([], []))
        self.assertIn("dry run", said)
        self.assertFalse(os.path.exists(lib))

    def test_none_and_given(self):
        lib, said = self.ensure({"LONGSHOT_TS_A": "none"})
        self.assertIsNone(lib)
        self.assertIn("WARNING", said)
        given = os.path.join(os.path.dirname(self.cache), "ci.a")
        os.makedirs(os.path.dirname(given), exist_ok=True)
        Path(given).write_bytes(b"ci")
        self.assertEqual(self.ensure({"LONGSHOT_TS_A": given})[0], given)
        self.assertEqual((self.fetches, self.builds), ([], []))
        e, _ = self.ensure({"LONGSHOT_TS_A": given + ".missing"})
        self.assertIsInstance(e, SystemExit)

    def test_without_sources_and_archive_stops(self):
        with mock.patch.object(longshot_ts, "sources_present", lambda: False):
            e, _ = self.ensure()
        self.assertIsInstance(e, SystemExit)
        self.assertIn("Discord", e.code)


class PinnedRust(unittest.TestCase):
    def test_every_part_has_a_url_and_sha256(self):
        r = longshot_ts.renhdrum
        for host in r.RUST:
            for target in longshot_ts.TARGETS:
                parts = longshot_ts.rust_downloads(host, target)
                self.assertEqual(len(parts), 3 if host == target else 4, (host, target))
                for name, url, sha in parts:
                    self.assertRegex(url, r"^https://static\.rust-lang\.org/dist/[a-z-]+-%s-[a-z0-9_-]+\.tar\.xz$"
                                     % r.RUST_VERSION.replace(".", r"\."))
                    self.assertTrue(url.endswith("/" + name + ".tar.xz"))
                    self.assertRegex(sha, r"^[0-9a-f]{64}$")
                self.assertEqual(len({s for _, _, s in parts}), len(parts))
        self.assertEqual(set(r.RUST), set(longshot_ts.TARGETS))
        self.assertEqual(set(r.RUST_STD), set(longshot_ts.TARGETS))


class Wiring(unittest.TestCase):
    def test_make_game_asks_early_and_hands_it_on(self):
        mg = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        fetch = mg.index("    ts_compiler(work, fetch_only=True)")
        self.assertLess(fetch, mg.index('    say("stage", "read", "Reading your game files")'))
        build = mg.index("    ts_compiler(work)   #")
        self.assertLess(mg.index('    say("stage", "compile", "Compiling")'), build)
        self.assertLess(build, mg.index('run(PY + ["nx2/build.py", "--standalone"'))
        self.assertIn('os.environ["LONGSHOT_TS_A"] = lib or "none"', mg)

    def test_build_never_quietly_without(self):
        build = (ROOT / "nx2/build.py").read_text(encoding="utf-8")
        body = build[build.index("def _ts_library():"):build.index("# (what the library needs of the system at the link")]
        self.assertIn("ts_compiler.for_build(", body)
        # (each None it returns is said: MSVC's route warned, a dry run's reason printed; none quietly)
        for i, line in enumerate(body.splitlines()):
            if line.strip() == "return None":
                self.assertRegex(body.splitlines()[i - 1] + body.splitlines()[i - 2], r"print\(|WARNING|dry run", line)
        self.assertNotIn("os.path.isfile(lib) else None", build)


if __name__ == "__main__":
    unittest.main()
