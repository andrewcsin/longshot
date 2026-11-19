"""The byte-level parts of the map-lights feed (host/map_lights_files.c): the game's hash of a name, CRC-32, a SARC archive read and written, a
zstd frame of raw blocks and the resource size table with entries raised or added.

No game file: the archive and the table are invented. A C harness runs the functions; Python checks the results with its own implementations
(zlib's CRC, its own MurmurHash3 and SARC, the zstandard module's decoder, and a table parser).

    python -I -B tests/test_map_lights_files.py [--cxx g++]
"""
import argparse
import os
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

import zstandard

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_MODULES = ["zstandard"]


def c_compiler(cxx):
    """The C compiler beside the C++ one the runner found (tests/run_all.py's {cxx}): clang++ -> clang, g++ -> gcc, c++ -> cc"""
    name = os.path.basename(cxx)
    for a, b in (("clang++", "clang"), ("g++", "gcc"), ("c++", "cc")):
        if name.lower().startswith(a):
            return os.path.join(os.path.dirname(cxx), b + name[len(a):])
    return cxx

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

HARNESS = r'''
#include "map_lights_files.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n + 1);
    if (fread(d, 1, *n, f) != *n) abort();
    fclose(f);
    return d;
}
static void spit(const char *path, const void *d, size_t n) { FILE *f = fopen(path, "wb"); fwrite(d, 1, n, f); fclose(f); }
int main(int argc, char **argv) {
    const char *cmd = argv[1];
    if (!strcmp(cmd, "hash")) {   /* hash <text>... */
        for (int i = 2; i < argc; i++) printf("%u %u\n", ml_murmur3(argv[i], strlen(argv[i])), ml_crc32(argv[i], strlen(argv[i])));
        return 0;
    }
    if (!strcmp(cmd, "sarc")) {   /* sarc <in> <out>: read and write again; sarc-add <in> <out> <name> <file>: one more file, 16-aligned */
        size_t n, k, count;
        uint8_t *d = slurp(argv[2], &n);
        MlSarcFile *files;
        if (!ml_sarc_read(d, n, &files, &count)) { puts("NOT A SARC"); return 1; }
        if (argc > 5) {
            size_t an;
            uint8_t *add = slurp(argv[5], &an);
            files = realloc(files, (count + 1) * sizeof *files);
            files[count].name = strdup(argv[4]), files[count].data = add, files[count].n = an, files[count].align = 16, count++;
        }
        uint8_t *out = ml_sarc_write(files, count, &k);
        if (!out) { puts("WRITE FAILED"); return 1; }
        spit(argv[3], out, k);
        for (size_t i = 0; i < count; i++) printf("%s %u\n", files[i].name, files[i].align);
        return 0;
    }
    if (!strcmp(cmd, "sarc-refuse")) {   /* the archive must not be taken */
        size_t n, count;
        uint8_t *d = slurp(argv[2], &n);
        MlSarcFile *files;
        puts(ml_sarc_read(d, n, &files, &count) ? "TAKEN" : "REFUSED");
        return 0;
    }
    if (!strcmp(cmd, "sarc-dup")) {
        MlSarcFile f[2] = {{strdup("a"), (const uint8_t *)"x", 1, 4}, {strdup("a"), (const uint8_t *)"y", 1, 4}};
        size_t n;
        puts(ml_sarc_write(f, 2, &n) ? "WRITTEN" : "REFUSED");
        return 0;
    }
    if (!strcmp(cmd, "zstd")) {   /* zstd <in> <out> */
        size_t n, k;
        uint8_t *d = slurp(argv[2], &n), *out = ml_zstd_raw(d, n, &k);
        spit(argv[3], out, k);
        return 0;
    }
    if (!strcmp(cmd, "restbl")) {   /* restbl <in> <out> path=size ... */
        size_t n, k;
        uint8_t *d = slurp(argv[2], &n), *out;
        MlSizeEntry w[16];
        char *keep[16];
        int nw = 0;
        for (int i = 4; i < argc; i++) {
            keep[nw] = strdup(argv[i]);
            char *eq = strrchr(keep[nw], '=');
            *eq = 0, w[nw].path = keep[nw], w[nw].size = (uint32_t)strtoul(eq + 1, NULL, 10), nw++;
        }
        unsigned raised, added;
        if (!ml_restbl_edit(d, n, w, (size_t)nw, &out, &k, &raised, &added)) { puts("REFUSED"); return 1; }
        spit(argv[3], out, k);
        printf("%u %u\n", raised, added);
        for (int i = 0; i < nw; i++) printf("%u\n", ml_restbl_get(out, k, w[i].path));
        return 0;
    }
    return 2;
}
'''


