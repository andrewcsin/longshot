"""A build's clean-up must not change an object's key: a player's update reuses the renderer's and host's objects.

The object store keeps each back-end and host object under the key its depfile makes (nx2/build.py rekey_depfiles). A player's
build ends with make_game.py keep_translation, which lets the build folder go, depfiles and all. The headers the file read stay
beside the object (build.py DEPS_STAMP), so the next update plans the key the store holds instead of the whole folders' blob. An
update that plans the blob finds no object at all ("object store: 0 objects from it") and compiles every one of them again.

Authored work folder, headers and objects: no compiler, no game. Run with: python -I -B tests/test_object_reuse_cleanup.py

A second check holds a two-root depfile's digest to main's sorted absolute-path order (a host file that reads a gpu/ header,
as host/display.c does), so the roots' order cannot move the key of an object a build keyed before the lists existed.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import sys
import tempfile
from unittest import mock
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILD_SOURCE = Path(os.environ.get("LONGSHOT_BUILD_TEST_SOURCE", ROOT / "nx2" / "build.py"))
GAME_SOURCE = Path(os.environ.get("LONGSHOT_CLEANUP_TEST_SOURCE", ROOT / "nx2" / "make_game.py"))
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]


def load(name, source):
    spec = importlib.util.spec_from_file_location(name, source)
    module = importlib.util.module_from_spec(spec)
    return spec, module


_spec, build = load("reuse_build", BUILD_SOURCE)
with mock.patch.dict(os.environ, {"RX_MARCH": "x86-64-v3"}):   # (no clang probe while importing)
    _spec.loader.exec_module(build)
_spec, make_game = load("reuse_make_game", GAME_SOURCE)
_spec.loader.exec_module(make_game)

LIFT = "0123456789abcdef" * 4   # (the lift key the authored work folder was built with)
BLOB = b"every header under the folders"
FLAGS = ["-O2", "-mcx16", "-mllvm", "-rotation-max-header-size=0"]


def main_renderer_deps(blob, roots, obj):
    """renderer_deps as main hashed a depfile before this change (a2dc5385:nx2/build.py:544-566): the headers under roots,
    each read as it is now, hashed in sorted absolute-path order. The reference the new digest must reproduce, encoded from
    main's rule rather than a constant, so it follows an edited header and another builder folder too"""
    try:
        with open(build.depfile_of(obj), encoding="utf-8", errors="replace") as f:
            paths = build.depfile_paths(f.read())
    except OSError:
        return blob
    tops = [os.path.normcase(os.path.abspath(r)) + os.sep for r in roots]
    picked = sorted({os.path.normcase(os.path.abspath(p)) for p in paths if p.endswith(build.HEADER_EXTS)
                     and os.path.normcase(os.path.abspath(p)).startswith(tuple(tops))})
    if not picked:
        return blob
    h = hashlib.sha1(b"depfile 1\0", usedforsecurity=False)
    for path in picked:
        with open(path, "rb") as f:
            h.update(os.path.basename(path).encode() + hashlib.sha1(f.read(), usedforsecurity=False).digest())
    return build.DEPFILE_DEPS + h.hexdigest().encode()


