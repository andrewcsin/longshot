"""Field of view in Rust against the C it replaced (tests/fixtures/oot_fov.c), case for case, without a game.

The C site (game/oot_sites.c's camera.lens) still calls hos_oot_fov, which game/crates/oot/src/fov.rs exports over the Field
of view system mod's logic, oot::sysmods::fov::lens (game/crates/oot/src/sysmods/fov.rs, its numbers in
game/crates/oot/src/layout/sysmods.rs), with the Insert menu row's percentage. tests/oot_fov_parity.c is linked with the
fixture (renamed c_hos_oot_fov) and a static library of the oot crate alone (a workspace of its own made here: guest,
host-sys, game-sites and oot copied, and a staticlib crate over oot built with the game's profile; the game's
liblongshot_rs.a holds every game crate and the mod API, whose host calls a test program cannot give), linked with
--gc-sections so the host calls the path never reaches are left out. It runs both over the same made-up guest memory on
every case: each percentage from 49 to 151 and some no row has, angles of 0, pi, NaN, the infinities and the extremes,
and each way the camera can be refused (a null camera, no views, the wrong vtable, another camera than the main one,
CameraMgr with no camera or none, each of its pointers null, an event running) or applied with no EventMgr. V0's two
halves and guest memory must be the same after each, and the Rust may ask for nothing outside the made-up memory.

Then the check must fail where the Rust is wrong: five changes planted in a copy of the Rust (its clamp's upper bound,
the event check left out, a percentage no row has taken as it is, no EventMgr taken as an event, EventMgr's slot holding
null taken as an event), each built and run in a workspace of its own, must each give a mismatch. (#2411's third plant,
the 100 % shortcut, is no longer seen: lens returns at 100 % before it writes, and again after, so taking one of the two
away changes nothing. Its fifth, a null first camera followed, cannot be planted: the guest crate's reads refuse a null
page, so a null followed is a refusal, as the C's check of it is.) And the Rust's option id is game/options.h's.

python -I -B tests/test_oot_fov_rust.py [--cc gcc] [--cargo cargo]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}", "--cargo", "{cargo}"]
RUN_ALL_SKIP = {"windows": "the parity program's guest memory is laid out for Linux; the Rust is the same on both"}

ROOT = Path(__file__).resolve().parents[1]
OOT_SRC = Path("game") / "crates" / "oot" / "src"
# (the crates the library is made of, and the files game-sites' build.rs reads)
CRATES = ("guest", "host-sys", "game-sites", "oot")
GAME_FILES = (Path("game") / "sites.def", Path("game") / "sites" / "sites.toml")
CONFIG_H = """/* test_oot_fov_rust.py: the lift's choices for the fixture (a64.h): guest memory at fake_base, no page marks */
#ifndef A64_CONFIG_H
#define A64_CONFIG_H
#include <stdint.h>
extern uint8_t *fake_base;
#define A64_HOST_BASE ((uintptr_t)fake_base)
#define A64_DIRTY_PAGES 0x100ULL
#define A64_WRITE_TRACK 1
#define A64_MARK_BITMAP 0
#define A64_POLLING 1
#define A64_NO_MARKS 1
#endif
"""
FIXTURE_H = """/* test_oot_fov_rust.py: what the fixture had of game_host.h */
#pragma once
#include "a64.h"
int rx_option(int id, int otherwise);
#include "options.h"
"""
# (each: the file under game/crates/oot/src, what to change in it, what it is)
PLANTED = (
    # (a bound that is another f32: 2.443_460_9 would round to the same one)
    ("layout/sysmods.rs", "pub const ANGLE_MAX: f32 = 2.443_461;", "pub const ANGLE_MAX: f32 = 2.44;",
     "the clamp's upper bound"),
    ("sysmods/fov.rs", "    !super::event_running()\n", "    true\n", "the event check"),
    ("sysmods/fov.rs", "if layout::PERCENT_RANGE.contains(&row) { row } else { 100 }", "row", "the row's range"),
    ("sysmods/mod.rs", "mem::read_ptr(layout::EVENT_MGR_HOLDER, 0) else { return false };",
     "mem::read_ptr(layout::EVENT_MGR_HOLDER, 0) else { return true };", "no EventMgr taken as an event"),
    ("sysmods/mod.rs", "let Some(events) = mem::read_ptr(holder, 0) else { return false };",
     "let Some(events) = mem::read_ptr(holder, 0) else { return true };", "EventMgr's slot holding null taken as an event"),
)
STATICLIB_TOML = """[package]
name = "fov-parity"
version.workspace = true
edition.workspace = true
license.workspace = true
rust-version.workspace = true
publish = false

[lib]
name = "fov_parity"
crate-type = ["staticlib"]
test = false
doctest = false

[dependencies]
oot.workspace = true
"""
STATICLIB_RS = """//! tests/test_oot_fov_rust.py's library: the oot crate (hos_oot_fov and what it reaches) as one staticlib.
pub use oot;
"""


def fail(what):
    raise SystemExit("FAIL: " + what)


def cargo_build(cargo, workspace, target_dir):
    """libfov_parity.a of the workspace, built with the game's profile"""
    r = subprocess.run([cargo, "build", "--quiet", "--offline", "--profile", "game", "-p", "fov-parity",
                        "--manifest-path", str(workspace / "Cargo.toml")],
                       env=dict(os.environ, CARGO_TARGET_DIR=str(target_dir)), capture_output=True, text=True)
    if r.returncode:
        fail("cargo build -p fov-parity failed:\n" + r.stderr[-4000:])
    lib = target_dir / "game" / "libfov_parity.a"
    if not lib.is_file():
        fail("no %s after the build" % lib)
    return lib


