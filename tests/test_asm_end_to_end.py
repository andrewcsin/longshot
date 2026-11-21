"""The hand-written x86-64 kernels through the build end to end: one kernel of both modules (gpu/asm) and one of each
module alone (host/asm: the game's, gpu/vk/asm: the renderer's), authored here in a tree of their own with the real
gpu/asm/lsasm.h, compiled by clang with the build's own code (nx2/build.py): main()'s planner (plan_modules), its plan
(plan_jobs, with the hash record a build loads and saves), its compile (compile_one, on as many threads as main() starts
them, the shared kernel's two jobs at once), rekey_depfiles, and the link lists main() writes (its own statements, run
here). Each module's link list is then linked with a caller and run: each kernel gives its own value.

- a cold build compiles every kernel; a second build compiles nothing, nor does one in a new work folder from the first's
  object cache (as a pack's is: scripts/devtools/packs.py link_objects), whose modules are the first's (module_changed);
- an included file renamed with the kernel still naming it compiles that kernel again, and fails as a clean build would
  (no object of the old key is taken); with the kernel naming the new file it compiles again and works, and only the
  kernels that include it compile;
- an included file's edit compiles the kernels that read it, and its revert compiles nothing, linking the objects the cold
  build made, unchanged (the object cache's entry under the old key is still the old object);
- a build stopped while the assembler writes an edited kernel's object (clang's writes in place: a stand-in writes its
  first bytes and is killed, and the build goes no further), then the edit reverted: the next build links the cold build's
  object from the cache, not what the stopped assembler left;
- a developer pack (scripts/devtools/packs.py: route, link_inputs_changed, renderer_untouched, link_objects,
  module_changed, as cmd_pack runs them; no game, no make_game.py): a game kernel's change builds the game alone, a
  renderer kernel's the renderer alone, a shared kernel's both; each pack compiles the kernels that changed, its modules
  differ from the base's, and the base's own objects and cache stay as they were;
- the Linux AppImage's staging (scripts/linux/appimage.sh, its source-copy block, run with bash on the tree; no AppImage
  built) carries the three kernels and their includes, and a player's build from the staged tree compiles and links them.

The callers run where this CPU runs x86-64-v3, the level the build's flags are fixed at here (tests/asm_kit.py runs_v3);
elsewhere they are linked only. nx2/build.py is imported as tests/test_asm_build.py imports it (RX_MARCH fixed, the
build's own variables cleared, no process started by the import). The staging needs bash: on Windows the one of Git for
Windows, else that check is skipped.

python -I -B tests/test_asm_end_to_end.py [--cxx <C++ compiler>] [--clang <clang>]
    (default: $CXX, else g++; clang: the one given, else beside the compiler, else on PATH)
"""
import argparse
import ast
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
sys.path[:0] = [str(TESTS), str(ROOT / "scripts")]
import asm_kit  # noqa: E402
from test_asm_build import build  # noqa: E402  (nx2/build.py, imported with the test's own settings)
from devtools import packs  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
CXX = os.environ.get("CXX") or "g++"
CLANG = None   # (main(): asm_kit.find_clang)

