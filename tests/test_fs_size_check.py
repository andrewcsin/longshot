"""Game-free: a game file bigger than its size-table entry, or one the table lists that is not there, is named in the log
(host/fs_sizes.c, called by host/nn_fs.c OpenFile; #1499, #1761).

The game sizes the buffer it loads a file into from its entry in the resource size table, drops a file bigger than that, and
aborts when an actor needs it, as it does for a file that is missing. Nothing said which file. host/fs_sizes.c, host/zs.c and
host/restbl.c as they are, with zstd's decoder, over a made-up RomFS in a temporary folder (no game data), opened as OpenFile
opens files:

- the table read is the one the game was served (OpenFile's host path for it, here another file than the RomFS's own), once,
  however often the game opens it;
- a .zs file whose frame states more than its entry: named once, with its size and entry, however often it is opened; one that
  fits, one the table does not list, a .mc file, a file opened before the table and a file of another mount: nothing;
- a file that is not .zs: its own size, against a named entry;
- a .zs file's size from the game's own reads of its start (host/fs_sizes.c hos_fs_sizes_read, which nn_fs.c read_at
  calls with the handle's held bytes): checked when the reads hold its header from the first byte on, however they are
  split (10 + 8 bytes of an 18-byte header, a read at 6 before the one at 0, a gap filled last), not before, and not at
  all when a byte of it is never read; a whole file shorter than 18 bytes is a whole header;
- a listed .zs file not found: named, the first 20 only, and one line when a 21st is not found (none for exactly 20); a
  listed file that is not .zs, and a file the table does not list, not found: nothing (normal play asks for many files
  that are not there);
- a table that cannot be read: said, and nothing held to it.

python -I -B tests/test_fs_size_check.py [--cc gcc]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
TABLE = "System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs"
WARN = 1   # (HOS_LOG_WARN)

MAIN = r'''#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
void hos_log_at(int level, const char *f, ...) {
    va_list ap; va_start(ap, f); printf("log%d: ", level); vprintf(f, ap); printf("\n"); va_end(ap);
}
const char *hos_romfs_dir;
#ifndef _WIN32
/* files as stdio streams: what fs_sizes.c's reads see of a handle OpenFile opened */
BOOL ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, OVERLAPPED *ov) {
    FILE *f = (FILE *)h;
    fseek(f, ov ? (long)ov->Offset : 0, SEEK_SET);
    *got = (DWORD)fread(buf, 1, n, f);
    return TRUE;
}
BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER *size) {
    FILE *f = (FILE *)h;
    fseek(f, 0, SEEK_END);
    size->QuadPart = ftell(f);
    return TRUE;
}
BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) { (void)flags; return rename(from, to) == 0; }
#else
/* FS_WIDE is copied from nn_fs.c so the fixture uses OpenFile's actual path conversion. */
FS_WIDE
#endif
void hos_fs_sizes_opened(const char *guest, const char *host, HANDLE h);
void hos_fs_sizes_missing(const char *guest);
void hos_fs_sizes_read(const char *guest, uint8_t held[18], uint32_t *mask, int64_t off, const void *bytes, size_t n);
/* n bytes at off of an open file, as read_at's ReadFile reads them */
static size_t read_part(HANDLE h, long off, void *buf, size_t n) {
#ifdef _WIN32
    DWORD got = 0; OVERLAPPED ov = {0};
    ov.Offset = (DWORD)off;
    return ReadFile(h, buf, (DWORD)n, &got, &ov) ? got : 0;
#else
    FILE *f = (FILE *)h;
    fseek(f, off, SEEK_SET);
    return fread(buf, 1, n, f);
#endif
}
/* each argument: "open <guest>" (the host file: the RomFS's, read as the game reads a frame's start: 18 bytes at 0),
   "served <guest>=<host>" (that host file), "reads <guest>|<off>+<n>,..." (the RomFS's file, read in those parts, each said
   after it as "read <off>+<n>"), "missing <guest>" */
static int fixture(int argc, char **argv) {
#ifdef _WIN32
    static char romfs[4096];
    wchar_t wromfs[4096];
    if (!GetEnvironmentVariableW(L"TEST_ROMFS", wromfs, 4096) ||
        !WideCharToMultiByte(CP_UTF8, 0, wromfs, -1, romfs, sizeof romfs, NULL, NULL)) return 1;
    hos_romfs_dir = romfs;
#else
    hos_romfs_dir = getenv("TEST_ROMFS");
#endif
    for (int i = 1; i < argc; i++) {
        char guest[1024], host[2048];
        if (!strncmp(argv[i], "missing ", 8)) {
            hos_fs_sizes_missing(argv[i] + 8);
            continue;
        }
        const int served = !strncmp(argv[i], "served ", 7), reads = !strncmp(argv[i], "reads ", 6);
        char parts[512] = "0+18";
        snprintf(guest, sizeof guest, "%s", argv[i] + (served ? 7 : reads ? 6 : 5));
        char *bar = reads ? strchr(guest, '|') : NULL;
        if (bar) {
            *bar = 0;
            snprintf(parts, sizeof parts, "%s", bar + 1);
        }
        char *eq = served ? strchr(guest, '=') : NULL;
        if (eq) {
            *eq = 0;
            snprintf(host, sizeof host, "%s", eq + 1);
        } else {
            snprintf(host, sizeof host, "%s/%s", hos_romfs_dir, strchr(guest, '/') + 1);
            for (char *p = host; *p; p++) if (*p == '/') *p = '\\';   /* (OpenFile's host paths have '\') */
        }
        char path[2048];
        snprintf(path, sizeof path, "%s", host);
#ifdef _WIN32
        HANDLE h = CreateFileW(fs_wide(path, (wchar_t[2056]){0}, 2056), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) { printf("cannot open %s\n", path); return 1; }
#else
        for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
        FILE *f = fopen(path, "rb");
        if (!f) { printf("cannot open %s\n", path); return 1; }
        HANDLE h = (HANDLE)f;
#endif
        hos_fs_sizes_opened(guest, host, h);
        uint8_t held[18] = {0};   /* (the handle's, zeroed at the open, as nn_fs.c's Handle keeps them) */
        uint32_t mask = 0;
        for (char *p = parts; *p;) {
            const long off = strtol(p, &p, 10);
            const size_t n = (size_t)strtoul(p + 1, &p, 10);
            unsigned char buf[256];
            const size_t got = read_part(h, off, buf, n < sizeof buf ? n : sizeof buf);
            hos_fs_sizes_read(guest, held, &mask, off, buf, got);
            if (reads) printf("read %ld+%zu\n", off, n);
            if (*p == ',') p++;
        }
#ifdef _WIN32
        CloseHandle(h);
#else
        fclose(f);
#endif
    }
    return 0;
}
#ifdef _WIN32
int wmain(int argc, wchar_t **wargv) {
    char **argv = calloc((size_t)argc, sizeof *argv);
    if (!argv) return 1;
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        argv[i] = malloc((size_t)n);
        if (!argv[i] || !WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL)) return 1;
    }
    int result = fixture(argc, argv);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return fixture(argc, argv); }
#endif
'''

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO, HOS_LOG_DEBUG, HOS_LOG_TRACE };\n"
         "void hos_log_at(int level, const char *f, ...);\n")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def frame(data):
    """data as a zstd frame of raw blocks, stating its size (as host/zs.c hos_zs_write writes; no zstandard needed)"""
    out = struct.pack("<IBBI", 0xFD2FB528, 0x80, 7 << 3, len(data))
    at = 0
    while True:
        k = min(len(data) - at, 131072)
        out += ((k << 3) | (at + k == len(data))).to_bytes(3, "little") + data[at:at + k]
        at += k
        if at == len(data):
            return out


def frame18(data):
    """data as a zstd frame whose header is a header's most, 18 bytes: a window byte, a 4-byte dictionary id (the game's
    files name the dictionary they were made with; the stated size is read without it) and an 8-byte size"""
    out = struct.pack("<IBBIQ", 0xFD2FB528, 0xC3, 7 << 3, 0x1234, len(data))
    return out + ((len(data) << 3) | 1).to_bytes(3, "little") + data


def restbl(hashed, named):
    """a size table as the game's: {key: entry} hashed by CRC-32 (sorted) and {key: entry} named"""
    rows = sorted((zlib.crc32(k.encode()), s) for k, s in hashed.items())
    out = struct.pack("<6sIIII", b"RESTBL", 1, 160, len(rows), len(named))
    out += b"".join(struct.pack("<II", c, s) for c, s in rows)
    return out + b"".join(k.encode().ljust(160, b"\0") + struct.pack("<I", s) for k, s in named.items())


