"""Execute vk_memory.cpp's admission (memory_admit) and check what it leaves in the page table and the import table.

Under alias isolation (macOS) an admission retires imports that a new plan overlaps. tests/admission_coverage_test.cpp runs the
admission cut out of the source with recorded imports and a recorded page table (the fixture's cap and chunk: no environment
variable, no production switch) and checks that no byte the page table reached before an operation's admission is unreachable
after it (design 5.5: page-table reach keeps memory live), after a merge past 1 GiB, a cohort past the cap and a segment that
retires an import reaching into another segment; that no admission merges imports past the size mirror_make mirrors, and that a
segment keeps a crossing import's bytes in segments no demand needs as leftovers clipped at the cuts (not as those segments);
that a covered view across a domain's edge or across a cut is admitted with the domain (bound, or refused only as a straddle);
that with mirrors on, each new import that takes a retired import's bytes inherits its share of that import's VRAM mirror (the
retired one marked as a trim's parts mark it: trims_settle lets it go), and that with mirrors off nothing is marked; that bg_drain
publishes no background import over bytes a memory retired in the same handoff epoch holds, nor across a domain's cut; and that
off alias isolation bg_drain publishes as before.
"""
import argparse
import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
CASES = ["merge-table", "cohort-table", "merge-mirror", "segment-table", "segment-rest", "domain-edge", "covered-straddle", "mirror-cohort",
         "mirror-segments", "mirror-off", "bg-epoch", "bg-domain", "bg-elsewhere"]


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise ImportError(path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    p.add_argument("--case", action="append", choices=CASES, help="run only these cases (default: all)")
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    alias = module("alias_admission_excerpts", ROOT / "tests/test_alias_admission.py")
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    internal = (a.source / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    types, code, reach, admission = alias.excerpts(memory)
    if not (reach and admission and "struct SegDomain {" in memory):
        p.error("the source has no admission with segmented domains")
    start = internal.index("enum class DemandClass")   # (vk_internal.h's admission interface)
    marker = "void memory_admission_stats(AdmissionStats* out);"
    interface = internal[start:internal.index(marker) + len(marker)]
    fixture = (ROOT / "tests/admission_coverage_test.cpp").read_text(encoding="utf-8")
    fixture = fixture.replace("/* INTERFACE */", interface).replace("/* TYPES */", types).replace("/* ACTUAL */", code)
    # (the largest pool mirror_make gives a VRAM mirror: n > MIRROR_MAX is refused)
    limit = re.search(r"n > \((1ull << \d+)\)", alias.helpers()[0](memory, "bool mirror_make(Pool& pool) {"))
    if not limit:
        p.error("mirror_make's size limit was not found")
    fixture = "#define MIRROR_MAX (" + limit.group(1) + ")\n" + fixture
    # (mirror_make's inheritance, which the fixture models: these very tests in mirror_make; trims_settle itself, cut out)
    block = alias.helpers()[0]
    make = block(memory, "bool mirror_make(Pool& pool) {")
    for test in ("if (!r.inherit_pending || r.mstate != Pool::MIRROR_ON || !r.mirror || r.hi <= p->lo || r.lo >= p->hi) continue;",
                 "if (!r.trimmed) r.inherit_pending = false;"):
        if test not in make:
            p.error("mirror_make's inheritance changed: update admission_coverage_test.cpp's mirror_made (" + test + ")")
    fixture = fixture.replace("/* SETTLE */", alias.helpers()[1](block(memory, "void trims_settle() {"), False, False))
    failed = []
    with tempfile.TemporaryDirectory(prefix="admission-coverage-") as temp:
        cpp = Path(temp) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for arch in a.arch or [None]:
            exe = Path(temp) / ("fixture-" + (arch or "native"))
            command = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                       "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-pthread", "-I" + str(a.headers),
                       "-I" + str(ROOT), str(cpp), "-o", str(exe)]
            if sys.platform == "darwin":
                command += ["-mmacosx-version-min=14.4"] + (["-arch", arch] if arch else [])
            print("COMPILE:", " ".join(command), flush=True)
            subprocess.run(command, check=True)
            for case in a.case or CASES:
                run = (["arch", "-" + arch] if arch else []) + [str(exe), case]
                print("RUN:", " ".join(run), flush=True)
                if subprocess.run(run, timeout=120).returncode:
                    failed.append((arch or "native") + " " + case)
    if failed:
        print("FAILED:", ", ".join(failed), flush=True)
        sys.exit(1)
    print("PASS: every byte the page table reached stays reached through each admission, on", ", ".join(a.arch or ["native"]),
          flush=True)


if __name__ == "__main__":
    main()