SHARED, GAME, RENDERER = "gpu/asm/e2e.S", "host/asm/game.S", "gpu/vk/asm/vk.S"
GAME_OBJS = ["host_asm_game.o", "host_lsasm_e2e.o"]
VK_OBJS = ["vk_asm_vk.o", "vk_lsasm_e2e.o"]
SHARED_OBJS = {"host_lsasm_e2e.o", "vk_lsasm_e2e.o"}
# (each kernel returns its argument plus the value its include defines: 11, 22, 33)
TREE = {
    SHARED: '#include "lsasm.h"\n#include "e2e_bias.inc"\n'
            "LSASM_FUNC lsasm_e2e_shared\n    LSASM_ARGS 1\n    LSASM_END_PROLOGUE\n"
            "    lea rax, [rdi + E2E_SHARED_BIAS]\n    LSASM_RET\nLSASM_ENDFUNC lsasm_e2e_shared\n",
    "gpu/asm/e2e_bias.inc": "#define E2E_SHARED_BIAS 11\n",
    GAME: '#include "../../gpu/asm/lsasm.h"\n#include "game.h"\n'
          "LSASM_FUNC lsasm_e2e_game\n    LSASM_ARGS 1\n    LSASM_END_PROLOGUE\n"
          "    lea rax, [rdi + E2E_GAME_BIAS]\n    LSASM_RET\nLSASM_ENDFUNC lsasm_e2e_game\n",
    "host/asm/game.h": "#define E2E_GAME_BIAS 22\n",
    RENDERER: '#include "../../asm/lsasm.h"\n#include "vk.inc"\n'
              "LSASM_FUNC lsasm_e2e_vk\n    LSASM_ARGS 1\n    LSASM_END_PROLOGUE\n"
              "    lea rax, [rdi + E2E_VK_BIAS]\n    LSASM_RET\nLSASM_ENDFUNC lsasm_e2e_vk\n",
    "gpu/vk/asm/vk.inc": "#define E2E_VK_BIAS 33\n",
}
# (what each module's caller prints: the shared kernel's and its own kernel's value for 1000)
CALLER = r"""#include <stdint.h>
#include <stdio.h>
#include "lsasm.h"
extern "C" LSASM_ABI uint64_t lsasm_e2e_shared(uint64_t);
extern "C" LSASM_ABI uint64_t @OWN@(uint64_t);
int main() { printf("%llu %llu\n", (unsigned long long)lsasm_e2e_shared(1000), (unsigned long long)@OWN@(1000)); }
"""
COLD = {"game": "1011 1022", "renderer": "1011 1033"}
MODULE_NAMES = {"objs.rsp": "game", "vk_objs.rsp": "renderer"}   # (packs.MODULES' link lists)


def make_tree(root):
    """The kernels' tree: the real lsasm.h, the three kernels and their includes, and nx2/build.py (packs.route reads it)"""
    for rel, text in TREE.items():
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_text(text, encoding="utf-8", newline="\n")
    shutil.copyfile(ROOT / "gpu/asm/lsasm.h", root / "gpu/asm/lsasm.h")
    (root / "nx2").mkdir()
    shutil.copyfile(ROOT / "nx2/build.py", root / "nx2/build.py")


def edit(path, old, new):
    text = path.read_text(encoding="utf-8")
    assert old in text, (path, old)
    path.write_text(text.replace(old, new), encoding="utf-8", newline="\n")


def main_statements(*names):
    """main()'s own statements that write these link lists (open(<name>, ...).write(...)), to be run here"""
    tree = ast.parse((ROOT / "nx2/build.py").read_text(encoding="utf-8"))
    main = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "main")
    found = {}
    for n in ast.walk(main):
        if (isinstance(n, ast.Expr) and isinstance(n.value, ast.Call) and isinstance(n.value.func, ast.Attribute)
                and n.value.func.attr == "write" and isinstance(n.value.func.value, ast.Call)
                and isinstance(n.value.func.value.func, ast.Name) and n.value.func.value.func.id == "open"
                and isinstance(n.value.func.value.args[0], ast.Name) and n.value.func.value.args[0].id in names):
            found.setdefault(n.value.func.value.args[0].id, []).append(n)
    assert sorted(found) == sorted(names) and all(len(v) == 1 for v in found.values()), \
        "main() writes each link list once: %s" % {k: len(v) for k, v in found.items()}
    return compile(ast.Module(body=[found[k][0] for k in names], type_ignores=[]), "nx2/build.py", "exec")


WRITE_LISTS = main_statements("rsp", "vrsp")

# (an assembler that writes the first bytes of its object in place, then is killed: argv[1] the object, argv[2] the bytes)
STAND_IN = ("import sys, time\n"
            "f = open(sys.argv[1], 'wb')\nf.write(bytes.fromhex(sys.argv[2]))\nf.flush()\n"
            "print('written', flush=True)\ntime.sleep(600)\n")


