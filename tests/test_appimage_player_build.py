"""Game-free: a player's build starts from the tree the Linux AppImage carries. Runs the real tools-copy block of
scripts/linux/appimage.sh into a temporary folder, longshot-build in its bin/ as the image has it, then runs
`longshot-build compile --dry-run` from there, as AppRun --cli runs it: its whole start up to the compile, where the lifted
game is first needed, failing on any other file the compile would read that is not in the tree (the Vulkan back end's
sources among them: every player's build compiles it). 2026-11-10: the build wrote the menu's fonts from
third_party/fonts at every start, the AppImage did not carry that folder, and every Linux player's build stopped (#1567);
CI had packaged the AppImage and never started a build from it. The AppImage workflow does the same with the real image:
scripts/linux/check_player_build.sh.

The dry run needs longshot-build (LONGSHOT_BUILD_BIN, else rust/target/release/longshot-build) and tools.lock's linux-x64
build tools (TOOLS, else build-linux/tools: scripts/tools.py install build-linux/tools --system linux-x64); without them
those checks are skipped, and the workflow's check runs them.

    python -I -B tests/test_appimage_player_build.py
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILDER = Path(os.environ.get("LONGSHOT_BUILD_BIN") or ROOT / "rust/target/release/longshot-build")
TOOLS = Path(os.environ.get("TOOLS") or ROOT / "build-linux/tools")


def package(tools, builder):
    """appimage.sh's own copy of the tools into <tools> (its T), with <builder> as its longshot-build"""
    script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
    start = script.index("# ---- the tools (the sources")
    end = script.index("# ---- end of the licences", start)
    return subprocess.run(["bash", "-euo", "pipefail", "-c", script[start:end]], cwd=ROOT,
                          env=dict(os.environ, T=str(tools), VERSION="test", BUILDER=str(builder)),
                          capture_output=True, text=True)


def dry_run(tools, work, *args):
    """longshot-build compile --dry-run from the packaged tree, with AppRun's variables for the build tools
    (builder/linux/tools.sh), and nothing else of this PC's"""
    env = {"PATH": "/usr/bin:/bin", "HOME": str(work / "home"), "LANG": "C.UTF-8", "LONGSHOT_TOOLS": str(tools),
           "EMSDK": str(TOOLS / "usr/lib/longshot/emsdk"), "LONGSHOT_SYSROOT": str(TOOLS / "usr/lib/longshot/sysroot"),
           "LONGSHOT_FFMPEG": str(TOOLS / "usr/lib/longshot/ffmpeg"), "RX_CPM": str(TOOLS / "usr/share/longshot/cpm"),
           "RX_MARCH": "x86-64-v3"}
    return subprocess.run([str(tools / "bin/longshot-build"), "compile", "--work", str(work / "work"), "--dry-run", *args],
                          cwd=work, env=env, capture_output=True, text=True, timeout=300)


@unittest.skipUnless(sys.platform.startswith("linux"), "the AppImage is made on Linux")
@unittest.skipUnless(BUILDER.is_file() and (TOOLS / ".tools").is_dir(),
                     "no longshot-build (LONGSHOT_BUILD_BIN) or no build tools (TOOLS) here")
