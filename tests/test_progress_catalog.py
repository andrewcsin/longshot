"""The Progress page's catalog of the game's saved flags (host/oot_progress_catalog.c): GameDataList read, the flags named.

No game file: a GameDataList is made here in both byte orders (a Data dictionary of Bool, Int, Enum and Bool64bitKey
lists of dictionaries with Hash, SaveFileIndex and ResetTypeValue; an Enum's RawValues), with made-up names. Checked:
only a slot's save's flags are kept (SaveFileIndex 0), a temporary one (reset bit 1 or 32) is not "kept", an Enum's
values are its RawValues' hashes and names, a Bool64bitKey's 64-bit id is found by its kind, and the names in a file's
text name the flags whole, by a part between dots, and (an Enum) as Step_ and a beginning of the text; MurmurHash3 matches
the game's (PlayerStatus.Life is 0x31ab5580, as host/game code has it). The file cut at every length, and one that is not
BYML, is refused or read without reading past its end (the harness is built with -fsanitize=address where the compiler
has it).

    python -I -B tests/test_progress_catalog.py [--cc gcc]
"""
import argparse
import os
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"


class U64(int):
    """A BYML uint64 (0xd5), its 8 bytes at an offset"""


def murmur3(data):
    c1, c2, h, n = 0xcc9e2d51, 0x1b873593, 0, len(data)
    rot = lambda x, r: ((x << r) | (x >> (32 - r))) & 0xffffffff
    for i in range(0, n - n % 4, 4):
        k = rot(int.from_bytes(data[i:i + 4], "little") * c1 & 0xffffffff, 15) * c2 & 0xffffffff
        h = (rot(h ^ k, 13) * 5 + 0xe6546b64) & 0xffffffff
    t = data[n - n % 4:]
    if t:
        k = int.from_bytes(t, "little")
        h ^= rot(k * c1 & 0xffffffff, 15) * c2 & 0xffffffff
    h ^= n
    for s, m in ((16, 0x85ebca6b), (13, 0xc2b2ae35)):
        h = (h ^ (h >> s)) * m & 0xffffffff
    return h ^ (h >> 16)


def byml(root, be):
    """A BYML (version 7) of dicts, lists, strings, ints (0xd1), U64s (0xd5) and bools"""
    e = ">" if be else "<"
    keys, strs = set(), set()

    def gather(v):
        if isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                gather(x)
        elif isinstance(v, list):
            for x in v:
                gather(x)
        elif isinstance(v, str):
            strs.add(v)
    gather(root)
    keys, strs = sorted(keys), sorted(strs)

    def table(words):
        head = 4 + 4 * (len(words) + 1)
        offs, body = [], b""
        for w in words:
            offs.append(head + len(body))
            body += w.encode() + b"\0"
        offs.append(head + len(body))
        t = struct.pack(e + "I", (0xc2 << 24 | len(words)) if be else (len(words) << 8 | 0xc2))
        t += b"".join(struct.pack(e + "I", o) for o in offs) + body
        return t + b"\0" * (-len(t) % 4)
    out = bytearray(16)
    key_at = len(out)
    out += table(keys)
    str_at = len(out)
    out += table(strs)

    def head(t, n):
        return struct.pack(e + "I", (t << 24 | n) if be else (n << 8 | t))

    def word(v):
        """(type, the 4-byte word): a container or a U64 written first"""
        if isinstance(v, (dict, list)):
            return (0xc1 if isinstance(v, dict) else 0xc0), emit(v)
        if isinstance(v, U64):
            at = len(out)
            out.extend(struct.pack(e + "Q", int(v)))
            return 0xd5, at
        if isinstance(v, bool):
            return 0xd0, int(v)
        if isinstance(v, str):
            return 0xa0, strs.index(v)
        return 0xd1, v & 0xffffffff

    def emit(v):
        if isinstance(v, dict):
            items = sorted(v.items(), key=lambda kv: keys.index(kv[0]))
            words = [(keys.index(k), *word(x)) for k, x in items]
            at = len(out)
            out.extend(head(0xc1, len(words)))
            for ki, t, w in words:
                out.extend(struct.pack(e + "I", (ki << 8 | t) if be else (t << 24 | ki)) + struct.pack(e + "I", w))
            return at
        words = [word(x) for x in v]
        at = len(out)
        out.extend(head(0xc0, len(words)) + bytes(t for t, _ in words) + b"\0" * (-len(words) % 4))
        for _, w in words:
            out.extend(struct.pack(e + "I", w))
        return at
    root_at = emit(root)
    out[0:16] = (b"BY" if be else b"YB") + struct.pack(e + "H", 7) + struct.pack(e + "III", key_at, str_at, root_at)
    return bytes(out)