class Stopped(Exception):
    """The build stopped while the assembler wrote an object (its process tree terminated)"""


def run_build(tree, work, game=True, renderer=True, stop=None):
    """One build of the kernels in work, as main() runs it (RX_GAME_ONLY: renderer False; RX_VK_ONLY: game False):
    {"planned": the objects plan_jobs found to compile, "compiled": those a compiler was started for, "failed": those that
    failed alone too, "game"/"renderer": the link lists (names), "out": the build folder}. stop: (an object, its first
    bytes): its compile is a stand-in assembler that writes those bytes to it and is killed, and the build stops there
    (Stopped), as one whose process tree was terminated"""
    out = Path(work) / "sa" / "build"
    obj_dir = out / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    started = []
    real_popen = subprocess.Popen

    def popen(cmd, *args, **kwargs):   # (only watched: the compiler runs as it is asked)
        obj = cmd[cmd.index("-o") + 1]
        started.append(os.path.basename(obj))
        if stop and os.path.basename(obj) == stop[0]:
            with real_popen([sys.executable, "-I", "-c", STAND_IN, obj, stop[1].hex()], stdout=subprocess.PIPE,
                            text=True) as p:
                written = p.stdout.readline().strip()
                p.kill()
            raise Stopped("%s: %s" % (obj, written))
        return real_popen(cmd, *args, **kwargs)

    with mock.patch.object(build, "HOST", str(Path(tree) / "host")), mock.patch.object(build, "GPU", str(Path(tree) / "gpu")), \
            mock.patch.object(build, "OBJ_CACHE", str(Path(work) / "objcache")), mock.patch.object(build, "GATE", None), \
            mock.patch.dict(build.PLANNED, clear=True), mock.patch.dict(build.DEPFILE_JOBS, clear=True), \
            mock.patch.dict(build._HEADER_DIGESTS, clear=True), mock.patch.object(build.subprocess, "Popen", popen):
        build.load_hashes(str(out))
        vk = str(Path(tree) / "gpu" / "vk") if renderer else None
        jobs, objs, vk_objs = build.plan_modules(CLANG, str(obj_dir), [], [], True, vk, not game)
        work_jobs, keys = build.plan_jobs(jobs)
        build.PLANNED.update(keys)
        build.save_hashes(str(out))
        with concurrent.futures.ThreadPoolExecutor(4) as ex:
            first = list(ex.map(build.compile_one, jobs))
        failed = []
        for job, (_, _, err) in zip(jobs, first):
            if err and build.compile_one(job)[2]:   # (main() tries a failed one again, alone)
                failed.append(os.path.basename(job[2]))
        if not failed:
            build.rekey_depfiles(jobs)
            scope = {"open": open, "os": os, "rsp": str(out / "objs.rsp"), "objs": objs,
                     "vrsp": str(out / "vk_objs.rsp"), "vk_objs": vk_objs}
            exec(WRITE_LISTS, scope)
    names = lambda paths: [os.path.basename(p) for p in paths]
    return {"planned": set(names(j[2] for j in work_jobs)), "compiled": set(started), "failed": failed,
            "game": names(objs), "renderer": names(vk_objs), "out": out}


def snapshot(folder):
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in Path(folder).rglob("*") if p.is_file()}


def git_bash():
    """bash for the AppImage's block: the system's; on Windows Git for Windows' (System32's bash.exe is WSL's), found from
    its git (cmd\\git.exe, mingw64\\bin\\git.exe)"""
    if os.name != "nt":
        return shutil.which("bash")
    git = shutil.which("git")
    for top in (Path(git).resolve().parents[:3] if git else ()):
        for candidate in (top / "bin" / "bash.exe", top / "usr" / "bin" / "bash.exe"):
            if candidate.is_file():
                return str(candidate)
    return None