class WorkFolder:
    """<tmp>/work/sa with a lift's gen, and an object whose source read two headers, one under each root"""

    def __init__(self, base, name="builder"):
        self.root = Path(base) / name
        self.src_root = self.root / "src"
        self.vk = self.src_root / "gpu" / "vk"
        self.render = self.src_root / "gpu" / "render"
        self.work = Path(base) / "work"
        self.obj_dir = self.work / "sa" / "build" / "obj"
        self.gen = self.work / "sa" / "gen"
        self.header = self.vk / "vk_api.h"
        self.other = self.render / "rx.h"
        self.src = self.vk / "vk_reuse.cpp"
        self.obj = self.obj_dir / "vk_reuse.o"
        for folder in (self.vk, self.render, self.obj_dir, self.gen, self.work / "sa" / "image"):
            folder.mkdir(parents=True, exist_ok=True)
        self.header.write_text("/* authored header: one switch */\n#define RX_ONE 1\n", encoding="utf-8")
        self.other.write_text("/* authored header: the drawing */\nint rx_draw(void);\n", encoding="utf-8")
        self.src.write_text("/* authored stand-in for a back-end file */\nint rx_reuse(void) { return RX_ONE; }\n", encoding="utf-8")
        self.obj.write_bytes(b"\x7fELF authored object")
        (self.work / "sa" / "image" / "image.bin").write_bytes(b"authored image")
        (self.gen / "a64_table.c").write_text("/* authored runtime table */\n", encoding="utf-8")
        (self.gen / "code_000.c").write_text("/* authored lifted chunk */\n", encoding="utf-8")
        self.roots = (self.vk, self.render)
        self.depfile = Path(build.depfile_of(str(self.obj)))
        self.depfile.write_text("%s: %s %s %s\n" % (self.obj, self.src, self.header, self.other), encoding="utf-8")

    def key(self, blob=BLOB):
        """The key the plan gives the object: build.py main's loop and rekey_depfiles both make it this way (a build of its
        own, so each header is read again, as the next update reads it)"""
        build._HEADER_DIGESTS.clear()
        deps = build.renderer_deps(blob, self.roots, str(self.obj))
        return build.object_key(str(self.src), FLAGS, deps)

    def rekey(self):
        """After a compile: rekey_depfiles keys the object by its depfile and writes what it read beside it. The key it
        stamps is the one cache_put gives the store"""
        stamp = Path(str(self.obj) + ".sha1")
        stamp.write_text(build.DEPFILE_PENDING)
        build.DEPFILE_JOBS[str(self.obj)] = (BLOB, self.roots, b"")
        build.PLANNED.clear()
        try:
            build.rekey_depfiles([("clang", str(self.src), str(self.obj), FLAGS, build.DEPFILE_PENDING)])
        finally:
            build.DEPFILE_JOBS.clear()
            build.PLANNED.clear()
        return stamp.read_text()

    def clean_up(self):
        """make_game's clean-up after a player's build: the lift key, its list, and the check both are read by"""
        gen_print = make_game.gen_print(str(self.gen))
        (self.gen / make_game.LIFT_KEY).write_text(LIFT + "\n" + gen_print + "\n", encoding="utf-8")
        (self.gen / make_game.KEPT_LIST).write_text("# lift %s %d\ncode_000.c 0\n" % (LIFT, make_game.KEPT_SCHEME),
                                                    encoding="utf-8")
        kept = make_game.keep_translation(str(self.work), LIFT)
        if kept is None:
            raise AssertionError("the authored work folder was not kept: the check would pass for the wrong reason")
        return kept


