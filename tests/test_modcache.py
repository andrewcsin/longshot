"""Game-free: the merged-file cache, modcache/ (host/modcache.c). host/modcache.c as it is (Windows' own file calls on
Windows, host/posix's on Linux), over a made-up folder, checks:

- content hashes: a file is read whole once and its hash kept by its size and last write (hashes.txt); a start that asks
  again for the same file reads nothing (a change made behind the cache's back with the same size and last write is not
  seen: that is what the record trusts); a file written again is read again; a record that is not one is left out;
- made files: put and found again by their key, with their note; a file whose bytes were changed in place, or whose record
  is of another key, is not found; a .zs name is written as a zstd frame of raw blocks;
- the cap: at the end of a start the made files it did not use go, oldest first, until the folder is under the cap; a file
  it used is never removed, nor its record; half-written files and records without their file always go;
- nothing is written before a step asks, and nothing is written when no hash is new.

python -I -B tests/test_modcache.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == "nt"

HOS_H = "#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
MAIN = r'''#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modcache.h"
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
int hos_zs_write(const char *path, const uint8_t *data, size_t n) {   /* (host/zs.c's: a frame of raw blocks, one here) */
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    const uint8_t head[10] = {0x28, 0xb5, 0x2f, 0xfd, 0x80, 7 << 3, (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24)};
    const uint32_t bh = (uint32_t)n << 3 | 1;
    const uint8_t block[3] = {(uint8_t)bh, (uint8_t)(bh >> 8), (uint8_t)(bh >> 16)};
    fwrite(head, 1, 10, f), fwrite(block, 1, 3, f), fwrite(data, 1, n, f);
    fclose(f);
    remove(path);
    return rename(tmp, path) == 0;
}
int main(int argc, char **argv) {   /* <modcache dir> then commands: hash <file> | made <key hex> <name> | put <key hex> <name> <text> <note> | trim <cap> | save */
    modcache_open(argv[1]);
    for (int i = 2; i < argc; i++) {
        char path[4096], note[MODCACHE_NOTE];
        if (!strcmp(argv[i], "hash")) {
            uint64_t h = 0, n = 0;
            const int ok = modcache_hash_path(argv[i + 1], &h, &n);
            printf("hash %s %d %016llx %llu\n", argv[i + 1], ok, (unsigned long long)h, (unsigned long long)n);
            i += 1;
        } else if (!strcmp(argv[i], "made")) {
            const int ok = modcache_made(strtoull(argv[i + 1], NULL, 16), argv[i + 2], path, sizeof path, note, sizeof note);
            printf("made %s %d %s %s\n", argv[i + 2], ok, ok ? path : "-", ok ? note : "-");
            i += 2;
        } else if (!strcmp(argv[i], "put")) {
            const int ok = modcache_put(strtoull(argv[i + 1], NULL, 16), argv[i + 2], (const uint8_t *)argv[i + 3], strlen(argv[i + 3]),
                                        argv[i + 4], path, sizeof path);
            printf("put %s %d %s\n", argv[i + 2], ok, ok ? path : "-");
            i += 4;
        } else if (!strcmp(argv[i], "trim")) {
            modcache_trim(strtoull(argv[i + 1], NULL, 10));
            i += 1;
        } else if (!strcmp(argv[i], "save")) {
            modcache_save();
        }
    }
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("test_modcache: FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/modcache.c's file calls are Windows' or host/posix's (Linux)")
        return
    with tempfile.TemporaryDirectory(prefix="modcache-") as tmp:
        tmp = Path(tmp)
        src = tmp / "src"
        src.mkdir()
        (src / "modcache.c").write_bytes((ROOT / "host/modcache.c").read_bytes())
        (src / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        exe = tmp / ("cache.exe" if WINDOWS else "cache")
        cmd = [a.cc, "-std=gnu11", "-Wall", "-Wextra", "-I", str(ROOT / "host"), str(src / "modcache.c"), str(tmp / "main.c")]
        if not WINDOWS:
            cmd[2:2] = ["-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")]
            cmd += [str(ROOT / "host/posix/win32_posix.c"), "-lpthread", "-ldl"]
        subprocess.run(cmd + ["-o", str(exe)], check=True)
        cache = tmp / "game" / "modcache"
        cache.parent.mkdir()
        dir_arg = str(cache) + os.sep

        def run(*args):
            r = subprocess.run([str(exe), dir_arg, *args], capture_output=True, text=True, timeout=60)
            check(r.returncode == 0, "the cache's program failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
            return r.stdout

        def hashes(out):
            return {w[1]: (int(w[2]), w[3]) for w in (line.split(" ") for line in out.splitlines()) if w[0] == "hash"}

        # ---- content hashes
        f = tmp / "mod.bin"
        f.write_bytes(b"first contents")
        out = run("hash", str(f))
        check(not cache.exists(), "a hash with no save wrote modcache")
        out = run("hash", str(f), "save")
        first = hashes(out)[str(f)]
        check(first[0] == 1 and (cache / "hashes.txt").exists(), "a file's hash not kept: %s" % out)
        stamp = (cache / "hashes.txt").stat().st_mtime_ns
        st = f.stat()
        f.write_bytes(b"other contents")   # (the same size; its last write put back: the record is trusted)
        os.utime(f, ns=(st.st_atime_ns, st.st_mtime_ns))
        out = run("hash", str(f), "save")
        check(hashes(out)[str(f)] == first and (cache / "hashes.txt").stat().st_mtime_ns == stamp,
              "the same size and last write: read again, or the record written again: %s" % out)
        time.sleep(0.02)
        f.write_bytes(b"other contents")
        os.utime(f, ns=(st.st_atime_ns, st.st_mtime_ns + 10_000_000))
        out = run("hash", str(f), "save")
        check(hashes(out)[str(f)][1] != first[1], "a file written again is not read again: %s" % out)
        text = (cache / "hashes.txt").read_text(encoding="utf-8")
        (cache / "hashes.txt").write_text(text + "zz not a line\n0123 x y\n", encoding="utf-8")
        out = run("hash", str(f))
        check(hashes(out)[str(f)][0] == 1, "a record with lines that are not one: %s" % out)
        print("ok: modcache: content hashes kept by size and last write, read again when written")

        # ---- made files
        out = run("put", "00000000000000aa", "One.pack.zs", "packed", "rr", "put", "00000000000000bb", "Two.bgyml", "plain", "a",
                  "made", "00000000000000aa", "One.pack.zs", "made", "00000000000000bb", "Two.bgyml",
                  "made", "00000000000000cc", "Two.bgyml")
        check("made One.pack.zs 1 " in out and out.split("made One.pack.zs 1 ", 1)[1].split("\n")[0].endswith(" rr") and
              "made Two.bgyml 1 " in out and "made Two.bgyml 0 - -" in out, "put and found again by their key: %s" % out)
        files = cache / "files"
        one = files / "00000000000000aa-One.pack.zs"
        check(one.read_bytes()[:4] == b"\x28\xb5\x2f\xfd" and (files / "00000000000000bb-Two.bgyml").read_bytes() == b"plain",
              "a .zs name is a frame, another as it is")
        st = (files / "00000000000000bb-Two.bgyml").stat()
        (files / "00000000000000bb-Two.bgyml").write_bytes(b"PLAIN")   # (changed in place, its last write put back: read again
        os.utime(files / "00000000000000bb-Two.bgyml", ns=(st.st_atime_ns, st.st_mtime_ns + 10_000_000))   # by its new one)
        out = run("made", "00000000000000bb", "Two.bgyml")
        check("made Two.bgyml 0" in out, "a made file changed in place is found: %s" % out)
        print("ok: modcache: made files found by their key and note, a changed one not")

        # ---- the cap
        out = run("put", "0000000000000001", "Old.bin", "x" * 1000, "", "put", "0000000000000002", "Mid.bin", "y" * 1000, "",
                  "put", "0000000000000003", "New.bin", "z" * 1000, "")
        old = time.time() - 3000
        for i, name in enumerate(("0000000000000001-Old.bin", "0000000000000002-Mid.bin", "0000000000000003-New.bin")):
            os.utime(files / name, (old + i * 100, old + i * 100))
        (files / "0000000000000009-Half.bin.new").write_bytes(b"half")
        (files / "0000000000000008-Gone.bin.txt").write_bytes(b"a record without its file")
        # this start uses New and One; the cap leaves room for about two of the 1000-byte files beside them
        total = sum(p.stat().st_size for p in files.iterdir() if not p.name.endswith((".new", "Gone.bin.txt")))
        cap = total - 1500
        out = run("made", "0000000000000003", "New.bin", "made", "00000000000000aa", "One.pack.zs", "trim", str(cap))
        left = sorted(p.name for p in files.iterdir())
        check("0000000000000001-Old.bin" not in left and "0000000000000001-Old.bin.txt" not in left,
              "the oldest file this start did not use is kept over the cap: %s" % left)
        check("0000000000000003-New.bin" in left and "00000000000000aa-One.pack.zs" in left and "00000000000000aa-One.pack.zs.txt" in left,
              "a file this start used is removed: %s" % left)
        check(not [n for n in left if n.endswith(".new") or n.startswith("0000000000000008")], "half-written files or lone records: %s" % left)
        check("made files no mod that is on uses now removed" in out, "the trim is not in the log: %s" % out)
        print("ok: modcache: the files a start did not use go oldest first over the cap, those it used stay")
    print("PASS: the merged-file cache")


if __name__ == "__main__":
    main()
