"""A texture or sampler registration is copied only from the guest window or the render arena.

host/rx_backend.c keeps the registrations the game makes before the window's thread starts the renderer and hands them
over as pointers to its own copies, which it keeps in the render arena (gpu/render/render_arena.h); every other
registration points into the guest window. gpu/vk/vk_bank.cpp's descriptor_ok accepts those two places only (the renderer
process plan's section 9, row 8): it used to accept any committed readable memory, the host's heap included, which a
renderer in its own process cannot read and a hijacked game could aim it at. (Before that it asked the host whether the
pointer was a GPU address, and a heap copy between 16 MB and 512 GB was read from guest memory: issue 1117.)

Runs descriptor_ok, cut from the source, with the guest window's real bounds and an arena mapped at its real address.
Linux."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

CASES = ["guest", "arena", "heap", "nothing-there"]


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def define(source, name):
    """The literal a header gives a name (HOS_SPACE_END has a second, web-only definition that is a variable)"""
    found = re.findall(r"^#define %s (\(?[0-9][0-9A-Za-z<> ]*\)?)" % name, source, re.M)
    assert len(found) == 1, (name, found)
    return "#define %s %s" % (name, found[0])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    read = lambda path: (a.source / path).read_text(encoding="utf-8")
    bank, native, hos, llvm = (read(path) for path in ["gpu/vk/vk_bank.cpp", "host/nvn_native.c", "host/hos.h",
                                                        "builder/crates/llvm/src/lib.rs"])
    # (where guest address 0 is: the lift ABI's fixed choice, builder/rt/a64_config.h)
    config = read("builder/rt/a64_config.h")
    base = re.findall(r"^#define A64_HOST_BASE (0x[0-9a-fA-F]+)ULL", config, re.M)
    assert len(base) == 1, base
    constants = "\n".join([define(hos, "HOS_SYSTEM_BASE"), define(hos, "HOS_SPACE_END"), define(hos, "HOS_GUEST_SPACE"),
                           "#define A64_HOST_BASE %sULL" % base[0]])
    # (the registrations' entries all go through descriptor_ok: one that copied from its pointer unchecked would not)
    replay = read("gpu/vk/vk_replay.cpp")
    for source, marker in [(bank, "void register_texture(int id"), (bank, "void register_sampler(int id"),
                           (replay, "void register_texture_queued(int id"), (replay, "void register_sampler_queued(int id")]:
        assert "descriptor_ok(" in block(source, marker), marker
    fixture = (ROOT / "tests/registration_host_copies_test.cpp").read_text(encoding="utf-8")
    for marker, text in [("/* CONSTANTS */", constants),
                         # (with the trust of a batch's copies it reads: the renderer's own process, mkwvk_trust_copies)
                         ("/* DESCRIPTOR_OK */", bank[bank.index("static thread_local const uint8_t* trusted_lo"):
                                                      bank.index("const void* descriptor_ok(")] +
                          block(bank, "const void* descriptor_ok(const void* p, size_t n) {"))]:
        assert fixture.count(marker) == 1, marker
        fixture = fixture.replace(marker, text)
    with tempfile.TemporaryDirectory(prefix="registration-host-copies-") as temp:
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(a.source / "gpu/render"), str(cpp),
                        "-o", str(exe)], check=True)
        for case in CASES:
            subprocess.run([str(exe), case], check=True, timeout=20)
    print(f"{len(CASES)} registration pointer cases passed")


if __name__ == "__main__":
    main()