def murmur(data):
    c1, c2, h, n = 0xCC9E2D51, 0x1B873593, 0, len(data)
    for i in range(0, n - n % 4, 4):
        k = struct.unpack_from("<I", data, i)[0]
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * c2) & 0xFFFFFFFF
        h ^= k
        h = ((h << 13) | (h >> 19)) & 0xFFFFFFFF
        h = (h * 5 + 0xE6546B64) & 0xFFFFFFFF
    tail, k = data[n - n % 4:], 0
    for i, b in enumerate(tail):
        k |= b << (8 * i)
    if tail:
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * c2) & 0xFFFFFFFF
        h ^= k
    h ^= n
    h ^= h >> 16
    h = (h * 0x85EBCA6B) & 0xFFFFFFFF
    h ^= h >> 13
    h = (h * 0xC2B2AE35) & 0xFFFFFFFF
    return h ^ (h >> 16)


def sarc_hash(name):
    x = 0
    for c in name.encode():
        x = (x * 0x65 + c) & 0xFFFFFFFF
    return x


def make_sarc(files, aligns):
    order = sorted(files, key=lambda n: (sarc_hash(n), n))
    names = b"".join(n.encode() + b"\0" + b"\0" * (-(len(n) + 1) % 4) for n in order)
    names_at = 0x20 + 16 * len(order)
    first = aligns[order[0]]
    data_at = (names_at + 8 + len(names) + first - 1) // first * first
    nodes, blobs, pos, name_off = b"", b"", 0, 0
    for n in order:
        a = aligns[n]
        pad = (-(data_at + pos)) % a
        blobs += b"\0" * pad
        pos += pad
        nodes += struct.pack("<IIII", sarc_hash(n), 0x01000000 | name_off // 4, pos, pos + len(files[n]))
        blobs += files[n]
        pos += len(files[n])
        name_off += len(n.encode()) + 1 + (-(len(n) + 1) % 4)
    total = data_at + len(blobs)
    return (b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, total, data_at, 0x100, 0) + b"SFAT" + struct.pack("<HHI", 0xC, len(order), 0x65) + nodes +
            b"SFNT" + struct.pack("<HH", 8, 0) + names).ljust(data_at, b"\0") + blobs


def read_sarc(b):
    data, n = struct.unpack_from("<I", b, 0x0C)[0], struct.unpack_from("<H", b, 0x14 + 6)[0]
    names = 0x20 + 16 * n + 8
    out, hashes = {}, []
    for i in range(n):
        h, attr, s, e = struct.unpack_from("<IIII", b, 0x20 + 16 * i)
        o = names + (attr & 0xFFFFFF) * 4
        name = b[o:b.index(b"\0", o)].decode()
        assert h == sarc_hash(name)
        hashes.append(h)
        out[name] = (data + s, b[data + s:data + e])
    assert hashes == sorted(hashes), "the nodes are in hash order"
    return out


def table(hashed, named, name_field=160):
    """A resource size table: hashed {crc: size}, named {path: size}"""
    out = b"RESTBL" + struct.pack("<IIII", 1, name_field, len(hashed), len(named))
    for crc in sorted(hashed):
        out += struct.pack("<II", crc, hashed[crc])
    for path in sorted(named):
        out += path.encode().ljust(name_field, b"\0") + struct.pack("<I", named[path])
    return out


