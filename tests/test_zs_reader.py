"""host/hos_zstd.c's reader of the game's .zs files (hos_zs_reader_open, hos_zs_reader_read): the whole-file decode with the dictionary a
frame's header names, which host/oot_coop.c hands to co-op's list of story scenes (host/coop_scenes.h) as the RomFS reader's decoder.

The game keeps its dictionaries in one pack (Pack/ZsDic.pack.zs: a SARC of dictionaries, itself a plain zstd frame); every other .zs
file is a frame made with one of them, or none. Made here with python-zstandard (no game data), compiled with the vendored zstd
decoder as the host builds it:

- a pack of two trained dictionaries opens; a file made with either decodes to its original, a file made with none too, a file of
  two frames in one, a frame whose content size is not in its header, an empty frame and a large one;
- refused (0, nothing allocated left): a frame made with a dictionary the pack does not hold, a frame cut short or damaged, bytes
  that are no frame, a frame that claims more content than the reader's bound (256 MiB) however small the file;
- a pack that is no frame, a SARC whose nodes lie outside it, no dictionaries at all (open with nothing: frames without one still
  decode), and more dictionaries than the reader keeps all open or refuse cleanly, never read outside the pack;
- the reader frees every dictionary it made (AddressSanitizer).

    python -I -B tests/test_zs_reader.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

import zstandard

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_native_zstd import ENV_ON_H, HOS_H, SOURCES, ZSTD   # noqa: E402  (the same stand-in for hos.h and the same decoder sources)

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
CAP = 256 << 20


def samples(seed, n=400):
    rng = random.Random(seed)
    words = ["".join(rng.choice("etaoinshrdlucmfw") for _ in range(rng.randint(3, 10))) for _ in range(300)]
    return [(" ".join(rng.choice(words) for _ in range(rng.randint(8, 40))) + "\n").encode() for _ in range(n)]


def text(seed, size):
    rng = random.Random(seed)
    words = ["".join(rng.choice("etaoinshrdlucmfw") for _ in range(rng.randint(3, 10))) for _ in range(300)]
    out = bytearray()
    while len(out) < size:
        out += (" ".join(rng.choice(words) for _ in range(rng.randint(8, 40))) + "\n").encode()
    return bytes(out[:size])


def sarc(blobs):
    """a SARC (little endian) of unnamed-looking files: header, SFAT with one node each, SFNT, data"""
    count = len(blobs)
    names = [("dict%d.zsdic" % i).encode() + b"\0" for i in range(count)]
    names = [n + b"\0" * (-len(n) % 4) for n in names]
    sfat = b"SFAT" + struct.pack("<HHI", 12, count, 0x65)
    offset, data_at = 0, 0
    nodes = b""
    name_at = 0
    data = b""
    for i, blob in enumerate(blobs):
        pad = -len(data) % 8
        data += b"\0" * pad
        nodes += struct.pack("<IIII", 0x1000 + i, 0x01000000 | (name_at // 4), len(data), len(data) + len(blob))
        data += blob
        name_at += len(names[i])
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0) + b"".join(names)
    header_size = 0x14
    data_start = header_size + len(sfat) + len(nodes) + len(sfnt)
    data_start += -data_start % 0x20
    total = data_start + len(data)
    head = b"SARC" + struct.pack("<HHIIHH", header_size, 0xFEFF, total, data_start, 0x100, 0)
    body = head + sfat + nodes + sfnt
    return body + b"\0" * (data_start - len(body)) + data


def case_file(directory, name, data):
    path = directory / name
    path.write_bytes(data)
    return path


def build(directory):
    """the pack and the cases: (input file, expected output file or None for a refusal)"""
    d1 = zstandard.train_dictionary(2048, samples(1))
    d2 = zstandard.train_dictionary(2048, samples(2))
    d3 = zstandard.train_dictionary(2048, samples(3))
    assert len({d1.dict_id(), d2.dict_id(), d3.dict_id()}) == 3
    pack_plain = sarc([d1.as_bytes(), d2.as_bytes()])
    pack = zstandard.ZstdCompressor(level=3).compress(pack_plain)
    case_file(directory, "pack.zs", pack)

    def c(data, **kw):
        return zstandard.ZstdCompressor(level=3, **kw).compress(data)

    t1, t2, t3 = text(11, 30000), text(12, 90000), text(13, 4000)
    cases = []

    def good(name, frame, content):
        cases.append((case_file(directory, name, frame), case_file(directory, name + ".want", content)))

    def bad(name, frame):
        cases.append((case_file(directory, name, frame), None))

    good("dict1.zs", c(t1, dict_data=d1), t1)
    good("dict2.zs", c(t2, dict_data=d2), t2)
    good("plain.zs", c(t3), t3)
    good("two-frames.zs", c(t1, dict_data=d1) + c(t3), t1 + t3)
    good("no-size.zs", c(t2, dict_data=d2, write_content_size=False), t2)
    good("empty.zs", c(b""), b"")
    big = text(14, 20 << 20)
    good("large.zs", c(big, dict_data=d1), big)
    skippable = struct.pack("<II", 0x184D2A50, 5) + b"hello"
    good("skippable.zs", skippable + c(t3), t3)
    bad("unknown-dict.zs", c(t1, dict_data=d3))
    whole = c(t2, dict_data=d2)
    bad("cut.zs", whole[:len(whole) // 2])
    bad("cut-header.zs", whole[:6])
    broken = bytearray(c(t1, dict_data=d1, write_checksum=True))
    broken[len(broken) // 2] ^= 0xff
    bad("damaged.zs", bytes(broken))
    bad("not-a-frame.zs", b"this is no zstd frame at all, only text")
    bad("zero-bytes.zs", b"")
    # a frame that claims 1 TiB of content in a 20-byte file: refused without allocating it
    claim = struct.pack("<I", 0xFD2FB528) + bytes([0xE0]) + struct.pack("<Q", 1 << 40) + b"\x01\x00\x00"   # (single segment, an 8 byte content size)
    bad("claims-a-terabyte.zs", claim)
    # a frame that claims just past the reader's bound
    over = struct.pack("<I", 0xFD2FB528) + bytes([0xE0]) + struct.pack("<Q", CAP + 1) + b"\x01\x00\x00"
    bad("claims-over-bound.zs", over)
    return pack, pack_plain, cases


def hostile_packs(directory, pack_plain):
    """packs (as zstd frames) the reader must refuse: (file, whether open must succeed)"""
    comp = zstandard.ZstdCompressor(level=3)
    out = []

    def pack(name, data, ok):
        out.append((case_file(directory, name, comp.compress(data)), ok))

    pack("pack-not-sarc.zs", b"this is not a SARC" * 10, False)
    pack("pack-cut.zs", pack_plain[:40], False)
    broken = bytearray(pack_plain)
    node = 0x14 + 12   # the first node's data range, pointed far outside the pack
    struct.pack_into("<II", broken, node + 8, 0x7ffffff0, 0x7fffffff)
    pack("pack-outside.zs", bytes(broken), False)
    broken = bytearray(pack_plain)
    struct.pack_into("<I", broken, 12, 0x7ffffff0)   # the data offset outside
    pack("pack-data-outside.zs", bytes(broken), False)
    broken = bytearray(pack_plain)
    struct.pack_into("<H", broken, 0x14 + 6, 60000)   # a count of nodes the pack cannot hold
    pack("pack-count.zs", bytes(broken), False)
    junk = sarc([b"not a dictionary at all, too short for one"])
    pack("pack-junk-dict.zs", junk, True)               # a blob that is no dictionary is skipped; the reader opens with the others
    many = sarc([b"x" * 64 for _ in range(200)])
    pack("pack-many.zs", many, True)                    # more than the reader keeps: it keeps what it can and still opens
    pack("pack-empty.zs", sarc([]), True)
    out.append((case_file(directory, "pack-garbage.zs", b"\xff" * 100), False))
    return out


FIXTURE = r'''
#include <stdio.h>
#include <stdarg.h>
#include "hos.h"
uint8_t *zs_mem;
void zs_mark(const void *p, size_t n) { (void)p, (void)n; }
int hos_vcore_away(void) { return 0; }
void hos_vcore_back(void) {}
void hos_log(const char *fmt, ...) { (void)fmt; }
#include "hos_zstd.c"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *b = malloc(*n ? *n : 1);
    if (*n && fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

/* usage: reader <pack.zs> <case count> (<input> <want or "-">)... <hostile count> (<pack> <opens 0|1>)... */
int main(int argc, char **argv) {
    (void)argc;
    int at = 1;
    size_t pn;
    uint8_t *pack = slurp(argv[at++], &pn);
    HosZsReader *r = hos_zs_reader_open(pack, pn);
    CHECK(r != NULL);
    const int cases = atoi(argv[at++]);
    for (int i = 0; i < cases; i++) {
        size_t in_n, want_n = 0;
        uint8_t *in = slurp(argv[at++], &in_n), *want = NULL, *out = NULL;
        const char *want_path = argv[at++];
        size_t out_n = 123;
        const int ok = hos_zs_reader_read(r, in, in_n, &out, &out_n);
        if (strcmp(want_path, "-")) {
            want = slurp(want_path, &want_n);
            CHECK(ok == 1 && out_n == want_n && out && !memcmp(out, want, want_n));
            if (!(ok == 1 && out_n == want_n)) fprintf(stderr, "  case %s: ok %d, %zu bytes, wanted %zu\n", want_path, ok, out_n, want_n);
        } else {
            CHECK(ok == 0 && !out);
        }
        free(out), free(want), free(in);
    }
    /* the reader answers the same twice, and for several files in turn */
    {
        size_t in_n;
        uint8_t *in = slurp(argv[2 + 1], &in_n), *a = NULL, *b = NULL;
        size_t an, bn;
        CHECK(hos_zs_reader_read(r, in, in_n, &a, &an) == 1 && hos_zs_reader_read(r, in, in_n, &b, &bn) == 1 && an == bn && !memcmp(a, b, an));
        free(a), free(b), free(in);
    }
    CHECK(hos_zs_reader_read(NULL, (const uint8_t *)"x", 1, &(uint8_t *){NULL}, &(size_t){0}) == 0);
    CHECK(hos_zs_reader_read(r, NULL, 10, &(uint8_t *){NULL}, &(size_t){0}) == 0);
    hos_zs_reader_close(r);
    hos_zs_reader_close(NULL);
    free(pack);
    const int hostile = atoi(argv[at++]);
    for (int i = 0; i < hostile; i++) {
        size_t n;
        uint8_t *p = slurp(argv[at++], &n);
        const int must = atoi(argv[at++]);
        HosZsReader *h = hos_zs_reader_open(p, n);
        CHECK(!h == !must);
        hos_zs_reader_close(h);
        free(p);
    }
    HosZsReader *none = hos_zs_reader_open(NULL, 0);   /* no dictionaries: frames made without one still decode */
    CHECK(none != NULL);
    {
        size_t n;
        uint8_t *in = slurp(argv[at++], &n), *out = NULL;
        size_t out_n = 0;
        CHECK(hos_zs_reader_read(none, in, n, &out, &out_n) == 1 && out_n > 0);
        free(out), free(in);
    }
    hos_zs_reader_close(none);
    printf("zs reader: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-zs-reader-") as temp:
        temp = Path(temp)
        pack, pack_plain, cases = build(temp)
        hostile = hostile_packs(temp, pack_plain)
        src = temp / "fixture"
        src.mkdir()
        (src / "hos.h").write_text(HOS_H, encoding="utf-8")
        (src / "hos_zstd.c").write_text((ROOT / "host/hos_zstd.c").read_text(encoding="utf-8"), encoding="utf-8")   # (beside the stand-in hos.h: quotes look there first)
        (src / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = temp / "zs_reader.exe"
        flags = ["-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ZSTD)]
        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
        for i, extra in enumerate(tries):
            objs = []
            ok = True
            for k, f in enumerate(SOURCES):
                o = temp / ("z%d_%d.o" % (i, k))
                r = subprocess.run([args.cc, "-c", str(ZSTD / f), "-o", str(o), "-w", "-O1"] + flags + extra, capture_output=True, text=True, timeout=600)
                ok = ok and r.returncode == 0
                objs.append(str(o))
            if ok:
                r = subprocess.run([args.cc, "-std=gnu11", "-O1", "-g", "-include", str(ENV_ON_H), "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                    "-I", str(src), str(src / "fixture.c"), "-o", str(exe)] + flags + extra + objs, capture_output=True, text=True, timeout=600)
            if ok and r.returncode == 0:
                print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
                break
            if i + 1 == len(tries):
                print(r.stdout + r.stderr)
                print("FAIL: the fixture does not compile")
                return 1
        argv = [str(exe), str(temp / "pack.zs"), str(len(cases))]
        for frame, want in cases:
            argv += [str(frame), str(want) if want else "-"]
        argv += [str(len(hostile))]
        for path, ok in hostile:
            argv += [str(path), "1" if ok else "0"]
        argv += [str(temp / "plain.zs")]
        r = subprocess.run(argv, capture_output=True, text=True, timeout=600, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=1"))
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: the reader fixture exited %d" % r.returncode)
            return 1
    print("zs reader: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
