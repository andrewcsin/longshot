"""Every Cargo.lock of the tree takes its crates from crates.io, or from git pinned to a full commit on an allowlisted
host (github.com, git.magicbean.dev: scripts/renhdrum.py GIT_HOSTS), never a tag, a branch or another host: a release
vendors exactly what the lock pins (scripts/renhdrum.py vendor_crates, vendor_git), and a tag or branch can move.

    python -I -B tests/test_cargo_lock_sources.py
"""
import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.append(str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("renhdrum_under_test", ROOT / "scripts" / "renhdrum.py")
rh = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rh)

C = "f799f174b5db10f1fa9e136594e53de82d4f4f83"


def locks():
    out = subprocess.run(["git", "-C", str(ROOT), "ls-files", "*Cargo.lock"], capture_output=True, text=True)
    files = [ROOT / f for f in out.stdout.split()] if out.returncode == 0 and out.stdout.strip() else []
    return files or [p for p in ROOT.rglob("Cargo.lock") if "target" not in p.parts]


def refused(text):
    """(name, source) of each package of a Cargo.lock's text that is neither crates.io's nor a pinned git source"""
    out = []
    for block in text.split("[[package]]"):
        name = re.search(r'^name = "([^"]+)"', block, re.M)
        source = re.search(r'^source = "([^"]+)"', block, re.M)
        if name and source and not source.group(1).startswith("registry+https://github.com/rust-lang/crates.io-index") \
                and rh.git_source(source.group(1)) is None:
            out.append((name.group(1), source.group(1)))
    return out


class CargoLockSources(unittest.TestCase):
    def test_every_crate_is_from_crates_io_or_a_pinned_commit(self):
        found = locks()
        self.assertIn(ROOT / "Cargo.lock", found)
        for lock in found:
            with self.subTest(lock=str(lock.relative_to(ROOT))):
                self.assertEqual(refused(lock.read_text(encoding="utf-8")), [],
                                 "%s takes crates from a source a release can't pin: use a crates.io release, or git "
                                 "with rev = \"<full commit>\" from %s" % (lock.relative_to(ROOT), " or ".join(rh.GIT_HOSTS)))

    def test_what_a_git_source_may_be(self):
        ok = "git+https://github.com/oxc-project/oxc?rev=%s#%s" % (C, C)
        self.assertEqual(rh.git_source(ok), ("https://github.com/oxc-project/oxc", C))
        self.assertEqual(rh.git_source("git+https://git.magicbean.dev/MagicBeanDev/x?rev=%s#%s" % (C, C))[1], C)
        for bad in ("git+https://github.com/oxc-project/oxc?tag=crates_v0.157.0#%s" % C,
                    "git+https://github.com/oxc-project/oxc?branch=main#%s" % C,
                    "git+https://github.com/oxc-project/oxc#%s" % C,
                    "git+https://github.com/oxc-project/oxc?rev=f799f174#%s" % C,
                    "git+https://gitlab.com/x/y?rev=%s#%s" % (C, C),
                    "git+http://github.com/x/y?rev=%s#%s" % (C, C),
                    "git+https://github.com/x/y?rev=%s#%s" % (C, "0" * 40)):
            with self.subTest(bad=bad):
                self.assertIsNone(rh.git_source(bad))

    def test_the_release_s_vendoring_takes_pinned_git_and_refuses_the_rest(self):
        reg = '[[package]]\nname = "a"\nversion = "1.0.0"\nsource = "registry+https://github.com/rust-lang/crates.io-index"\nchecksum = "%s"\n' % ("1" * 64)
        pinned = '[[package]]\nname = "b"\nversion = "0.1.0"\nsource = "git+https://github.com/x/y?rev=%s#%s"\n' % (C, C)
        git = []
        self.assertEqual(rh.locked_crates(reg + pinned, git), [("a", "1.0.0", "1" * 64)])
        self.assertEqual(git, [("b", "0.1.0", "https://github.com/x/y", C)])
        with self.assertRaises(SystemExit):
            rh.locked_crates(reg + pinned)   # (renhdrum's own lock: crates.io only)
        with self.assertRaises(SystemExit):
            rh.locked_crates(pinned.replace("?rev=%s" % C, "?tag=v1"), [])

    def test_the_patch_of_a_repository_is_read_whole(self):
        toml = ('[workspace]\n\n[patch."https://github.com/x/y"]\na = { version = "=1" }\nb = { version = "=2" }\n\n'
                '[profile.dev]\nopt-level = 1\n')
        self.assertEqual(rh.patch_section(toml, "https://github.com/x/y"),
                         '[patch."https://github.com/x/y"]\na = { version = "=1" }\nb = { version = "=2" }\n\n')
        self.assertEqual(rh.patch_section(toml, "https://github.com/x/z"), "")
        self.assertIn("oxc_allocator", rh.patch_section((ROOT / "Cargo.toml").read_text(),
                                                         "https://github.com/oxc-project/oxc"))


if __name__ == "__main__":
    unittest.main()