def flag(name, save=0, reset=8, **more):
    return {"Hash": murmur3(name.encode()), "SaveFileIndex": save, "ResetTypeValue": reset, **more}


GDL = {"Data": {
    "Bool": [flag("Test_Room01_Clear"), flag("HavePlayedEvent.Dm_Test_0010"), flag("Test_Song_Missed", reset=9),
             flag("Test_Talk_Done", reset=33), flag("Test_Option", save=1), flag("Test_NotSaved", save=-1),
             flag("Test_Unnamed_Flag")],
    "Int": [flag("Test_Counter")],
    "Enum": [flag("Step_ChapterA", RawValues=["NotReady", "Ready", "DefeatBoss", "Complete"])],
    "Bool64bitKey": [{"Hash": U64(0xbb5ea265515c11c0), "SaveFileIndex": 0, "ResetTypeValue": 24}],
    "Float": [flag("Test_Float_Ignored")],
}, "MetaData": {"FormatVersion": 1}}

TEXT = (b"\x01junk Test_Room01_Clear\0xx HavePlayedEvent.Dm_Test_0010 ChapterA_IsAfter_Step01_Exp "
        b"Test_Counter[3] Test_Option Test_Song_Missed abc")

HARNESS = r"""
#include "oot_progress.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int failed;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

static int find(const ProgressCatalog *c, int kind, const char *name) {
    return progress_catalog_find(c, kind, progress_hash(name, strlen(name)));
}

static void one(const unsigned char *d, size_t n) {
    ProgressCatalog c = {0};
    CHECK(progress_catalog_read(&c, d, n) == 1);
    CHECK(c.nflags == 8);   /* (5 Bools of a slot's save, an Int, an Enum, a Bool64bitKey; the Float's kind not read) */
    CHECK(find(&c, PROGRESS_BOOL, "Test_Option") < 0 && find(&c, PROGRESS_BOOL, "Test_NotSaved") < 0);
    const int room = find(&c, PROGRESS_BOOL, "Test_Room01_Clear");
    CHECK(room >= 0 && c.flags[room].kept && c.flags[room].reset == 8 && c.flags[room].chapter == -1);
    CHECK(find(&c, PROGRESS_INT, "Test_Room01_Clear") < 0);   /* (a kind's own) */
    const int song = find(&c, PROGRESS_BOOL, "Test_Song_Missed"), talk = find(&c, PROGRESS_BOOL, "Test_Talk_Done");
    CHECK(song >= 0 && !c.flags[song].kept && talk >= 0 && !c.flags[talk].kept);
    const int chest = progress_catalog_find(&c, PROGRESS_BOOL64, 0xbb5ea265515c11c0ull);
    CHECK(chest >= 0 && c.flags[chest].kept && c.flags[chest].reset == 24);
    CHECK(progress_catalog_find(&c, PROGRESS_BOOL, 0xbb5ea265515c11c0ull) < 0);
    const int step = find(&c, PROGRESS_ENUM, "Step_ChapterA");
    CHECK(step >= 0 && c.flags[step].chapter == 0 && c.nchapters == 1 && c.nvalues == 4);
    if (step >= 0 && c.nchapters == 1) {
        const ProgressEnum *e = &c.chapters[0];
        CHECK(e->flag == (unsigned)step && e->count == 4);
        CHECK(!strcmp(c.text + c.values[e->first + 2].name, "DefeatBoss"));
        CHECK(c.values[e->first].hash == 1471695344u);   /* (NotReady, as the game's Enum stores it) */
    }
    CHECK(c.named == 0 && !*progress_flag_name(&c, &c.flags[room]));
    const int got = progress_catalog_name(&c, TEXT, sizeof TEXT - 1);
    CHECK(got == 5);   /* (Room01_Clear, the event whole, the Int by a part, the chapter, the missed song; Test_Option is
                          the option file's) */
    CHECK(!strcmp(progress_flag_name(&c, &c.flags[room]), "Test_Room01_Clear"));
    CHECK(!strcmp(progress_flag_name(&c, &c.flags[find(&c, PROGRESS_BOOL, "HavePlayedEvent.Dm_Test_0010")]),
                  "HavePlayedEvent.Dm_Test_0010"));
    CHECK(!strcmp(progress_flag_name(&c, &c.flags[find(&c, PROGRESS_INT, "Test_Counter")]), "Test_Counter"));
    CHECK(!strcmp(progress_flag_name(&c, &c.flags[step]), "Step_ChapterA"));
    CHECK(!*progress_flag_name(&c, &c.flags[find(&c, PROGRESS_BOOL, "Test_Unnamed_Flag")]));
    CHECK(progress_catalog_name(&c, TEXT, sizeof TEXT - 1) == 0);   /* (named once) */
    progress_catalog_free(&c);
    CHECK(c.nflags == 0 && !c.flags);
}

int main(void) {
    CHECK(progress_hash("PlayerStatus.Life", 17) == 0x31ab5580u);
    CHECK(progress_hash("", 0) == 0 && progress_hash("abc", 3) == 0xb3dd93fau);
    one(GDL_LE, sizeof GDL_LE);
    one(GDL_BE, sizeof GDL_BE);
    ProgressCatalog c = {0};
    CHECK(progress_catalog_read(&c, (const unsigned char *)"not a list of flags", 19) == 0 && c.nflags == 0);
    for (int be = 0; be < 2; be++) {   /* (cut at every length: refused, or read within its bytes) */
        const unsigned char *d = be ? GDL_BE : GDL_LE;
        const size_t n = be ? sizeof GDL_BE : sizeof GDL_LE;
        for (size_t k = 0; k < n; k++) {
            unsigned char *cut = malloc(k ? k : 1);
            memcpy(cut, d, k);
            if (progress_catalog_read(&c, cut, k)) CHECK(c.nflags <= 8);
            progress_catalog_name(&c, cut, k);
            progress_catalog_free(&c);
            free(cut);
        }
    }
    if (!failed) puts("ok");
    return failed;
}
"""