class TwoRootDepfileDigest(unittest.TestCase):
    """A host file that reads headers under host/ and gpu/ (host/display.c:21,23,27). Main sorted absolute paths, so
    gpu/... hashed before host/...; the new list names the roots (HOST, gen, rt64, GPU), the other way round. The digest
    must stay main's, and the roots' order must not leak into it"""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="longshot-two-root-")
        self.addCleanup(self.temporary.cleanup)
        checkout = Path(self.temporary.name) / "checkout"
        self.host = checkout / "host"
        self.gpu = checkout / "gpu"
        self.vk = self.gpu / "vk"
        self.gen = Path(self.temporary.name) / "work" / "gen"
        self.rt64 = checkout / "third_party" / "rt64"
        for folder in (self.host, self.vk, self.gen, self.rt64):
            folder.mkdir(parents=True, exist_ok=True)
        self.host_header = self.host / "display.h"
        self.gpu_header = self.vk / "vk_api.h"
        self.host_header.write_text("/* authored host header */\n#define HOST_ONE 1\n", encoding="utf-8")
        self.gpu_header.write_text("/* authored gpu header */\n#define GPU_ONE 1\n", encoding="utf-8")
        self.src = self.host / "display.c"
        self.src.write_text('#include "../gpu/vk/vk_api.h"\nint host_one(void) { return HOST_ONE + GPU_ONE; }\n',
                            encoding="utf-8")
        self.obj = Path(self.temporary.name) / "work" / "sa" / "build" / "obj" / "host_display.o"
        self.obj.parent.mkdir(parents=True, exist_ok=True)
        self.obj.write_bytes(b"\x7fELF authored host object")
        self.roots = (self.host, self.gen, self.rt64, self.gpu)   # host_roots' first four (nx2/build.py:1983)
        self.depfile = Path(build.depfile_of(str(self.obj)))
        self.depfile.write_text("%s: %s %s %s\n" % (self.obj, self.src, self.host_header, self.gpu_header),
                                encoding="utf-8")

    def deps(self, roots=None):
        """The digest the plan gets from the depfile, as a fresh build reads it"""
        build._HEADER_DIGESTS.clear()
        return build.renderer_deps(BLOB, self.roots if roots is None else roots, str(self.obj))

    def test_the_digest_is_the_one_main_hashed(self):
        """Main's rule is main_renderer_deps: sorted absolute paths, so gpu/vk/vk_api.h comes before host/display.h even
        though the roots name host first. The list route must reproduce those bytes for the same content"""
        self.assertEqual(main_renderer_deps(BLOB, self.roots, str(self.obj)), self.deps(),
                         "a two-root depfile's digest moved: gpu headers now hash after host headers")

    def test_the_roots_order_cannot_leak_into_the_digest(self):
        """The leak was deps_digest's (root, path) order. The same headers and roots, listed the other way round, must give
        main's digest; so must the depfile's prerequisites in another order"""
        self.assertEqual(self.deps(), self.deps((self.gpu, self.rt64, self.gen, self.host)),
                         "the roots' order leaked into the digest: the (root, path) order is back")
        self.depfile.write_text("%s: %s %s %s\n" % (self.obj, self.src, self.gpu_header, self.host_header),
                                encoding="utf-8")
        self.assertEqual(main_renderer_deps(BLOB, self.roots, str(self.obj)), self.deps(),
                         "the depfile's prerequisite order leaked into the digest")

    def test_an_unchanged_depfile_is_not_stale_for_the_plan(self):
        """A build with main's digest stamped this object. The next plan of the same, unchanged depfile must ask for that
        key and link the object, not compile it again"""
        key = build.object_key(str(self.src), FLAGS, main_renderer_deps(BLOB, self.roots, str(self.obj)))
        Path(str(self.obj) + ".sha1").write_text(key, encoding="utf-8")
        work, keys = build.plan_jobs([("clang", str(self.src), str(self.obj), FLAGS, self.deps())])
        self.assertEqual([], work, "an unchanged depfile was stale: the object keyed by main's digest was compiled again")
        self.assertEqual(key, keys[(str(self.src), str(self.obj))], "the plan asks for a key the last build did not stamp")