def build(cc, tmp, host):
    src = tmp / "src"
    src.mkdir(parents=True)
    for f in ("fs_sizes.c", "zs.c"):   # (beside a hos.h of the test's: hos_log and hos_log_at)
        (src / f).write_bytes((host / f).read_bytes())
    (src / "hos.h").write_text(HOS_H)
    fs = (host / "nn_fs.c").read_text(encoding="utf-8")
    wide = fs[fs.index("static const wchar_t *fs_wide("):fs.index("#define FS_W(p)")]
    (tmp / "main.c").write_text(MAIN.replace("FS_WIDE\n", wide), encoding="utf-8")
    exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
    platform = ["-municode"] if os.name == "nt" else ["-I", str(host / "posix"), "-lpthread"]
    subprocess.run([*cc, "-std=gnu11", "-D_GNU_SOURCE", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0",
                    "-I", str(host), "-I", str(ZSTD), str(src / "fs_sizes.c"), str(src / "zs.c"),
                    str(host / "restbl.c"), str(tmp / "main.c"), *(str(ZSTD / f) for f in ZSTD_SOURCES), "-o", str(exe),
                    *platform], check=True, timeout=300)
    return exe


def run(exe, romfs, *steps, reads=False):
    if os.name == "nt":
        romfs = str(romfs).removeprefix("\\\\?\\")
        steps = tuple(s.replace("\\\\?\\", "") for s in steps)
    out = subprocess.run([str(exe), *steps], env=dict(os.environ, TEST_ROMFS=str(romfs)), capture_output=True, text=True,
                         timeout=60)
    check(out.returncode == 0, "the fixture stopped: %s%s" % (out.stdout, out.stderr))
    return [line.split(": ", 1)[1] if line.startswith("log") else line for line in out.stdout.splitlines()
            if line.startswith("log%d: " % WARN) or (reads and line.startswith("read "))]


