"""The compile's measured memory peaks (nx2/build.py mem_estimate, mem_charge, load_mem_record, write_mem_record).

mem_need is what the memory gate starts a compiler by: 400 MB + 50 per MB of C + 250 per MB of the largest function (a hot
piece 1.5 GB, a C++ file 1 GB, a C file 0.4 GB). It is a pad, not a measurement: on the docstring's own cold build 24 MB of
small functions took 1.5 GB against 1850 MB, and a chunk with a 6 MB function 2.2 GB against 3150 MB. A build can measure the
peak each shape really takes; LONGSHOT_MEM_RECORD then charges the next compiles of that shape at its own optimisation
level by it, but never less than MEM_FLOOR (0.85) of the formula, so a peak read too low cannot make the gate overfill.

This is the game-free check of that: the shapes and their levels, the charge and its floor, a mixed LONGSHOT_CHUNK_OPT
selection kept at its levels, a record of another compiler or an older format left alone, a broken record left alone, and a
record written and read back. No compiler, no build, no memory pressure.

python -I -B tests/test_mem_record.py
"""
import importlib.util
import json
import os
import sys
import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


build = load("build_mem_record", ROOT / "nx2" / "build.py")

PREAMBLE = '#include "a64.h"\n'


def check(what, ok):
    if not ok:
        raise SystemExit("FAIL: " + what)