class EndToEnd(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory(prefix="asm-e2e-probe-")
        cls.addClassCleanup(temporary.cleanup)
        cls.runs = asm_kit.runs_v3(CXX, temporary.name)
        if not cls.runs:
            print("note: this CPU does not run x86-64-v3: the callers are linked, not run")

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="asm-e2e-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.tree = self.root / "tree"
        make_tree(self.tree)
        self.n = 0

    def module(self, build_dir, tree, which):
        """The module's link list (main()'s response file, as packs.link_list reads it) linked with a caller; what it prints"""
        rsp, own = ("objs.rsp", "lsasm_e2e_game") if which == "game" else ("vk_objs.rsp", "lsasm_e2e_vk")
        self.n += 1
        caller = self.root / ("caller_%d.cpp" % self.n)
        caller.write_text(CALLER.replace("@OWN@", own), encoding="utf-8")
        exe = self.root / ("caller_%d%s" % (self.n, ".exe" if os.name == "nt" else ""))
        objs = list(packs.link_list(str(build_dir), rsp).values())
        subprocess.run([CXX, "-I" + str(Path(tree) / "gpu/asm"), str(caller), *objs, "-o", str(exe)], check=True)
        if not self.runs:
            return COLD[which]
        return subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.strip()

    def cold(self, work, tree=None):
        tree = tree or self.tree
        b = run_build(tree, work)
        self.assertEqual(b["failed"], [])
        self.assertEqual(b["game"], GAME_OBJS)
        self.assertEqual(b["renderer"], VK_OBJS)
        self.assertEqual(b["planned"], set(GAME_OBJS + VK_OBJS))
        self.assertTrue({"host_asm_game.o", "vk_asm_vk.o"} <= b["compiled"] <= set(GAME_OBJS + VK_OBJS) and
                        b["compiled"] & SHARED_OBJS, b["compiled"])
        self.assertEqual(self.module(b["out"], tree, "game"), COLD["game"])
        self.assertEqual(self.module(b["out"], tree, "renderer"), COLD["renderer"])
        return b

    def again(self, work, compiled, game=True, renderer=True):
        """A build in work that compiles these objects (a set; or a function that checks it) and fails none"""
        b = run_build(self.tree, work, game, renderer)
        self.assertEqual(b["failed"], [])
        if callable(compiled):
            compiled(b["compiled"])
        else:
            self.assertEqual(b["compiled"], compiled)
        return b

    def shared(self, *others):
        """A check of a build that compiles the shared kernel and these objects: its two jobs have one key, and the one
        that finds the other's object in the cache (keyed by every header of gpu/asm, which compile_one publishes at once)
        links it instead; when both are keyed by their depfiles neither publishes before rekey_depfiles, and both compile"""
        def check(got):
            self.assertTrue(got & SHARED_OBJS, "the shared kernel was not compiled: %s" % sorted(got))
            self.assertEqual(got - SHARED_OBJS, set(others))
        return check

    def test_a_cold_build_then_cached_rebuilds(self):
        work = self.root / "work"
        base = self.cold(work)
        objects = snapshot(base["out"] / "obj")
        b = self.again(work, set())
        self.assertEqual(b["planned"], set(), "a rebuild planned work")
        self.assertEqual(snapshot(b["out"] / "obj"), objects)
        # (a new work folder from the first one's object cache, as a pack's: packs.link_objects)
        other = self.root / "other"
        packs.link_objects(str(work), str(other))
        b = self.again(other, set())
        for _, _, rsp, stamped in packs.MODULES:
            self.assertFalse(packs.module_changed(str(base["out"]), str(b["out"]), rsp, stamped, False),
                             "%s: the objects from the cache are not the first build's" % rsp)

    def test_a_renamed_include(self):
        work = self.root / "work"
        self.cold(work)
        (self.tree / "gpu/asm/e2e_bias.inc").rename(self.tree / "gpu/asm/e2e_offset.inc")
        b = run_build(self.tree, work)
        self.assertEqual(sorted(b["failed"]), sorted(SHARED_OBJS), "a kernel whose include is gone was not compiled again")
        self.assertEqual(b["compiled"], SHARED_OBJS, "a kernel whose include is gone was taken from the cache")
        edit(self.tree / SHARED, '"e2e_bias.inc"', '"e2e_offset.inc"')
        b = self.again(work, self.shared())
        self.assertEqual(self.module(b["out"], self.tree, "game"), COLD["game"])
        self.assertEqual(self.module(b["out"], self.tree, "renderer"), COLD["renderer"])
        self.again(work, set())
        (self.tree / "host/asm/game.h").rename(self.tree / "host/asm/game_bias.h")
        edit(self.tree / GAME, '"game.h"', '"game_bias.h"')
        b = self.again(work, {"host_asm_game.o"})
        self.assertEqual(self.module(b["out"], self.tree, "game"), COLD["game"])
        self.again(work, set())

    def test_an_edit_and_its_revert(self):
        work = self.root / "work"
        base = self.cold(work)
        objects = {k: v for k, v in snapshot(base["out"] / "obj").items() if k.endswith(".o")}
        edit(self.tree / "gpu/asm/e2e_bias.inc", "11", "44")
        edit(self.tree / "host/asm/game.h", "22", "55")
        b = self.again(work, self.shared("host_asm_game.o"))
        self.assertEqual(self.module(b["out"], self.tree, "game"), "1044 1055")
        self.assertEqual(self.module(b["out"], self.tree, "renderer"), "1044 1033")
        self.again(work, set())
        edit(self.tree / "gpu/asm/e2e_bias.inc", "44", "11")
        edit(self.tree / "host/asm/game.h", "55", "22")
        b = self.again(work, set())
        self.assertEqual({k: v for k, v in snapshot(b["out"] / "obj").items() if k.endswith(".o")}, objects,
                         "the objects the revert links from the cache are not the cold build's")
        self.assertEqual(self.module(b["out"], self.tree, "game"), COLD["game"])
        self.assertEqual(self.module(b["out"], self.tree, "renderer"), COLD["renderer"])

    def test_a_stopped_replacement_and_its_revert(self):
        """A build stopped while the assembler writes an edited kernel's object, then the edit reverted: the object it left
        (its first bytes, at the object's own path) is not taken; the revert links the cold build's object from the cache"""
        work = self.root / "work"
        base = self.cold(work)
        objects = {k: v for k, v in snapshot(base["out"] / "obj").items() if k.endswith(".o")}
        part = objects["host_asm_game.o"][:64]
        edit(self.tree / "host/asm/game.h", "22", "55")
        with self.assertRaises(Stopped):
            run_build(self.tree, work, stop=("host_asm_game.o", part))
        self.assertEqual((base["out"] / "obj" / "host_asm_game.o").read_bytes(), part,
                         "the stopped assembler did not leave its first bytes at the object")
        edit(self.tree / "host/asm/game.h", "55", "22")
        b = self.again(work, set())
        self.assertEqual({k: v for k, v in snapshot(b["out"] / "obj").items() if k.endswith(".o")}, objects,
                         "the revert linked what the stopped assembler left, not the cold build's object")
        self.assertEqual(self.module(b["out"], self.tree, "game"), COLD["game"])

    def test_developer_packs(self):
        """Packs on one base, one after another as a developer makes them (cmd_pack's decisions, its work folders)"""
        d = self.root / "packs"
        base_work = d / "work"
        base = self.cold(base_work)
        before = snapshot(base_work)
        folders = packs.pack_folders(str(d))
        lift_files = {os.path.relpath(f, ROOT).replace(os.sep, "/") for f in packs.load_make_game(str(ROOT)).lift_sources()}
        build_files = packs.build_scripts(str(ROOT))
        cases = (   # (the kernel changed, its edit, the route, game alone, what compiles, the values printed)
            (GAME, "E2E_GAME_BIAS]", "E2E_GAME_BIAS + 100]", "game", True, {"host_asm_game.o"},
             {"game": "1011 1122"}),
            (SHARED, "E2E_SHARED_BIAS]", "E2E_SHARED_BIAS + 100]", "game", False, self.shared(),
             {"game": "1111 1022", "renderer": "1111 1033"}),
            (RENDERER, "E2E_VK_BIAS]", "E2E_VK_BIAS + 100]", "renderer", False, {"vk_asm_vk.o"},
             {"renderer": "1011 1133"}))
        for rel, old, new, how, game_only, compiled, printed in cases:
            with self.subTest(kernel=rel):
                edit(self.tree / rel, old, new)
                changed = [rel]
                self.assertEqual(packs.pack_route(packs.route(changed, str(self.tree)), {}), how)
                self.assertFalse(packs.link_inputs_changed(changed, lift_files, build_files))
                self.assertEqual(how == "game" and packs.renderer_untouched(changed, lift_files, {}), game_only)
                work = folders["game_work" if how == "game" else "renderer_work"]
                packs.link_objects(str(base_work), work)
                b = self.again(work, compiled, game=how == "game", renderer=not game_only)
                kinds = [m for m in packs.MODULES if (m[0] == packs.GAME and how == "game") or
                         (m[0] == packs.RENDERER and not game_only)]
                self.assertEqual(sorted(MODULE_NAMES[m[2]] for m in kinds), sorted(printed))
                for _, _, rsp, stamped in kinds:
                    self.assertTrue(packs.module_changed(str(base["out"]), str(b["out"]), rsp, stamped, False),
                                    "%s: the pack's %s is the base's" % (rel, rsp))
                    self.assertEqual(self.module(b["out"], self.tree, MODULE_NAMES[rsp]), printed[MODULE_NAMES[rsp]])
                edit(self.tree / rel, new, old)
        self.assertEqual(snapshot(base_work), before, "a pack wrote into the base's objects or object cache")

    def test_appimage_staging(self):
        """The AppImage's source-copy block (up to the third-party code), and its copy of the renderer's folders, run on the
        tree; a player's build of the staged tree"""
        bash = git_bash()
        if not bash:
            self.skipTest("no bash (on Windows: Git for Windows') for the AppImage's block")
        script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
        start = script.index("# ---- the tools (the sources")
        block = script[start:script.index("cp -a third_party/opus", start)]
        vk_line = [line for line in script.splitlines() if line.startswith("cp -a gpu/vk ")]
        self.assertEqual(len(vk_line), 1, "the renderer's folders (gpu/vk: gpu/vk/asm) are no longer copied in one line")
        # (what else the block copies, as placeholders)
        for folder in ("host", "scripts", "assets", "builder/linux", "gpu/render", "gpu/compat", "gpu/third_party",
                       "third_party/renhdrum/include"):
            (self.tree / folder).mkdir(parents=True, exist_ok=True)
        for f in ("LICENSE", "README.md", "tools.lock", "gpu/render/r.h", "third_party/renhdrum/include/renhdrum.h"):
            (self.tree / f).write_text("placeholder\n", encoding="utf-8")
        staged = self.root / "AppDir" / "usr" / "share" / "longshot"
        staged.mkdir(parents=True)
        env = dict(os.environ, T=staged.as_posix(), VERSION="authored-test")
        r = subprocess.run([bash, "-eu", "-o", "pipefail", "-c", block + vk_line[0] + "\n"], cwd=self.tree, env=env,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        for rel in list(TREE) + ["gpu/asm/lsasm.h"]:
            self.assertEqual((staged / rel).read_bytes(), (self.tree / rel).read_bytes(), "%s is not staged" % rel)
        self.cold(self.root / "player-work", staged)


def main():
    global CXX, CLANG
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default=CXX, help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the build's compiler, clang (default: beside --cxx, else on PATH)")
    args, rest = parser.parse_known_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    CXX, CLANG = args.cxx, asm_kit.find_clang(args.cxx, args.clang)
    if not CLANG:
        raise SystemExit("FAIL: no clang, the build's compiler: give --clang")
    print("clang: %s, C++: %s" % (CLANG, CXX))
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