def c_array(name, data):
    return "static const unsigned char %s[] = {%s};\n" % (name, ",".join(str(b) for b in data))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    if murmur3(b"PlayerStatus.Life") != 0x31ab5580:
        raise SystemExit("the test's own MurmurHash3 is wrong")
    data = c_array("GDL_LE", byml(GDL, 0)) + c_array("GDL_BE", byml(GDL, 1)) + c_array("TEXT", TEXT + b"\0")
    with tempfile.TemporaryDirectory(prefix="progress-catalog-") as tmp:
        root_dir = Path(tmp).resolve()
        src, exe = root_dir / "progress_test.c", root_dir / "progress_test"
        src.write_text(data + HARNESS, encoding="utf-8")
        windows = os.name == "nt"
        extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if windows else {}
        base = [a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(HOST), str(src),
                str(HOST / "oot_progress_catalog.c"), "-o", str(exe)]
        build = subprocess.run(base[:1] + ["-fsanitize=address", "-g"] + base[1:], capture_output=True, **extra)
        if build.returncode:   # (no sanitizer on this compiler: the plain build)
            build = subprocess.run(base, **extra)
            if build.returncode:
                raise SystemExit("the harness did not build")
        run = subprocess.run([str(exe)], capture_output=True, text=True, **extra)
        print(run.stdout, end="")
        if run.returncode or run.stdout.strip() != "ok":
            raise SystemExit("test_progress_catalog: failed\n" + run.stderr[-2000:])


if __name__ == "__main__":
    main()
