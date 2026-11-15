"""Execute vk_memory.cpp's segmented domains (SegMem) with a game-free model of the GPU and the page table.

A connected guest span one operation needs that is larger than the device takes as one import (MoltenVK 1.4.2 on an M4 Max:
41,747,087,360 bytes) is imported as disjoint, adjacent segments, each one memory of at most the cap, cut where
gpu/vk/span_segments.h's planner puts them (tests/test_span_segments.py checks that planner against brute force).
tests/segmented_domains_test.cpp runs the admission (memory_admit) cut out of the source with recorded imports, the real cap
and injected small ones (the fixture's max_import_size and align: no environment variable, no production switch), and checks:
the segments are the planner's cuts, each one import at most the cap, the page table points every segment's pages at its own
memory, a view across a cut is never one memory (refused, not owed, counted) and gpu_span_bind gives its pieces, the priced
extra segment, growth and a moved cut after a handoff with the old segments kept until their work is done, the segment set
frozen while a parallel replay's workers run, a domain the planner refuses reported, and nothing of it off alias isolation.
And the consumer contract the segmented consumer lanes code against (C0, docs/segmented-binding.md): gpu_span_any() is 0 before
any domain, 1 after the segments, 2 with two disjoint domains and 1 again once one operation merges them, and 0 after the domain
table is emptied and committed (production keeps a domain for the run; that is the fixture's retirement); gpu_span gives the same
pieces as gpu_span_bind through gpu_buffer, never gpu_buffer_bind (no written marks, no mirror), all or none; every piece carries
its buffer's device address (the import's, or the mirror's when the binding is the mirror; 0 with bufferDeviceAddress off) while
the fixture's gpu_buffer_bind returns none, as the real one does; a segment imported again with its cut kept leaves cut_gen as it
was but changes SpanLayout::bind_stamp, the key a remembered piece buffer also needs; and through a virtual pool's address (1 TB
and up) every piece's guest is the translated guest address, in the one-piece path too.
Against a source without SegMem (the planner without it, or the archived base) the same operation fails: the 32 GiB gather is
not bound, or two live memories hold the same bytes. Against one without the C0 contract (bacb7c59) the pieces carry no
address, the one-piece path's guest is the virtual address, and the contract's cases fail.
"""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
CASES = ["segments"]   # (and, where the source has them: the SegMem cases; "elsewhere" where it has admission)
SEG_CASES = ["extra", "small", "grow-kept", "growth", "moved", "frozen", "refused"]
CONTRACT_CASES = ["any", "span", "address", "restamp", "virtual"]   # (run wherever the source has SegMem; they fail without C0)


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
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    alias = module("alias_admission_excerpts", ROOT / "tests/test_alias_admission.py")
    block, select = alias.helpers()
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    internal = (a.source / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    types, code, reach, admission = alias.excerpts(memory)
    segments = "struct SegDomain {" in memory and "SpanRef gpu_span_bind(" in memory
    contract = segments and "bool gpu_span_any()" in memory and "SpanRef gpu_span(" in memory
    interface = span = ""
    if admission:   # (vk_internal.h's admission interface, and SegMem's where the source has it)
        start = internal.index("enum class DemandClass")
        marker = "extern SpanUnusedPieceFn span_unused_piece;" if segments else "void memory_admission_stats(AdmissionStats* out);"
        interface = internal[start:internal.index(marker) + len(marker)]
    if segments:   # (SegMem's consumer interface: gpu_span_any, gpu_span_layout, gpu_span_pieces, gpu_span_bind, gpu_span)
        start = memory.index("// ---- (longshot) SegMem's consumer interface")
        last = block(memory, "SpanRef gpu_span(" if contract else "SpanRef gpu_span_bind(")
        span = memory[start:memory.index(last) + len(last)]
        if contract:   # (SpanLayout::bind_stamp: the real gpu_bind_stamp over the fixture's pools_gen and mirror_epoch)
            span = block(memory, "uint64_t gpu_bind_stamp() {") + "\n" + span
        span = select(span, False, False)
    fixture = (ROOT / "tests/segmented_domains_test.cpp").read_text(encoding="utf-8")
    fixture = (fixture.replace("/* INTERFACE */", interface).replace("/* TYPES */", types).replace("/* ACTUAL */", code)
               .replace("/* SPAN */", span))
    failed = []
    with tempfile.TemporaryDirectory(prefix="segmented-domains-") as temp:
        cpp = Path(temp) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for arch in a.arch or [None]:
            exe = Path(temp) / ("fixture-" + (arch or "native"))
            command = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                       "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-pthread",
                       "-DHAVE_REACH=" + str(int(reach)), "-DHAVE_ADMISSION=" + str(int(admission)),
                       "-DHAVE_SEGMENTS=" + str(int(segments)), "-DHAVE_CONTRACT=" + str(int(contract)), "-I" + str(a.headers),
                       "-I" + str(ROOT), str(cpp), "-o", str(exe)]
            if sys.platform == "darwin":
                command += ["-mmacosx-version-min=14.4"] + (["-arch", arch] if arch else [])
            print("COMPILE:", " ".join(command), flush=True)
            subprocess.run(command, check=True)
            for case in CASES + (SEG_CASES + CONTRACT_CASES if segments else []) + (["elsewhere"] if admission else []):
                run = (["arch", "-" + arch] if arch else []) + [str(exe), case]
                print("RUN:", " ".join(run), flush=True)
                if subprocess.run(run, timeout=120).returncode:
                    failed.append((arch or "native") + " " + case)
    if failed:
        print("FAILED:", ", ".join(failed), flush=True)
        sys.exit(1)
    print("PASS: segmented domains as span_segments cuts them, one memory a segment, on", ", ".join(a.arch or ["native"]), flush=True)


if __name__ == "__main__":
    main()