def parity(cc, lib, tmp):
    """The program's output and status, the fixture against the library lib"""
    inc = tmp / "include"
    inc.mkdir(exist_ok=True)
    (inc / "a64_config.h").write_text(CONFIG_H, encoding="utf-8")
    (inc / "oot_fov_fixture.h").write_text(FIXTURE_H, encoding="utf-8")
    exe, fixture = tmp / "parity", tmp / "fixture.o"
    flags = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-strict-aliasing",
             "-I", str(inc), "-I", str(ROOT / "builder" / "rt"), "-I", str(ROOT / "game")]
    # (the fixture alone renamed: c_hos_oot_fov beside the Rust's hos_oot_fov)
    for cmd in (flags + ["-c", "-Dhos_oot_fov=c_hos_oot_fov", str(ROOT / "tests" / "fixtures" / "oot_fov.c"), "-o", str(fixture)],
                flags + [str(ROOT / "tests" / "oot_fov_parity.c"), str(fixture), str(lib), "-Wl,--gc-sections",
                         "-lpthread", "-ldl", "-lm", "-o", str(exe)]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            fail("the parity program does not build:\n" + r.stderr[-4000:])
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    return run.returncode, run.stdout


def workspace(at, planted=None):
    """A workspace of the oot crate alone at `at` (its crates and game-sites' tables copied, a Cargo.toml of its own and
    the staticlib crate over oot), with planted = (file under oot/src, old, new) changed in the copy"""
    shutil.rmtree(at, ignore_errors=True)
    for name in CRATES:
        part = Path("game") / "crates" / name
        shutil.copytree(ROOT / part, at / part, ignore=shutil.ignore_patterns("target", "prebuilt"))
    for part in GAME_FILES:
        (at / part).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / part, at / part)
    if (ROOT / "Cargo.lock").is_file():
        shutil.copy2(ROOT / "Cargo.lock", at / "Cargo.lock")
    root_toml = (ROOT / "Cargo.toml").read_text(encoding="utf-8")
    keep = []
    for head in ("[workspace.package]", "[workspace.lints.rust]", "[workspace.lints.clippy]", "[profile.release]",
                 "[profile.game]"):
        m = re.search(re.escape(head) + r"\n(.*?)(?=\n\[|\Z)", root_toml, re.S)
        if not m:
            fail("Cargo.toml has no %s for the test's workspace" % head)
        keep.append(head + "\n" + m.group(1).strip() + "\n")
    deps = "".join('%s = { path = "game/crates/%s" }\n' % (name, name) for name in CRATES)
    for name in ("thiserror", "toml"):
        m = re.search(r"^%s = .*$" % name, root_toml, re.M)
        if not m:
            fail("Cargo.toml's workspace has no %s for the test's workspace" % name)
        deps += m.group(0) + "\n"
    members = ", ".join('"game/crates/%s"' % name for name in CRATES)
    (at / "Cargo.toml").write_text('[workspace]\nresolver = "3"\nmembers = [%s, "fov-parity"]\n\n[workspace.dependencies]\n'
                                   '%s\n%s' % (members, deps, "\n".join(keep)), encoding="utf-8")
    (at / "fov-parity" / "src").mkdir(parents=True)
    (at / "fov-parity" / "Cargo.toml").write_text(STATICLIB_TOML, encoding="utf-8")
    (at / "fov-parity" / "src" / "lib.rs").write_text(STATICLIB_RS, encoding="utf-8")
    if planted:
        rel, old, new = planted
        path = at / OOT_SRC / rel
        text = path.read_text(encoding="utf-8")
        if text.count(old) != 1:
            fail("%s does not hold %r once: the planted change no longer fits it" % (OOT_SRC / rel, old))
        path.write_text(text.replace(old, new), encoding="utf-8")
    return at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--cargo", default="cargo")
    a = p.parse_args()

    options_h = (ROOT / "game" / "options.h").read_text(encoding="utf-8")
    rust_ids = (ROOT / "game" / "crates" / "oot" / "src" / "options.rs").read_text(encoding="utf-8")
    want = re.search(r"HOS_OPT_FOV = (\d+)", options_h)
    have = re.search(r"pub const FOV: i32 = (\d+);", rust_ids)
    if not want or not have or want.group(1) != have.group(1):
        fail("the Rust's FOV option id (game/crates/oot/src/options.rs) is not game/options.h's HOS_OPT_FOV")
    print("PASS: the Rust's option id is game/options.h's (%s)" % want.group(1))

    with tempfile.TemporaryDirectory(prefix="oot-fov-rust-") as t:
        tmp = Path(t)
        # (the tree's own Rust, its target folder in cargo's of the tree: built once, then quick)
        ws = workspace(tmp / "tree")
        lib = cargo_build(a.cargo, ws, ROOT / "target" / "oot-fov-parity")
        status, out = parity(a.cc, lib, tmp)
        if status:
            fail("the Rust and the C differ:\n" + out)
        print("PASS: the Rust does what the C did: " + out.strip().splitlines()[-1])
        for rel, old, new, what in PLANTED:
            ws = workspace(tmp / "planted", (rel, old, new))
            planted_lib = cargo_build(a.cargo, ws, tmp / "planted-target")
            status, out = parity(a.cc, planted_lib, tmp)
            if status == 0:
                fail("a change of %s planted in the Rust is not seen: %s" % (what, out.strip().splitlines()[-1]))
            print("PASS: a change of %s planted in the Rust is seen (%s)" % (what, out.strip().splitlines()[-1]))


if __name__ == "__main__":
    main()