class PlayerBuildFromTheAppImage(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="longshot-appimage-build-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.tools = self.root / "AppDir/usr/share/longshot"
        self.tools.mkdir(parents=True)
        r = package(self.tools, BUILDER)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        (self.root / "home").mkdir()

    def test_starts_from_the_packaged_tree(self):
        r = dry_run(self.tools, self.root)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        # (no DLSS, no FSR 4: the back end is compiled from the image's gpu/vk all the same, as every build compiles it)
        self.assertIn("the Vulkan back end: Vulkan ", r.stdout)
        self.assertNotIn("with NVIDIA DLSS", r.stdout)
        self.assertNotIn("with AMD FSR 4", r.stdout)
        self.assertRegex(r.stdout, r"dry run: [1-9]\d* files to compile besides the lift's, 0 missing")

    def test_fsr_compiles_the_back_end_from_the_packaged_tree(self):
        # (AMD FSR 4 chosen: the build compiles gpu/vk from the image's tree with AMD's FSR API headers, which the image
        # carries in third_party/fidelityfx)
        r = dry_run(self.tools, self.root, "--upscaler", "fsr4")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("with AMD FSR 4", r.stdout)
        self.assertRegex(r.stdout, r"dry run: [1-9]\d* files to compile besides the lift's, 0 missing")

    def test_a_file_the_image_lacks_fails(self):
        (self.tools / "third_party/zbic/zstd.c").unlink()
        r = dry_run(self.tools, self.root)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("missing: " + str(self.tools / "third_party/zbic/zstd.c"), r.stdout)
        self.assertIn("Longshot's tools are incomplete", r.stdout + r.stderr)   # (the tools_incomplete error)


@unittest.skipUnless(sys.platform.startswith("linux"), "the AppImage is made on Linux")
class TheTree(unittest.TestCase):
    def test_the_image_carries_the_sources_and_assets_and_no_python(self):
        with tempfile.TemporaryDirectory(prefix="longshot-appimage-tree-") as temp:
            tools = Path(temp) / "tools"
            tools.mkdir()
            fake = Path(temp) / "longshot-build"
            fake.write_text("#!/bin/sh\n")
            r = package(tools, fake)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            # (what longshot-build's layout.rs is_tree asks of a tree, and the program in its bin/)
            for d in ("host", "gpu/vk", "third_party", "assets"):
                self.assertTrue((tools / d).is_dir(), d)
            self.assertTrue(os.access(tools / "bin/longshot-build", os.X_OK))
            self.assertTrue((tools / "gpu/vk/vk_main.cpp").is_file())
            self.assertTrue((tools / "assets/profiles").is_dir())
            self.assertTrue((tools / "builder/linux/longshot-folder").is_file())   # (build-driver's finished_files)
            self.assertTrue((tools / "builder/linux/tools.sh").is_file())
            for gone in ("nx2", "scripts", "third_party/a64-kit"):
                self.assertFalse((tools / gone).exists(), gone)
            # (the vendored shader recompilers' own generator scripts under gpu/ aside: sources, never run)
            self.assertEqual([p for p in tools.rglob("*.py") if not p.relative_to(tools).parts[0] == "gpu"], [])


class TheChecksAreWired(unittest.TestCase):
    def test_the_workflow_checks_the_image_it_made(self):
        flow = (ROOT / ".forgejo/workflows/build-linux.yml").read_text(encoding="utf-8")
        self.assertLess(flow.index("scripts/longshot_build.py build --target linux --profile dist"),
                        flow.index("run: scripts/linux/appimage.sh"))
        self.assertLess(flow.index("run: scripts/linux/appimage.sh"), flow.index("run: scripts/linux/check_player_build.sh"))
        self.assertNotIn("nx2/", flow)

    def test_the_check_runs_the_image_s_own_builder(self):
        script = (ROOT / "scripts/linux/check_player_build.sh").read_text(encoding="utf-8")
        self.assertIn('"$R/AppRun" --cli', script)
        self.assertIn("LONGSHOT_BUILDER_HOME=", script)
        self.assertIn('compile --work "$TMP/work" --dry-run', script)
        self.assertIn("--upscaler fsr4", script)
        self.assertIn("dry run: the third-party objects: ([1-9][0-9]*) of \\1 in ", script)
        # (the compile's own words, which the check greps for)
        drive = (ROOT / "rust/crates/build-driver/src/build.rs").read_text(encoding="utf-8")
        self.assertIn('"dry run: the third-party objects: {} of {} in the tools\' set"', drive)

    def test_no_prebuilt_renderer(self):
        # (2026-11-14: the AppImage's prebuilt Vulkan back end is gone, and every build compiles it, as with DLSS and FSR 4: one
        # way to build it. appimage.sh builds no renderer and copies none into the image)
        apprun = (ROOT / "builder/linux/AppRun").read_text(encoding="utf-8")
        self.assertNotIn("longshot_vk.so", apprun)
        script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
        self.assertNotIn("RX_VK_ONLY", script)
        # (the image's: $TOOLS/usr/lib/longshot is the build tools' install, tools.lock's places, outside the image)
        self.assertNotIn("$APPDIR/usr/lib/longshot", script)
        self.assertRegex(script, r'\ncp -a gpu/vk gpu/compat gpu/third_party gpu/render "\$T/gpu/"\n')
        self.assertIn('--third-party-objects "$T/third_party_objects"', script)
        self.assertNotRegex(script, r"\bpython3? [^\n]*nx2/")


if __name__ == "__main__":
    unittest.main()
