"""Fuzz harnesses for co-op's network input (tests/fuzz/): everything a datagram can reach, run under AddressSanitizer and UBSan.

Eight harnesses, each driving the real code from bytes a fuzzer makes: the relay datagram codec and the messages above it
(fuzz_proto: host/coop_proto.c), the session's receive checks with the room's key (fuzz_session: host/coop.c, two sessions, a
fake relay and direct pairs), the reliable event assembly against a model (fuzz_events), the sync engine's DIGEST and SECTION
decoding and signature checks (fuzz_state: host/coop_state.c), the path layer and its PATH messages (fuzz_path:
host/coop_path.c), the in-game relay and its STUN answers (fuzz_relay: host/coop_relay.c), the checkpoint transfer's offer,
control and chunk decoders (fuzz_save: host/coop_save.c) and chat (fuzz_chat: host/coop_chat.c). tests/fuzz/fuzz_common.h says how a
harness reads its input and what it checks; tests/fuzz/corpus/<name>/ holds the seeds (made from tests/coop_vectors.txt and by
hand: tests/fuzz/make_seeds.py) and every input that once crashed one, which is replayed first, always.

The test (in tests/run_all.py) builds the harnesses with clang's libFuzzer, replays every corpus, and mutates each for a few
seconds. It is skipped where there is no clang with libFuzzer here, or on Windows.

    python -I -B tests/test_coop_fuzz.py [--seconds 3] [--only proto,state]      the smoke the suite runs
    python -I -B tests/test_coop_fuzz.py --driver                                the same with tests/fuzz/fuzz_driver.c (a deterministic,
                                                                                 coverage-guided mutation loop) where libFuzzer is missing
    python -I -B tests/test_coop_fuzz.py --campaign 1200 --jobs 6 --out DIR      a long run of every harness, in parallel, from the corpora;
                                                                                 DIR/<name>/ keeps the grown corpus, the crashes and the log
    python -I -B tests/test_coop_fuzz.py --replay name FILE                     one input through one harness (a crash: FZ_LOG=1 shows what it did)
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_SKIP = {"windows": "the harnesses are built with clang and AddressSanitizer on Linux"}

ROOT = Path(__file__).resolve().parents[1]
FUZZ = ROOT / "tests" / "fuzz"
HOST = ROOT / "host"
MONOCYPHER = ROOT / "third_party" / "monocypher"

# name: harness source, the other sources it links (in tests/fuzz/ or host/), the host sources compiled with
# -Dcoop_sign_check=fz_sign_check (EdDSA cannot be passed by mutating bytes: tests/fuzz/fuzz_common.h), the longest input
HARNESSES = {
    "proto":   dict(main="fuzz_proto.c", fuzz=[], host=["coop_proto.c"], redirect=[], max_len=1400),
    "session": dict(main="fuzz_session.c", fuzz=["fuzz_net.c", "fuzz_relay_stub.c"], host=["coop_path.c", "coop_portmap.c", "coop_upnp.c", "coop_proto.c"], redirect=[], max_len=2500),
    "events":  dict(main="fuzz_events.c", fuzz=["fuzz_net.c", "fuzz_relay_stub.c"], host=["coop_path.c", "coop_portmap.c", "coop_upnp.c", "coop_proto.c"], redirect=[], max_len=2500),
    "state":   dict(main="fuzz_state.c", fuzz=[], host=["coop_proto.c"], redirect=["coop_state.c"], max_len=4000),
    "path":    dict(main="fuzz_path.c", fuzz=["fuzz_net.c"], host=["coop_path.c", "coop_proto.c"], redirect=[], max_len=2500),
    "relay":   dict(main="fuzz_relay.c", fuzz=["fuzz_net.c"], host=["coop_portmap.c", "coop_upnp.c", "coop_proto.c"], redirect=[], max_len=3000),
    "save":    dict(main="fuzz_save.c", fuzz=["fuzz_net.c"], host=["coop_proto.c"], redirect=["coop_save.c"], max_len=3000),
    "chat":    dict(main="fuzz_chat.c", fuzz=["fuzz_net.c"], host=["coop_proto.c", "coop_state.c"], redirect=[], max_len=3000),
    "clock":   dict(main="fuzz_clock.c", fuzz=[], host=["coop_proto.c", "coop_state.c"], redirect=[], max_len=3000),
    "world":   dict(main="fuzz_world.c", fuzz=[], host=["coop_proto.c", "coop_owner.c", "coop_ledger.c"], redirect=[], max_len=1500),
}

CFLAGS = ["-std=gnu11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
          "-I" + str(HOST), "-I" + str(MONOCYPHER), "-I" + str(FUZZ)]
SANITIZE = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]


def sh(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def find_clang(cc):
    for name in [cc, os.environ.get("CLANG"), "clang"]:
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def has_libfuzzer(cc, folder):
    src = folder / "probe.c"
    src.write_text("#include <stdint.h>\n#include <stddef.h>\nint LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { (void)d; (void)n; return 0; }\n")
    r = sh([cc, "-fsanitize=fuzzer,address,undefined", str(src), "-o", str(folder / "probe")])
    return r.returncode == 0


def has_sanitizers(cc, folder):
    src = folder / "probe2.c"
    src.write_text("int main(void) { return 0; }\n")
    return sh([cc] + SANITIZE + [str(src), "-o", str(folder / "probe2")]).returncode == 0


def compile_object(cc, source, out, extra, coverage):
    cmd = [cc] + CFLAGS + SANITIZE + coverage + extra + ["-c", str(source), "-o", str(out)]
    r = sh(cmd, timeout=300)
    if r.returncode:
        raise SystemExit("FAIL: %s does not compile\n%s%s" % (source.name, r.stdout, r.stderr))


def build(cc, folder, names, driver, jobs):
    """The harness executables of names in folder: name -> path."""
    coverage = ["-fsanitize-coverage=inline-8bit-counters"] if driver else ["-fsanitize=fuzzer-no-link"]
    objs = {}      # object key -> (source, extra flags)
    for name in names:
        h = HARNESSES[name]
        objs["main_" + name] = (FUZZ / h["main"], [])
        for f in ["fuzz_common.c"] + h["fuzz"]:
            objs[f] = (FUZZ / f, [])
        for f in h["host"]:
            objs[f] = (HOST / f, [])
        for f in h["redirect"]:   # (also compiled as it is, where another harness links the same file unchanged: the key differs)
            objs["fz_" + f] = (HOST / f, ["-Dcoop_sign_check=fz_sign_check"])
    objs["fuzz_driver.c"] = (FUZZ / "fuzz_driver.c", [])
    mono = folder / "monocypher.o"
    r = sh([cc, "-std=c99", "-O2", "-w", "-g", "-fsanitize=address", "-c", str(MONOCYPHER / "monocypher.c"), "-o", str(mono)], timeout=300)
    if r.returncode:
        raise SystemExit("FAIL: monocypher does not compile\n" + r.stdout + r.stderr)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futures = []
        for key, (source, extra) in objs.items():
            if key == "fuzz_driver.c" and not driver:
                continue
            futures.append(pool.submit(compile_object, cc, source, folder / (key + ".o"), extra, coverage))
        for fu in futures:
            fu.result()
    exes = {}
    for name in names:
        h = HARNESSES[name]
        o = [folder / ("main_" + name + ".o"), folder / "fuzz_common.c.o", mono]
        o += [folder / (f + ".o") for f in h["fuzz"]]
        o += [folder / ("fz_" + f + ".o") for f in h["redirect"]]
        o += [folder / (f + ".o") for f in h["host"]]
        link = [cc] + SANITIZE + (["-fsanitize=fuzzer"] if not driver else [str(folder / "fuzz_driver.c.o")]) + [str(x) for x in o] + ["-o", str(folder / ("fuzz_" + name))]
        r = sh(link, timeout=300)
        if r.returncode:
            raise SystemExit("FAIL: fuzz_%s does not link\n%s%s" % (name, r.stdout, r.stderr))
        exes[name] = folder / ("fuzz_" + name)
    return exes


def corpus_of(name):
    return FUZZ / "corpus" / name


def verdict(r):
    """A one-line reason when a run of a harness went wrong."""
    text = r.stdout + r.stderr
    if r.returncode == 0 and "ERROR: " not in text and "FUZZ INVARIANT" not in text:
        return None
    lines = [ln for ln in text.splitlines() if "FUZZ INVARIANT" in ln or "ERROR: " in ln or "SUMMARY" in ln or "crash-" in ln]
    return "exit %d: %s" % (r.returncode, " | ".join(lines[:4]) or text.strip().splitlines()[-1] if text.strip() else "no output")


def smoke(exe, name, seconds, driver, work):
    """Replay the corpus, then mutate it for a few seconds, on a copy of it (the run adds to the folder it is given)."""
    corp = work / ("corpus_" + name)
    shutil.copytree(corpus_of(name), corp, dirs_exist_ok=True) if corpus_of(name).is_dir() else corp.mkdir()
    max_len = HARNESSES[name]["max_len"]
    if driver:
        args = [str(exe), "-max_total_time=%d" % seconds, "-max_len=%d" % max_len, "-seed=1", str(corp)]
    else:
        args = [str(exe), "-max_total_time=%d" % seconds, "-max_len=%d" % max_len, "-seed=1", "-timeout=60", "-rss_limit_mb=4096",
                "-artifact_prefix=%s/" % work, str(corp)]
    r = sh(args, cwd=work, timeout=seconds * 20 + 300)
    why = verdict(r)
    runs = re.findall(r"Done (\d+) runs|ran (\d+) mutations", r.stdout + r.stderr)
    return why, runs[-1] if runs else None


def run_smoke(a):
    names = a.only.split(",") if a.only else list(HARNESSES)
    for n in names:
        if n not in HARNESSES:
            raise SystemExit("unknown harness %s (known: %s)" % (n, ", ".join(HARNESSES)))
    with tempfile.TemporaryDirectory(prefix="coop-fuzz-") as temp:
        folder = Path(temp)
        cc = find_clang(a.cc)
        if not cc:
            print("SKIP coop fuzz: no clang here")
            return 0
        if not has_sanitizers(cc, folder):
            print("SKIP coop fuzz: %s has no AddressSanitizer and UBSan runtime" % cc)
            return 0
        if not a.driver and not has_libfuzzer(cc, folder):
            print("SKIP coop fuzz: %s has no libFuzzer (--driver runs the fallback mutation loop)" % cc)
            return 0
        r = sh([sys.executable, "-I", "-B", str(FUZZ / "make_seeds.py"), "--check"])
        if r.returncode:
            print(r.stdout + r.stderr)
            return 1
        exes = build(cc, folder, names, a.driver, a.jobs)
        print("coop fuzz: built %d harnesses with %s (%s)" % (len(exes), Path(cc).name, "fallback driver" if a.driver else "libFuzzer"))
        failed = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
            work = {}
            for n, exe in exes.items():
                w = folder / ("run_" + n)
                w.mkdir()
                work[n] = (pool.submit(smoke, exe, n, a.seconds, a.driver, w), w)
            for n, (fu, w) in work.items():
                why, runs = fu.result()
                inputs = len(list(corpus_of(n).glob("*"))) if corpus_of(n).is_dir() else 0
                print("coop fuzz: %-8s %s (%d corpus inputs%s)" % (n, "ok" if not why else "FAIL", inputs, ", %s runs" % (runs[0] or runs[1]) if runs else ""))
                if why:
                    failed.append("%s: %s" % (n, why))
                    keep = ROOT / "tests" / "fuzz" / "failures"
                    for c in w.glob("crash-*"):
                        keep.mkdir(exist_ok=True)
                        shutil.copy(c, keep / ("%s-%s" % (n, c.name)))
                        print("  crash input kept: tests/fuzz/failures/%s-%s" % (n, c.name))
        if failed:
            print("FAIL: " + "\n      ".join(failed))
            return 1
    print("coop fuzz: no harness found anything")
    return 0


def run_campaign(a):
    names = a.only.split(",") if a.only else list(HARNESSES)
    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    cc = find_clang(a.cc)
    if not cc:
        raise SystemExit("no clang here")
    with tempfile.TemporaryDirectory(prefix="coop-fuzz-build-") as temp:
        folder = Path(temp)
        driver = a.driver or not has_libfuzzer(cc, folder)
        exes = build(cc, folder, names, driver, a.jobs)
        for n in names:   # (the binaries stay: a crash is replayed with the binary that found it)
            shutil.copy(exes[n], out / ("fuzz_" + n))
    def one(n):
        d = out / n
        (d / "corpus").mkdir(parents=True, exist_ok=True)
        (d / "crashes").mkdir(exist_ok=True)
        if corpus_of(n).is_dir():
            shutil.copytree(corpus_of(n), d / "corpus", dirs_exist_ok=True)
        exe = out / ("fuzz_" + n)
        max_len = HARNESSES[n]["max_len"]
        if driver:
            args = [str(exe), "-max_total_time=%d" % a.campaign, "-max_len=%d" % max_len, "-seed=%d" % a.seed, str(d / "corpus")]
        else:
            args = [str(exe), "-max_total_time=%d" % a.campaign, "-max_len=%d" % max_len, "-seed=%d" % a.seed, "-timeout=60", "-rss_limit_mb=4096",
                    "-artifact_prefix=%s/" % (d / "crashes"), "-print_final_stats=1", str(d / "corpus")]
        with open(d / "log.txt", "w") as log:
            r = subprocess.run(args, stdout=log, stderr=subprocess.STDOUT, cwd=d)
        return n, r.returncode
    with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
        for n, code in pool.map(one, names):
            print("campaign %-8s exit %d  (%s)" % (n, code, out / n / "log.txt"))
    return 0


def run_replay(a):
    name, path = a.replay
    with tempfile.TemporaryDirectory(prefix="coop-fuzz-") as temp:
        cc = find_clang(a.cc)
        exes = build(cc, Path(temp), [name], a.driver or not has_libfuzzer(cc, Path(temp)), a.jobs)
        r = subprocess.run([str(exes[name]), str(Path(path).resolve())])
        return r.returncode


def main():
    # A harness that fails dies by a signal on purpose (an invariant is an abort): no core file and no "Process crashed" notification.
    # The limit is one byte, not zero: with a limit of one the kernel does not hand the crash to systemd-coredump at all (what the
    # harness's hs-nocore.sh does). Every child inherits it.
    try:
        import resource
        resource.setrlimit(resource.RLIMIT_CORE, (1, 1))
    except (ImportError, ValueError, OSError):
        pass
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", help="the clang to build with (default: clang)")
    p.add_argument("--seconds", type=int, default=3, help="the smoke's mutation time for each harness")
    p.add_argument("--only", help="comma separated harness names")
    p.add_argument("--driver", action="store_true", help="the fallback mutation loop instead of libFuzzer")
    p.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 2))
    p.add_argument("--campaign", type=int, metavar="SECONDS", help="a long run of each harness, in parallel")
    p.add_argument("--out", default="fuzz-campaign", help="the campaign's folder")
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--replay", nargs=2, metavar=("NAME", "FILE"))
    a = p.parse_args()
    if a.replay:
        return run_replay(a)
    if a.campaign:
        return run_campaign(a)
    return run_smoke(a)


if __name__ == "__main__":
    sys.exit(main())