def read_table(t):
    name, hashed, named = struct.unpack_from("<III", t, 10)
    assert len(t) == 22 + 8 * hashed + (name + 4) * named
    h = {struct.unpack_from("<I", t, 22 + 8 * i)[0]: struct.unpack_from("<I", t, 26 + 8 * i)[0] for i in range(hashed)}
    keys = [struct.unpack_from("<I", t, 22 + 8 * i)[0] for i in range(hashed)]
    assert keys == sorted(keys) and len(set(keys)) == hashed, "hashed entries ascending"
    base = 22 + 8 * hashed
    n = {t[base + (name + 4) * i:base + (name + 4) * i + name].split(b"\0")[0].decode(): struct.unpack_from("<I", t, base + (name + 4) * i + name)[0] for i in range(named)}
    return h, n


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=None)
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    a.cc = a.cc or c_compiler(a.cxx)
    with tempfile.TemporaryDirectory(prefix="map-lights-files-") as d:
        tmp = Path(d).resolve()
        (tmp / "h.c").write_text(HARNESS, encoding="utf-8")
        exe = tmp / ("h.exe" if os.name == "nt" else "h")
        extra = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
        cmd = [a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-I", str(HOST), str(tmp / "h.c"), str(HOST / "map_lights_files.c"), "-o", str(exe)]
        build = subprocess.run(cmd[:1] + ["-fsanitize=address", "-g"] + cmd[1:], capture_output=True, text=True, **extra)
        if build.returncode:
            build = subprocess.run(cmd, capture_output=True, text=True, **extra)
        if build.returncode:
            raise SystemExit("the harness does not compile:\n" + build.stderr)

        def run(*args):
            r = subprocess.run([str(exe)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            if r.returncode and r.stdout.strip() not in ("REFUSED", "NOT A SARC", "WRITE FAILED"):
                raise SystemExit("the harness failed (%s):\n%s%s" % (args[0], r.stdout, r.stderr))
            return r.stdout.splitlines()

        # ---- the hashes
        words = ["", "a", "ab", "abc", "abcd", "abcde", "Spot", "Point", "Amplifier", "Actor", "InstanceID", "The quick brown fox jumps over the lazy dog", "Banc/GameBancParam/X"]
        for w, line in zip(words, run("hash", *words)):
            m, c = (int(x) for x in line.split())
            check(m == murmur(w.encode()) and c == zlib.crc32(w.encode()), "the hashes of %r: %s" % (w, line))
        check(murmur(b"The quick brown fox jumps over the lazy dog") == 0x2E4FF723, "the reference murmur is MurmurHash3 x86_32 (a known value)")
        # (the names the game's entries use: the enumeration hashes the notes and docs/map-data.md give)
        want = {"Spot": 1420666488, "Point": 3165067330, "Amplifier": 399553389, "Actor": 2517686024, "InstanceID": 2991838308}
        for w, line in zip(words[6:11], run("hash", *words[6:11])):
            check(int(line.split()[0]) == want[w], "the game's hash of " + w)
        check(zlib.crc32(b"123456789") == 0xCBF43926, "zlib's CRC-32 is the usual one")

        # ---- SARC
        files = {"A/one.bgyml": b"1" * 33, "B/two.bgyml": b"22", "C/three.bgyml": b"3" * 1000, "D/four": b"", "E/five.bgyml": bytes(range(200))}
        aligns = {n: 8 for n in files}
        aligns["C/three.bgyml"] = 256
        src = tmp / "a.sarc"
        src.write_bytes(make_sarc(files, aligns))
        out = tmp / "b.sarc"
        lines = run("sarc", src, out)
        check(out.read_bytes() == src.read_bytes(), "an archive read and written again is the same bytes")
        check({l.rsplit(" ", 1)[0]: int(l.rsplit(" ", 1)[1]) for l in lines}["C/three.bgyml"] >= 256, "an alignment is found from the file's place")
        add = tmp / "extra.bin"
        add.write_bytes(b"new" * 11)
        out2 = tmp / "c.sarc"
        run("sarc", src, out2, "Z/new.bgyml", add)
        got = read_sarc(out2.read_bytes())
        check(set(got) == set(files) | {"Z/new.bgyml"} and all(got[n][1] == files[n] for n in files) and got["Z/new.bgyml"][1] == b"new" * 11, "a file added: all the others as they were")
        check(got["Z/new.bgyml"][0] % 16 == 0 and got["C/three.bgyml"][0] % 256 == 0, "each file starts where its alignment says")
        check(run("sarc-dup") == ["REFUSED"], "two files of one name are refused")
        for cut in (0, 10, 0x20, 0x30, len(src.read_bytes()) - 1):
            bad = tmp / "bad.sarc"
            bad.write_bytes(src.read_bytes()[:cut])
            check(run("sarc-refuse", bad) == ["REFUSED"], "an archive cut to %d bytes is refused" % cut)
        lie = bytearray(src.read_bytes())
        struct.pack_into("<I", lie, 0x20 + 12, 0x7FFFFFFF)   # (the first file ends beyond the archive)
        bad.write_bytes(bytes(lie))
        check(run("sarc-refuse", bad) == ["REFUSED"], "a file that ends outside the archive is refused")

        # ---- zstd, raw blocks
        zd = zstandard.ZstdDecompressor()
        for size in (0, 1, 1000, 131072, 131073, 300000):
            data = bytes((i * 7) & 255 for i in range(size))
            (tmp / "z.in").write_bytes(data)
            run("zstd", tmp / "z.in", tmp / "z.out")
            frame = (tmp / "z.out").read_bytes()
            check(frame[:4] == bytes.fromhex("28b52ffd") and struct.unpack_from("<I", frame, 6)[0] == size, "the frame's header states %d bytes" % size)
            check(zd.decompress(frame) == data and zstandard.get_frame_parameters(frame).content_size == size, "a raw-block frame of %d bytes decodes" % size)

        # ---- the resource size table
        crc = lambda p: zlib.crc32(p.encode())
        paths = ["System/GameGraphics/A/x.bgyml", "System/GameGraphics/A/y.bgyml", "Pack/Thing.pack", "B/z.bgyml"]
        hashed = {crc(p): 1000 * (i + 1) for i, p in enumerate(paths)}
        hashed[7] = 5
        hashed[0xFFFFFFF0] = 9
        named = {"Tex/Big.bntx": 4000, "Tex/Other.bntx": 100}
        (tmp / "t.in").write_bytes(table(hashed, named))
        lines = run("restbl", tmp / "t.in", tmp / "t.out",
                    "System/GameGraphics/A/x.bgyml=5000",          # (raised)
                    "System/GameGraphics/A/y.bgyml=10",            # (the table's is larger: stays)
                    "Pack/Thing.pack.zs=9000",                      # (".zs" is not part of the key)
                    "New/File.bgyml=777", "New/Other.bgyml=888", "New/File.bgyml=999",   # (two new, one asked twice: the larger)
                    "Tex/Big.bntx=5000", "Tex/Other.bntx=50")      # (named entries)
        h, n = read_table((tmp / "t.out").read_bytes())
        check(lines[0] == "3 2" or lines[0].split()[1] == "2", "counts of entries raised and added: " + lines[0])
        check(h[crc(paths[0])] == 5000 and h[crc(paths[1])] == 2000 and h[crc(paths[2])] == 9000 and h[crc(paths[3])] == 4000, "raised, kept, raised under the name without .zs, untouched")
        check(h[crc("New/File.bgyml")] == 999 and h[crc("New/Other.bgyml")] == 888 and h[7] == 5 and h[0xFFFFFFF0] == 9, "new entries added by the CRC of the path; the others as they were")
        check(n == {"Tex/Big.bntx": 5000, "Tex/Other.bntx": 100}, "named entries raised in place, never lowered: %r" % n)
        check(len(h) == len(hashed) + 2, "two entries more")
        check([int(x) for x in lines[1:]] == [5000, 2000, 9000, 999, 888, 999, 5000, 100], "ml_restbl_get gives the sizes: %r" % lines[1:])
        bad = tmp / "bad.tbl"
        bad.write_bytes(b"RESTBL" + b"\0" * 10)
        check(run("restbl", bad, tmp / "x", "a=1") == ["REFUSED"], "a table that is none is refused")
        unsorted = bytearray(table({1: 1, 2: 2}, {}))
        unsorted[22:26], unsorted[30:34] = unsorted[30:34], unsorted[22:26]
        bad.write_bytes(bytes(unsorted))
        check(run("restbl", bad, tmp / "x", "a=1") == ["REFUSED"], "a table out of order is refused")
    print("PASS: MurmurHash3 and CRC-32 match, a SARC archive is read and written (alignments, the added file, refusals), raw-block frames decode, "
          "and the size table's entries are raised, kept and added by the CRC of the path")


if __name__ == "__main__":
    main()