class ReuseAfterCleanup(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="longshot-reuse-")
        self.addCleanup(self.temporary.cleanup)
        self.addCleanup(getattr(make_game, "release_work", lambda: None))
        self.folder = WorkFolder(self.temporary.name)

    def test_the_two_files_name_the_same_stamp(self):
        """build.py writes it, make_game.py keeps it through the clean-up: one name, as the kept list's"""
        self.assertEqual(build.DEPS_STAMP, make_game.DEPS_STAMP)

    def test_the_store_key_is_what_a_later_plan_asks_for(self):
        """rekey_depfiles caches the object by the key a fresh plan makes (the depfile's headers), which is the premise of the
        store: another work folder's object of the same key is the one this build would compile"""
        stored = self.folder.rekey()
        self.assertEqual(stored, self.folder.key())

    def test_the_cleanup_keeps_the_key_the_store_holds(self):
        """The bug: keep_translation let the depfiles go, so the next update named every back-end and host object by the whole
        folders' blob, a key the store does not hold, and compiled them all again ("0 objects from it", 561 files)"""
        stored = self.folder.rekey()
        self.folder.clean_up()
        self.assertEqual(stored, self.folder.key(),
                         "the clean-up changed an object's key: an update asks the store for one it does not hold")

    def test_the_cleanup_takes_the_depfile_and_leaves_the_headers_list(self):
        self.folder.rekey()
        self.folder.clean_up()
        self.assertFalse(os.path.exists(self.folder.depfile), "the depfile was kept: the check is not the player's clean-up")
        self.assertFalse(os.path.exists(self.folder.obj), "the object was kept: the check is not the player's clean-up")
        self.assertTrue(os.path.exists(build.deps_stamp_of(str(self.folder.obj))),
                        "the clean-up took the list of headers the object read")

    def test_the_key_is_the_same_from_another_builder_folder(self):
        """An update runs from a new AppImage mount or another tools folder: the depfile's paths are the old builder's, and the
        headers' places below the roots are what must name them"""
        stored = self.folder.rekey()
        self.folder.clean_up()
        next_mount = WorkFolder(self.temporary.name, name="next-mount")
        with open(build.deps_stamp_of(str(self.folder.obj)), encoding="utf-8") as f:
            Path(build.deps_stamp_of(str(next_mount.obj))).write_text(f.read(), encoding="utf-8")
        next_mount.depfile.unlink()   # (the clean-up took it: another builder folder's paths are not the depfile's)
        self.assertEqual(stored, next_mount.key(), "another builder folder's paths gave another key")

    def test_a_changed_header_changes_the_key(self):
        """What the list holds names the headers, which are read as they are now: an edited header compiles the file again"""
        stored = self.folder.rekey()
        self.folder.clean_up()
        self.folder.header.write_text("/* authored header: the switch, changed */\n#define RX_ONE 2\n", encoding="utf-8")
        self.assertNotEqual(stored, self.folder.key(), "an edited header kept the object built from the old one")
        self.folder.header.write_text("/* authored header: one switch */\n#define RX_ONE 1\n", encoding="utf-8")
        self.folder.other.write_text("/* authored header: the drawing, changed */\nint rx_draw2(void);\n", encoding="utf-8")
        self.assertNotEqual(stored, self.folder.key(), "an edited header of the other root kept the key")

    def test_every_root_place_is_the_header_that_is_read(self):
        """Two headers of one name in different roots are two headers: the list names the root and the place, not the name"""
        self.folder.rekey()
        self.folder.clean_up()
        stored = self.folder.key()
        (self.folder.render / "vk_api.h").write_text("/* another vk_api.h, in gpu/render */\n", encoding="utf-8")
        self.assertEqual(stored, self.folder.key(), "a header of another folder that is not read changed the key")

    def test_an_object_taken_from_the_store_keeps_its_list(self):
        """A build that links an object from the store compiles nothing, so it writes no depfile: the list stays, and the key
        with it, or every later update would fall back to the blob"""
        stored = self.folder.rekey()
        self.folder.clean_up()
        self.folder.obj.write_bytes(b"\x7fELF authored object, linked back from the store")
        self.assertEqual(stored, self.folder.rekey())
        self.assertTrue(os.path.exists(build.deps_stamp_of(str(self.folder.obj))),
                        "an object from the store lost the list of headers it was planned by")

    def test_no_depfile_and_no_list_is_the_blob(self):
        """A work folder that never built the file (no depfile, no list) keeps the whole folders' blob, as before"""
        self.folder.depfile.unlink()
        self.assertEqual(BLOB, build.renderer_deps(BLOB, self.folder.roots, str(self.folder.obj)))

    def test_a_header_gone_since_changes_the_key(self):
        """A listed header that is no longer there must not be taken for the one that was"""
        stored = self.folder.rekey()
        self.folder.clean_up()
        self.folder.other.unlink()
        self.assertNotEqual(stored, self.folder.key(), "a header deleted kept the key of an object built while it was there")


if __name__ == "__main__":
    unittest.main()
