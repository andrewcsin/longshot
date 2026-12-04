"""The renderer's shader translation survives hostile programs: a fuzzer over the lowering, the translation and the SPIR-V.

The game process hands the renderer native NVN2 (Ampere) programs, which gpu/vk/vk_shader.cpp captures, lowers to Maxwell
(Shader::Ampere::LowerToMaxwell), translates (Flow::CFG, Shader::Maxwell::TranslateProgram) and emits (EmitSPIRV). A program
it cannot take must end in an exception (a refused program), never a crash, an out-of-bounds access, undefined behaviour, a
hang or a memory blowup. tests/shader_fuzz/ builds that path with cmake (the recompiler, sirit, the SPIR-V headers, as
tests/global_load_16) into shader_fuzz (libFuzzer with ASan and UBSan, where clang has it) and shader_fuzz_replay (the
same entry with a main), and this test writes a corpus of synthetic programs (an EXIT alone, a few known instructions in
each stage, random words: no game data), then runs the fuzzer for a short while (or, without libFuzzer, the replay over
the corpus and a few thousand mutations of it) and fails on any finding. Where SPIRV-Tools' library is installed, every
module emitted goes through spirv-val (Vulkan 1.3) in process: each seed's must be valid (SHADER_FUZZ_STRICT=1), and the
fuzzing counts the invalid ones by kind ("spirv-val: N modules, M invalid") and keeps the first input of each kind in
SHADER_FUZZ_INVALID_DIR. The build is cached in
~/.cache/longshot-dev/scratch/shader-fuzz/build (--build-dir).

python -I -B tests/test_shader_fuzz.py [--seconds 20] [--cxx clang++]
Longer: python -I -B tests/test_shader_fuzz.py --seconds 3600 --jobs 8 (the corpus grows in <build dir>/corpus, findings
land in <build dir>/findings). Replay a finding: <build dir>/shader_fuzz_replay <file>.
"""
import argparse
import os
import random
import shutil
import struct
import subprocess
import sys
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "clang++", "--seconds", "20"]

ROOT = Path(__file__).resolve().parents[1]
SPIRV_HEADERS = Path.home() / ".local/share/longshot-dev/tools-store/fb0fc1b72d23/tools/cpm/spirv-headers/vulkan-sdk-1.4.341.0"

# Ampere instructions, 4 words each, as tests/test_lower_*.py encode them
EXIT = (0x0000794d, 0x00000000, 0x03800000, 0x000fea00)
KNOWN = [
    (0x02ff7388, 0x00001005, 0x00000800, 0x000fe800),   # STS.32 [R2+0x10], R5
    (0x03067984, 0x00002000, 0x00000800, 0x000e2800),   # LDS.32 R6, [R3+0x20]
    (0x00007b1d, 0x00000000, 0x00010000, 0x000fec00),   # BAR.SYNC 0
    (0xff017981, 0x00002c04, 0x0c1e8900, 0x000ea800),   # LDG
    (0x00007b97, 0x00001000, 0x001e0100, 0x000f6200),
    (0x03077a11, 0x00c03100, 0x078f42ff, 0x000fe400),
    (0x191a7817, 0x007f0004, 0x03800000, 0x000fc400),   # IMNMX
    (0xe7e77812, 0x00000010, 0x078ec0ff, 0x000fc600),
    (0xee0673c2, 0x00000000, 0x000e0000, 0x000e2200),   # R2UR
    (0xff000986, 0x00003007, 0x0c10e906, 0x000fee00),
    (0xff007927, 0x00001005, 0x0000b800, 0x000e2200),   # ISBEWR.O
    (0x00000802, 0x3f800000, 0x00000f00, 0x000fe200),   # MOV R0, 1.0
]
HEADER, C1 = 0x50, 64


def program(stage, flags, code, rng):
    """One input in tests/shader_fuzz/shader_fuzz.cpp's layout"""
    head = bytes([stage, flags]) + struct.pack("<HIHHHH", rng.randrange(1 << 16), rng.choice([0, 0x100, 0x4000]),
                                               rng.choice([1, 32, 64]), 1, 1, rng.choice([0, 0x40, 0x800]))
    head += struct.pack("<III", *(rng.randrange(1 << 32) for _ in range(3)))
    sph = bytearray(HEADER)
    sph[0:4] = struct.pack("<I", 0x00020061 + (rng.randrange(5) << 26))   # (version 3, a shader type)
    for i in range(4, HEADER):
        sph[i] = rng.randrange(256) if rng.random() < rng.choice([0.0, 0.05, 0.3]) else 0
    c1 = bytes(rng.randrange(256) for _ in range(C1))
    return head + bytes(sph) + c1 + b"".join(struct.pack("<4I", *w) for w in code)