def function(addr, size):
    head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % addr
    line = "c->x[1] = c->x[2] + 1;\n"
    return head + line * max(1, (size - len(head) - 2) // len(line)) + "}\n"


def chunk_of(d, fns, name="code_001.c"):
    src = os.path.join(d, name)
    Path(src).write_text(PREAMBLE + "".join(fns), newline=chr(10))
    return src


def test_the_shapes():
    """A record is kept by shape at the level it was measured, so it reaches tomorrow's lift: a chunk's MB of C and of its
    largest function, a hot piece, a C or a C++ file"""
    with tempfile.TemporaryDirectory(prefix="longshot-mem-") as d:
        small = chunk_of(d, [function(0x80000000 + 0x1000 * i, 100000) for i in range(4)])
        need, shape = build.mem_estimate(small)
        check("a chunk of small functions is shaped by its level, MB and largest function (%s)" % shape,
              shape.startswith("code:") and shape.count(":") == 3 and shape.split(":")[1] == build.OPT)
        check("its estimate is the formula", need == int(400 + 50 * os.path.getsize(small) / (1 << 20) +
                                                        250 * build.largest_function(open(small, "rb").read()) / (1 << 20)))
        fn6 = chunk_of(d, [function(0x81000000, 6 << 20)], "code_002.c")
        need6, shape6 = build.mem_estimate(fn6)
        check("a 6 MB function is its own shape (%s)" % shape6,
              shape6.endswith(":6") and shape6.split(":")[1] == build.OPT)
        check("another level is another shape", build.mem_estimate(fn6, "O2")[1] != shape6)
        check("the compile's own flags decide the level", build.mem_need_shape(fn6, ["-g0", "-O2"])[1] ==
              "code:O2:%d:6" % round(os.path.getsize(fn6) / (1 << 20)))
        check("and it is charged for the function", need6 > need)
        hot = chunk_of(d, [function(0x82000000, 1000)], "code_hot_0.c")
        hot_level = os.environ.get("RX_HOT_OPT", "O2")
        check("a hot piece is shaped by its level and MB",
              build.mem_estimate(hot) == (build.COMPILER_MB, "hot:%s:0" % hot_level))
        cpp = os.path.join(d, "vk_draw.cpp")
        Path(cpp).write_text("int x;\n")
        check("a C++ file is shaped by its level and MB", build.mem_estimate(cpp) == (1000, "cpp:%s:0" % build.OPT))
        c = os.path.join(d, "nn_fs.c")
        Path(c).write_text("int x;\n")
        check("a C file is shaped by its level and MB", build.mem_estimate(c) == (400, "c:%s:0" % build.OPT))


def test_the_charge_and_its_floor():
    check("no record: the formula", build.mem_charge(1850, 0) == 1850)
    check("a peak: headroom over it", build.mem_charge(1850, 1500) == int(1500 * build.MEM_HEADROOM))
    check("a peak under the floor: the floor", build.mem_charge(1850, 10) == int(1850 * build.MEM_FLOOR))
    check("a peak over the formula: the formula, never slower", build.mem_charge(1850, 2600) == 1850)
    check("the floor is 0.85", build.MEM_FLOOR == 0.85)
    check("the headroom is 1.15", build.MEM_HEADROOM == 1.15)
    for formula in (400, 1000, 1500, 1850, 3150):
        for peak in (1, 200, 1499, 5000):
            check("a record never charges under the floor (formula %d, peak %d)" % (formula, peak),
                  build.mem_charge(formula, peak) >= int(formula * build.MEM_FLOOR))


def test_mem_need_reads_the_record():
    with tempfile.TemporaryDirectory(prefix="longshot-mem-") as d:
        src = chunk_of(d, [function(0x80000000 + 0x1000 * i, 300000) for i in range(8)])
        need, shape = build.mem_estimate(src)
        saved = dict(build.MEM_RECORD)
        try:
            build.MEM_RECORD.clear()
            check("no record: the formula", build.mem_need(src) == need)
            build.MEM_RECORD[shape] = 1500
            check("a record: charged by the peak", build.mem_need(src) == build.mem_charge(need, 1500))
            build.MEM_RECORD[shape] = 1
            check("a record read too low: the floor", build.mem_need(src) == int(need * build.MEM_FLOOR))
            build.MEM_RECORD.clear()
            build.MEM_RECORD["code:O1:999:99"] = 100   # (another shape's)
            check("another shape's record does not reach it", build.mem_need(src) == need)
        finally:
            build.MEM_RECORD.clear()
            build.MEM_RECORD.update(saved)


def test_a_chunk_at_o2_is_not_charged_an_o1_peak():
    """A build that sends a subset of the lifted chunks to -O2 leaves the rest at OPT (-O1). A later build that selects one
    of those chunks for -O2 must not charge it by the -O1 peak the first build recorded: another level is another compile,
    and MEM_FLOOR of the formula is no bound on the -O2 compile (review #2239: the record's levels key was one for the whole
    build). The -O1 peak must still charge an -O1 build."""
    with tempfile.TemporaryDirectory(prefix="longshot-mem-") as d:
        gen = os.path.join(d, "gen")
        os.makedirs(gen)
        subset = chunk_of(gen, [function(0x80000000, 300000)], "code_001.c")
        later = chunk_of(gen, [function(0x81000000, 700000)], "code_002.c")
        cc = os.path.join(d, "clang")
        Path(cc).write_text("not a compiler\n")
        path = os.path.join(d, "peaks.json")
        saved_opt, saved_record = build.CHUNK_OPT_O2, dict(build.MEM_RECORD)
        saved_env = {k: os.environ.get(k) for k in ("LONGSHOT_CHUNK_LEVEL", "RX_HOT_OPT")}
        try:
            os.environ["LONGSHOT_CHUNK_LEVEL"] = "O2"
            os.environ.pop("RX_HOT_OPT", None)
            build.MEM_RECORD.clear()
            # (build A: code_001.c at -O2, code_002.c left at OPT, as LONGSHOT_CHUNK_OPT does)
            build.CHUNK_OPT_O2 = {os.path.basename(subset)}
            o1_need, o1_shape = build.mem_estimate(later)
            check("a chunk not selected is shaped as the chunk it is (%s)" % o1_shape, o1_shape.startswith("code:"))
            build.write_mem_record(path, cc, {o1_shape: 120})
            build.MEM_RECORD.update(build.load_mem_record(path, cc))
            check("an -O1 build is still charged by its -O1 peak (%d MB)" % build.mem_need(later),
                  build.mem_need(later) == build.mem_charge(o1_need, 120))
            # (build B: code_002.c is now selected for -O2, another compile of the same chunk)
            build.CHUNK_OPT_O2 = {os.path.basename(later)}
            build.MEM_RECORD.clear()
            build.MEM_RECORD.update(build.load_mem_record(path, cc))
            o2_need = build.mem_estimate(later)[0]
            check("the -O2 compile is not charged the -O1 peak (charged %d MB, formula %d MB)"
                  % (build.mem_need(later), o2_need), build.mem_need(later) == o2_need)
        finally:
            build.CHUNK_OPT_O2 = saved_opt
            build.MEM_RECORD.clear()
            build.MEM_RECORD.update(saved_record)
            for key, value in saved_env.items():
                if value is None:
                    os.environ.pop(key, None)
                else:
                    os.environ[key] = value


def test_another_compilers_record_is_left_alone():
    with tempfile.TemporaryDirectory(prefix="longshot-mem-") as d:
        cc = os.path.join(d, "clang")
        Path(cc).write_text("not a compiler\n")
        path = os.path.join(d, "peaks.json")
        build.write_mem_record(path, cc, {"code:O1:24:1": 1504, "hot:O2:9": 980})
        check("this compiler's record is read",
              build.load_mem_record(path, cc) == {"code:O1:24:1": 1504, "hot:O2:9": 980})
        st = os.stat(cc)
        Path(path).write_text(json.dumps({"format": 2, "compiler": ["clang", st.st_size + 1, st.st_mtime_ns],
                                         "peaks": {"code:O1:24:1": 1504}}), newline=chr(10))
        check("another compiler's is not", build.load_mem_record(path, cc) == {})
        Path(path).write_text(json.dumps({"format": 1, "compiler": ["clang", st.st_size, st.st_mtime_ns],
                                          "levels": "chunks=O1,hot=O2", "peaks": {"code:24:1": 1504}}), newline=chr(10))
        check("an older format's is not", build.load_mem_record(path, cc) == {})
        Path(path).write_text("{not json", newline=chr(10))
        check("a broken file is not", build.load_mem_record(path, cc) == {})
        check("no file: none", build.load_mem_record("", cc) == {})
        check("a missing file: none", build.load_mem_record(os.path.join(d, "absent.json"), cc) == {})
        Path(path).write_text(json.dumps({"format": 2, "compiler": ["clang", st.st_size, st.st_mtime_ns],
                                          "peaks": {"code:O1:24:1": 1504, "bad": 0, "worse": -3}}), newline=chr(10))
        check("a zero or negative peak is left out",
              build.load_mem_record(path, cc) == {"code:O1:24:1": 1504})


def test_a_record_written_is_a_record_read():
    with tempfile.TemporaryDirectory(prefix="longshot-mem-") as d:
        cc = os.path.join(d, "clang")
        Path(cc).write_text("not a compiler\n")
        path = os.path.join(d, "peaks.json")
        build.write_mem_record(path, cc, {"code:O1:24:1": 1504, "c:O1:1": 210, "hot:O2:9": 0})
        data = json.loads(Path(path).read_text())
        check("the file names this compiler", data["compiler"] == ["clang", os.path.getsize(cc), os.stat(cc).st_mtime_ns])
        check("its format is the per-shape one", data["format"] == 2 and "levels" not in data)
        check("a zero peak is not written", "hot:O2:9" not in data["peaks"])
        check("and it reads back", build.load_mem_record(path, cc) == {"c:O1:1": 210, "code:O1:24:1": 1504})
        check("each shape carries the level it was measured at",
              all(shape.split(":")[1] in ("O1", "O2", "O3") for shape in data["peaks"]))
        check("no temporary file is left", not os.path.exists(path + ".new"))


def fake_proc(root, pid, mb=None, children=(), zombie=False):
    """A /proc entry: a process's high-water mark in KB, its task's children, or nothing (a process that has gone)"""
    here = Path(root) / str(pid)
    (here / "task" / str(pid)).mkdir(parents=True, exist_ok=True)
    if mb is not None:
        (here / "status").write_text("Name:\tclang\nVmHWM:\t%8d kB\n" % (0 if zombie else mb << 10), newline=chr(10))
    (here / "task" / str(pid) / "children").write_text(" ".join(str(c) for c in children), newline=chr(10))


def test_a_process_tree_peak():
    """The sampler's read: the process and the compiler it runs as a child, the high-water mark each keeps, and nothing for
    a process that has gone"""
    with tempfile.TemporaryDirectory(prefix="longshot-proc-") as d:
        fake_proc(d, 4242, mb=700, children=(4243, 4244))   # (4244: gone, no status)
        fake_proc(d, 4243, mb=50)
        check("a tree's peak is its processes' (%d MB)" % build.proc_peak_mb(4242, d),
              build.proc_peak_mb(4242, d) == 750)
        fake_proc(d, 4244)
        check("a process that has gone adds nothing", build.proc_peak_mb(4242, d) == 750)
        fake_proc(d, 4245, zombie=True)
        check("a process already reaped adds nothing", build.proc_peak_mb(4245, d) == 0)
        check("a process that never was adds nothing", build.proc_peak_mb(999999, d) == 0)
        fake_proc(d, 4246, mb=12)
        check("one process alone is its own", build.proc_peak_mb(4246, d) == 12)


def test_the_sampler_keeps_the_max():
    with tempfile.TemporaryDirectory(prefix="longshot-peaks-") as d:
        gate = build.MemoryGate(trace=os.path.join(d, "peaks.json"))
        check("tracing is what the variable names", gate.trace is not None and gate.thread is None)
        # (each fake process answers with a ramp, then nothing: a compiler's memory rises and falls)
        readings = {4242: [100, 400, 250], 4243: [900], 4244: [250]}
        saved = build.proc_peak_mb
        build.proc_peak_mb = lambda pid, root="/proc": readings[pid].pop(0) if readings.get(pid) else 0
        try:
            lease = object()
            gate.running[lease] = [500, SimpleNamespace(pid=4242)]
            gate.shapes[lease] = "code:24:1"
            for _ in range(3):
                gate._sample()
            gate._sample()   # (the compiler has gone quiet: nothing to read, and the peak stands)
            check("the samples keep the highest (%d MB)" % gate.peak.get(lease, 0), gate.peak.get(lease) == 400)
            gate.leave(lease, 0)
            check("a compile that ended keeps its peak for its shape", gate.measured == {"code:24:1": 400})
            killed = object()
            gate.running[killed] = [500, SimpleNamespace(pid=4243)]
            gate.shapes[killed] = "code:24:1"
            gate._sample()
            gate.leave(killed, -9)
            check("a compiler the kernel stopped is left out", gate.measured == {"code:24:1": 400})
            other = object()
            gate.running[other] = [500, SimpleNamespace(pid=4244)]
            gate.shapes[other] = "hot:9"
            gate._sample()
            gate.leave(other, 0)
            check("another shape gets its own", gate.measured == {"code:24:1": 400, "hot:9": 250})
            check("nothing is left running", not gate.running and not gate.shapes and not gate.peak)
        finally:
            build.proc_peak_mb = saved
            gate.close()


def test_off_unless_the_variable_is_set():
    """No variable: no thread, no sample, no record, and the gate starts compiles as it always did"""
    saved_env = os.environ.pop("LONGSHOT_MEM_RECORD", None)
    saved_need, saved_free = build.mem_need_shape, build.free_mb
    build.mem_need_shape = lambda src, flags=None: (100, "c:0")
    build.free_mb = lambda: 1 << 20
    try:
        gate = build.MemoryGate()
        check("no variable: no trace", gate.trace is None)
        lease = gate.enter("anything.c")
        check("no thread was started", gate.thread is None)
        check("no shape was kept", not gate.shapes)
        gate.started(lease, SimpleNamespace(pid=4242))
        gate._sample()
        check("a sample reads nothing", not gate.peak)
        gate.leave(lease, 0)
        check("no peak was kept", not gate.measured)
        os.environ["LONGSHOT_MEM_RECORD"] = os.devnull
        check("the variable is the trace", build.MemoryGate().trace == os.devnull)
    finally:
        build.mem_need_shape, build.free_mb = saved_need, saved_free
        os.environ.pop("LONGSHOT_MEM_RECORD", None)
        if saved_env is not None:
            os.environ["LONGSHOT_MEM_RECORD"] = saved_env


def test_the_writer_replaces_atomically():
    """The record is whole before it is the record: written beside it under .new, then renamed over it"""
    with tempfile.TemporaryDirectory(prefix="longshot-peaks-") as d:
        cc = os.path.join(d, "clang")
        Path(cc).write_text("not a compiler\n")
        path = os.path.join(d, "peaks.json")
        build.write_mem_record(path, cc, {"code:24:1": 1504})
        before = Path(path).read_text()
        seen = {}
        real = os.replace

        def capture(src, dst):
            seen["src"], seen["dst"], seen["text"] = src, dst, Path(src).read_text()
            return real(src, dst)

        with mock.patch.object(build.os, "replace", capture):
            build.write_mem_record(path, cc, {"code:24:1": 1700})
        check("the record is written beside first, then renamed", seen["src"] == path + ".new" and seen["dst"] == path)
        check("the whole record was there before the rename", json.loads(seen["text"])["peaks"] == {"code:24:1": 1700})
        check("and no temporary file is left", not os.path.exists(path + ".new"))
        with mock.patch.object(build.os, "replace", side_effect=OSError("no room")):
            try:
                build.write_mem_record(path, cc, {"code:24:1": 1})
            except OSError:
                pass
            else:
                raise SystemExit("FAIL: a write that could not be renamed said so")
        check("a write that failed leaves the last record whole", Path(path).read_text() == seen["text"])
        check("the last record is not the failed one", "1700" in Path(path).read_text() and before != Path(path).read_text())


def test_the_peaks_line():
    check("the line says the shapes, the file and each kind's range",
          build.mem_peaks_line({"code:24:1": 1500, "code:24:0": 1400, "hot:9": 980, "c:1": 205}, "/tmp/p.json")
          == "build: the memory peaks: 4 shapes, written to /tmp/p.json (c 205 MB, code 1400-1500 MB, hot 980 MB)")


def test_main_loads_the_record_before_the_compilers():
    text = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    main = text[text.index("\ndef main("):]
    check("main reads LONGSHOT_MEM_RECORD", 'load_mem_record(os.environ.get("LONGSHOT_MEM_RECORD", ""), cc)' in main)
    check("before the compilers start", main.index("load_mem_record(") < main.index("ThreadPoolExecutor"))
    check("main writes this build's peaks back", "write_mem_record(GATE.trace, cc, peaks)" in main)
    check("the sampler ends with the compiles", "GATE.close()" in main)
    check("a compile's return code reaches the gate", "GATE.leave(lease, rc)" in text)
    check("the gate tells the line how many shapes", "print(mem_peaks_line(peaks, GATE.trace), flush=True)" in main)


def main():
    test_the_shapes()
    test_the_charge_and_its_floor()
    test_mem_need_reads_the_record()
    test_a_chunk_at_o2_is_not_charged_an_o1_peak()
    test_another_compilers_record_is_left_alone()
    test_a_record_written_is_a_record_read()
    test_a_process_tree_peak()
    test_the_sampler_keeps_the_max()
    test_off_unless_the_variable_is_set()
    test_the_writer_replaces_atomically()
    test_the_peaks_line()
    test_main_loads_the_record_before_the_compilers()
    print("ok: the memory peaks are kept by shape, charged with headroom and never under the formula's floor, sampled from a "
          "compile's process tree, and written whole; a record of another compiler or a broken one is left alone")


if __name__ == "__main__":
    main()