def checks(exe, tmp):
    romfs = tmp / "romfs"
    files = {
        "Model/Big.bfres.zs": frame(bytes(150)),      # (listed 100: bigger)
        "Model/Fits.bfres.zs": frame(bytes(150)),     # (listed 200)
        "Model/Free.bfres.zs": frame(bytes(9999)),    # (not listed: the game sizes it itself)
        "Model/Mesh.bfres.mc": bytes(500),            # (listed 1: .mc, whose start states no size)
        "Model/Early.bfres.zs": frame(bytes(300)),    # (listed 10: opened before the table only)
        "Model/Head18.bfres.zs": frame18(bytes(150)),  # (listed 100: bigger, its header 18 bytes; read in parts)
        "Model/Short.bfres.zs": frame(bytes(2)),      # (listed 1: the whole file 15 bytes, shorter than a read of 18)
        "System/Text.txt": bytes(20),                 # (named entry 10: its own size)
        TABLE: frame(restbl({"Model/Fits.bfres": 1}, {})),   # (the RomFS's own: not what the game was served)
    }
    for rel, data in files.items():
        (romfs / rel).parent.mkdir(parents=True, exist_ok=True)
        (romfs / rel).write_bytes(data)
    listed = {"Model/Big.bfres": 100, "Model/Fits.bfres": 200, "Model/Mesh.bfres": 1, "Model/Early.bfres": 10,
              "Model/Head18.bfres": 100, "Model/Short.bfres": 1,
              "Model/Missing.bfres": 5, "System/NoFile.bgyml": 5}
    listed.update({"Model/Gone%02d.bfres" % i: 5 for i in range(25)})
    long_key = "Model/" + "long/" * 110 + "Missing.bfres"
    listed[long_key] = 5
    served = tmp / "cache" / "rsizetable.zs"   # (the table served: the prompts' or the mods', as OpenFile resolved it)
    served.parent.mkdir()
    served.write_bytes(frame(restbl(listed, {"System/Text.txt": 10})))
    table = "served content:/%s=%s" % (TABLE, served)
    lines = run(exe, romfs, table, "missing content:/" + long_key + ".zs")
    check(len(lines) == 1 and long_key in lines[0], "listed paths longer than 512 bytes are not truncated")

    lines = run(exe, romfs, "open content:/Model/Early.bfres.zs", table, table, "open content:/Model/Big.bfres.zs",
                "open content:/Model/Big.bfres.zs", "open content:/Model/Fits.bfres.zs", "open content:/Model/Free.bfres.zs",
                "open content:/Model/Mesh.bfres.mc", "open content:/System/Text.txt", "open content:/Model/Short.bfres.zs",
                "served save:/Model/Big.bfres.zs=%s" % (romfs / "Model/Big.bfres.zs"))
    want = ["fs: Model/Big.bfres.zs is 150 bytes, its size-table entry 100: the game drops it (a damaged or mismatched dump?)",
            "fs: System/Text.txt is 20 bytes, its size-table entry 10: the game drops it (a damaged or mismatched dump?)",
            "fs: Model/Short.bfres.zs is 2 bytes, its size-table entry 1: the game drops it (a damaged or mismatched dump?)"]
    check(lines == want, "files bigger than their entries, each named once (the served table, not the RomFS's own):\n%s"
          % "\n".join(lines))

    # (the game's reads of a .zs file's start, in parts: its stated size checked once they hold the header from byte 0)
    head18 = "reads content:/Model/Head18.bfres.zs|"
    said = "fs: Model/Head18.bfres.zs is 150 bytes, its size-table entry 100: the game drops it (a damaged or mismatched dump?)"
    for parts, want in (("0+10,10+8", ["read 0+10", said, "read 10+8"]),         # (10 bytes hold no size of an 18-byte header)
                        ("6+12,0+6", ["read 6+12", said, "read 0+6"]),           # (a read past the start first)
                        ("0+4,8+10,4+4", ["read 0+4", "read 8+10", said, "read 4+4"]),   # (a gap, filled last)
                        ("0+10,11+7,12+6", ["read 0+10", "read 11+7", "read 12+6"]),     # (byte 10 never read)
                        ("0+18,0+18,5+3", [said, "read 0+18", "read 0+18", "read 5+3"]),  # (said once)
                        ("18+100,30+5", ["read 18+100", "read 30+5"]),           # (reads past the header only)
                        ("0+5,5+1", ["read 0+5", "read 5+1"])):                  # (6 bytes: no size yet)
        lines = run(exe, romfs, table, head18 + parts, reads=True)
        check(lines == want, "a frame header read in parts %s: its size checked exactly once it is held from the start:\n%s"
              % (parts, "\n".join(lines)))

    more = "fs: more files the size table lists are not found: only the first 20 are named"
    missing = ["missing content:/Model/Gone%02d.bfres.zs" % i for i in range(25)]
    lines = run(exe, romfs, "missing content:/Model/Missing.bfres.zs", table, *(["missing content:/Model/Missing.bfres.zs"] * 25),
                "missing content:/System/NoFile.bgyml", "missing content:/Tex/NotListed.bntx.zs", *missing)
    named = [line for line in lines if ", and the size table lists it" in line]
    check(len(named) == 20 and named[0].startswith("fs: Model/Missing.bfres.zs not found, and the size table lists it") and
          "Gone18" in named[-1] and lines == named + [more] and not any("NoFile" in n or "NotListed" in n for n in named),
          "the first 20 listed .zs files not found, then one line for the rest (none before the table, none unlisted, none "
          "not .zs):\n%s" % "\n".join(lines))
    lines = run(exe, romfs, table, "missing content:/Model/Missing.bfres.zs", *missing[:19], *missing[:19])
    check(len(lines) == 20 and not any("more" in line for line in lines),
          "exactly 20 listed .zs files not found, each asked for twice: all named, and nothing says there are more:\n%s"
          % "\n".join(lines))

    (tmp / "bad.zs").write_bytes(frame(b"not a table"))
    lines = run(exe, romfs, "served content:/%s=%s" % (TABLE, tmp / "bad.zs"), "open content:/Model/Big.bfres.zs",
                "missing content:/Model/Missing.bfres.zs")
    check(lines == ["fs: %s cannot be read as a resource size table: the game's files are not held to it" % TABLE],
          "a table that cannot be read: said, nothing held to it:\n%s" % "\n".join(lines))
    print("ok: bigger files named once against the served table (a .zs file's stated size, another file's own), none for "
          "a file that fits, one unlisted, a .mc file, one before the table or of another mount; a frame's start read in "
          "parts checked once it is whole; a file shorter than a header's most; the first 20 listed .zs files not found, "
          "then one line for more; a table that cannot be read")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    p.add_argument("--source", type=Path, default=ROOT / "host", help="host source directory to exercise")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/fs_sizes.c fixture supports Windows and Linux")
        return
    with tempfile.TemporaryDirectory(prefix="fs-size-check-") as tmp:
        cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang")
        exe = build(cc, Path(tmp), a.source)
        folder = Path(tmp)
        if os.name == "nt":
            folder = Path("\\\\?\\" + str(folder)) / "\u6f22\u5b57" / ("long" * 35) / ("path" * 25)
            folder.mkdir(parents=True)
        checks(exe, folder)


if __name__ == "__main__":
    main()