def corpus(folder):
    """The synthetic seeds: every stage with an EXIT alone, each known instruction and a few mixes, and random words"""
    rng = random.Random(2434)
    folder.mkdir(parents=True, exist_ok=True)
    seeds = []
    for stage in range(5):
        for flags in (0x00, 0x46, 0xff):
            seeds.append(program(stage, flags, [EXIT], rng))
        for w in KNOWN:
            seeds.append(program(stage, rng.randrange(256), [w, EXIT], rng))
        for _ in range(4):
            seeds.append(program(stage, rng.randrange(256), [rng.choice(KNOWN) for _ in range(rng.randrange(2, 8))] + [EXIT], rng))
        for _ in range(2):
            seeds.append(program(stage, rng.randrange(256),
                                 [tuple(rng.randrange(1 << 32) for _ in range(4)) for _ in range(4)] + [EXIT], rng))
    # (mesh programs whose registers say no vertices or primitives, or more than Vulkan's least limit, 256: each refused or
    # held to it, never a module with OutputPrimitivesEXT 0 or an array of length 0. Found by the 60-minute run)
    for regs in ((4, 32 << 20, 0), (4 | (0x1ff << 4) | (0x3ff << 13), 32 << 20, 0), (4 | (64 << 4), 32 << 20, 0)):
        p = bytearray(program(4, 0, [EXIT], rng))
        p[16:28] = struct.pack("<III", *regs)
        seeds.append(bytes(p))
    for i, s in enumerate(seeds):
        (folder / ("seed-%03d" % i)).write_bytes(s)
    return len(seeds)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default=os.environ.get("CXX") or "clang++")
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--iterations", type=int, default=3000, help="without libFuzzer: random mutations the replay runs")
    ap.add_argument("--build-dir", type=Path, default=Path.home() / ".cache/longshot-dev/scratch/shader-fuzz/build")
    ap.add_argument("--spirv-headers", type=Path, default=Path(os.environ.get("SPIRV_HEADERS_ROOT", SPIRV_HEADERS)))
    a = ap.parse_args()
    cmake = shutil.which("cmake")
    if not cmake or not shutil.which(a.cxx):
        print("SKIP: needs cmake and %s" % a.cxx)
        return 0
    if not (a.spirv_headers / "include/spirv/unified1/spirv.hpp").is_file():
        print("SKIP: no SPIR-V headers at %s (--spirv-headers)" % a.spirv_headers)
        return 0
    build = a.build_dir
    env = dict(os.environ, CXX=a.cxx)
    gen = ["-G", "Ninja"] if shutil.which("ninja") else []
    for cmd in ([cmake, *gen, "-S", str(ROOT / "tests/shader_fuzz"), "-B", str(build), "-DREPO_ROOT=" + str(ROOT),
                 "-DSPIRV_HEADERS_ROOT=" + str(a.spirv_headers)],
                [cmake, "--build", str(build), "--parallel", str(os.cpu_count() or 2)]):
        r = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            print(r.stdout[-6000:])
            print("FAIL: the build")
            return 1
    seeds, grown, findings = build / "seeds", build / "corpus", build / "findings"
    n = corpus(seeds)
    grown.mkdir(exist_ok=True)
    findings.mkdir(exist_ok=True)
    fuzzer = build / "shader_fuzz"
    run_env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:allocator_may_return_null=1", UBSAN_OPTIONS="print_stacktrace=1")
    if fuzzer.is_file():
        cmd = [str(fuzzer), str(grown), str(seeds), "-max_total_time=%d" % a.seconds, "-timeout=10", "-rss_limit_mb=4096",
               "-max_len=4096", "-print_final_stats=1", "-artifact_prefix=%s/" % findings]
        if a.jobs > 1:
            # (separate processes, each its own fuzz-<n>.log: -fork=N crashes in libFuzzer's own driver with clang 22 here)
            cmd += ["-jobs=%d" % a.jobs, "-workers=%d" % a.jobs]
        what = "libFuzzer, %d s" % a.seconds
    else:
        cmd = [str(build / "shader_fuzz_replay"), str(seeds), "--random", str(a.iterations)]
        what = "replay, %d mutations" % a.iterations
    # (with spirv-val in the build: every seed's module valid for Vulkan, strictly; the fuzzing then counts invalid ones)
    v = subprocess.run([str(build / "shader_fuzz_replay"), str(seeds)], cwd=build, env=dict(run_env, SHADER_FUZZ_STRICT="1",
                       SHADER_FUZZ_VERBOSE="1"), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    said = [l for l in v.stdout.splitlines() if l.startswith("spirv-val")]
    if v.returncode:
        print("\n".join(said[-3:]) or v.stdout[-3000:])
        print("FAIL: a seed's SPIR-V is not valid for Vulkan (spirv-val)")
        return 1
    print(said[-1] if said else "(no spirv-val in this build: SPIRV-Tools' library not found)")
    print("%d seeds; %s" % (n, what))
    r = subprocess.run(cmd, cwd=build, env=run_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    found = sorted(p.name for p in findings.iterdir()) if a.jobs > 1 else []
    if r.returncode or found:
        print(r.stdout[-8000:])
        print("FAIL: a finding (%s); inputs in %s" % (", ".join(found) or "exit %d" % r.returncode, findings))
        return 1
    tail = [l for l in r.stdout.splitlines() if l.startswith(("#", "stat::", "shader_fuzz_replay", "Done", "spirv-val"))]
    print("\n".join(tail[-6:]))
    print("OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
