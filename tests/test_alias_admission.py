"""Execute vk_memory.cpp's admission (memory_admit) with a game-free model of the GPU and the page table.

Two host imports of the same bytes read stale data within one submission on MoltenVK. tests/alias_admission_test.cpp records
imports as ranges and checks, at every import, that no live memory over the same bytes was reached by work in the current handoff
epoch: a straddling binding grows its import only after a handoff (the old one kept alive), a covered range needs neither import
nor handoff, two operations whose ranges' union passes the device's cap get a cohort each with a handoff between, a binding path
no resolver admitted is held back as a debt the next admission settles, and off alias isolation nothing changes. Against a source
without admission the same operations run through the binding paths alone (the base's own growth and merge escape).
"""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
CASES = ["growth", "covered", "cohort"]   # (and, where the source has admission: "guard", "elsewhere")


def helpers():
    spec = importlib.util.spec_from_file_location("darwin_admission_helpers", ROOT / "tests/test_vk_darwin_admission.py")
    if spec is None or spec.loader is None:
        raise ImportError("the source excerpt helpers are unavailable")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.block, module.select


def between(text, start_marker, end_block_marker, block):
    start = text.index(start_marker)
    end_block = block(text, end_block_marker)
    return text[start:text.index(end_block) + len(end_block)]


def excerpts(memory):
    block, select = helpers()
    reach = "std::map<uint64_t, Pool>::iterator imported_add(" in memory
    admission = "Admit memory_admit(" in memory
    types = "\n".join(block(memory, m) + ";" for m in ("struct Pool {", "struct GuestPool {", "struct DeadImport {"))
    code = ""
    if reach:
        start = memory.index("import_reach::Reach live_reach;")
        code += memory[start:memory.index(";", start) + 1] + "\n"
        code += block(memory, "std::map<uint64_t, Pool>::iterator imported_add(") + "\n"
        code += block(memory, "std::map<uint64_t, Pool>::node_type imported_take(") + "\n"
    if admission:
        start = memory.index("bool alias_isolation = false;")
        code += memory[start:memory.index("\n", memory.index("bool admitting = false;"))] + "\n"
    for marker in ("void retire_pool(std::map<uint64_t, Pool>::iterator it) {", "void bg_drain(", "void span_game_pools(",
                   "Pool* pool_of("):
        code += block(memory, marker) + "\n"
    lookup = "Pool* pool_lookup(uint64_t guest, uint64_t size) {"
    if admission:
        code += between(memory, "// ---- (longshot) Admission's state", lookup, block) + "\n"
        region = between(memory, "// ---- (longshot) Admission: an operation's guest buffers", "void memory_admission_stats(", block)
        # (its namespace braces dropped: the fixture's excerpts share one scope, as the source's anonymous namespace is one)
        code += region.replace("namespace {\n", "", 1).replace("} // namespace\n", "", 1) + "\n"
    else:
        code += block(memory, lookup) + "\n"
    return select(types, False, False), select(code, False, False), reach, admission


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    types, code, reach, admission = excerpts(memory)
    fixture = (ROOT / "tests/alias_admission_test.cpp").read_text(encoding="utf-8")
    fixture = fixture.replace("/* TYPES */", types).replace("/* ACTUAL */", code)
    failed = []
    with tempfile.TemporaryDirectory(prefix="alias-admission-") as temp:
        cpp = Path(temp) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for arch in a.arch or [None]:
            exe = Path(temp) / ("fixture-" + (arch or "native"))
            command = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                       "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-pthread",
                       "-DHAVE_REACH=" + str(int(reach)), "-DHAVE_ADMISSION=" + str(int(admission)),
                       "-I" + str(a.headers), "-I" + str(ROOT), str(cpp), "-o", str(exe)]
            if sys.platform == "darwin":
                command += ["-mmacosx-version-min=14.4"] + (["-arch", arch] if arch else [])
            print("COMPILE:", " ".join(command), flush=True)
            subprocess.run(command, check=True)
            for case in CASES + (["guard", "elsewhere"] if admission else []):
                run = (["arch", "-" + arch] if arch else []) + [str(exe), case]
                print("RUN:", " ".join(run), flush=True)
                if subprocess.run(run, timeout=60).returncode:
                    failed.append((arch or "native") + " " + case)
    if failed:
        print("FAILED:", ", ".join(failed), flush=True)
        sys.exit(1)
    print("PASS: one memory per guest byte in every handoff epoch, on", ", ".join(a.arch or ["native"]), flush=True)


if __name__ == "__main__":
    main()
