"""The Windows file service's rules (host/broker_files.h, which the confined game's side, host/hos_file_windows.c, frames its
requests with; the builder serves them, build_core::files_rules and files_windows, whose Rust tests are the server's;
docs/dev/reference/sandbox.md#windows), with no Windows: the plain-C policy built for this host.

- the request's framing: put and parsed back; every malformed request refused (short, a reserved byte, an unknown op, a
  length that is not what came, an empty path, a NUL in a path, a second path where the op takes none or none for a
  rename, a path past 4096 bytes);
- paths: a drive's and a share's whole path made the broker's form; refused: a relative path, a "." or "..", an
  alternate data stream (':' past the drive's), a name ending in '.' or ' ', a DOS device's name in any part (CON, nul.txt,
  COM1, LPT9, "AUX .log"), a \\\\.\\ device path, a server with no share; \\\\?\\ and \\\\?\\UNC\\ forms taken;
- GetFinalPathNameByHandleW's paths made the same form, and the check after an open: under the root's real path (a
  junction that left the root refused), a file root's exactly its file, "C:\\Games2" not under "C:\\Games";
- the roots: the most specific wins (the game folder's cache\\ written, the game folder read), a file root only its file,
  a folder listed (FILE_READ) not what it holds, never a drive's root;
- what each op may do in each root: reads anywhere; a write, a create, a truncate or DELETE_ON_CLOSE only in a write root
  or a file written in place (never DELETE there); MKDIR/DELETE/RMDIR/RENAME only in write roots and never on the root
  itself; a rename's target in a write root too; GENERIC_* mapped; WRITE_DAC, WRITE_OWNER, ACCESS_SYSTEM_SECURITY,
  MAXIMUM_ALLOWED, GENERIC_ALL refused; FILE_EXECUTE dropped; unknown flags and share bits refused;
- the rate limit: a burst, then refused, then refilled with time;
- FindFirstFileExW's patterns ('*', '?', case folded).

    python -I -B tests/test_broker_files.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "broker_files.h"
#include <stdio.h>
#include <stdlib.h>

static int failed, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

static BfileReq q;
static uint8_t buf[BROKER_PAYLOAD_MAX];
static size_t put(int op, uint32_t access, uint32_t disp, const char *a, const char *b) {
    memset(&q, 0, sizeof q);
    q.op = (uint8_t)op, q.access = access, q.share = 7, q.disp = disp;
    snprintf(q.path, sizeof q.path, "%s", a);
    snprintf(q.path2, sizeof q.path2, "%s", b ? b : "");
    return bfile_req_put(buf, sizeof buf, &q);
}

static void framing(void) {
    BfileReq r;
    size_t n = put(BFILE_RENAME, 1, 0, "C:\\G\\cache\\a.tmp", "C:\\G\\cache\\a");
    CHECK("a rename put and parsed back", n == BFILE_HEAD + 16 + 12 && bfile_req_parse(buf, n, &r) && r.op == BFILE_RENAME &&
                                         r.access == 1 && !strcmp(r.path, "C:\\G\\cache\\a.tmp") && !strcmp(r.path2, "C:\\G\\cache\\a"));
    n = put(BFILE_OPEN, 0x80000000u, 3, "C:\\G\\x", NULL);
    CHECK("an open put and parsed back", n && bfile_req_parse(buf, n, &r) && r.share == 7 && r.disp == 3 && !r.path2[0]);
    CHECK("short", !bfile_req_parse(buf, BFILE_HEAD - 1, &r) && !bfile_req_parse(NULL, 0, &r));
    CHECK("one byte too many or too few", !bfile_req_parse(buf, n + 1, &r) && !bfile_req_parse(buf, n - 1, &r));
    buf[1] = 1;
    CHECK("a reserved byte", !bfile_req_parse(buf, n, &r));
    buf[1] = 0, buf[3] = 0x80;
    CHECK("a reserved byte (the last)", !bfile_req_parse(buf, n, &r));
    buf[3] = 0, buf[0] = 0;
    CHECK("op 0", !bfile_req_parse(buf, n, &r));
    buf[0] = BFILE_OP_LAST + 1;
    CHECK("an op past the last", !bfile_req_parse(buf, n, &r));
    buf[0] = BFILE_OPEN;
    buf[BFILE_HEAD + 2] = 0;
    CHECK("a NUL in the path", !bfile_req_parse(buf, n, &r));
    n = put(BFILE_OPEN, 0, 3, "C:\\G\\x", "C:\\G\\y");
    CHECK("a second path on an open", n && !bfile_req_parse(buf, n, &r));
    n = put(BFILE_RENAME, 0, 0, "C:\\G\\x", NULL);
    CHECK("a rename with no target", n && !bfile_req_parse(buf, n, &r));
    n = put(BFILE_OPEN, 0, 3, "C:\\G\\x", NULL);
    bfile_put16(buf + 20, 0);
    CHECK("an empty path", !bfile_req_parse(buf, BFILE_HEAD, &r));
    bfile_put16(buf + 20, 0xffff);
    CHECK("a length past what came", !bfile_req_parse(buf, n, &r));
    static char longp[BFILE_PATH_BYTES + 8];
    memset(longp, 'a', sizeof longp - 1);
    longp[0] = 'C', longp[1] = ':', longp[2] = '\\';
    memset(&q, 0, sizeof q);
    q.op = BFILE_OPEN;
    memcpy(q.path, longp, BFILE_PATH_BYTES);
    CHECK("a path of 4096 bytes put", bfile_req_put(buf, sizeof buf, &q) == BFILE_HEAD + BFILE_PATH_BYTES);
    bfile_put16(buf + 20, BFILE_PATH_BYTES + 1);
    CHECK("a length past 4096 refused", !bfile_req_parse(buf, BFILE_HEAD + BFILE_PATH_BYTES + 1, &r));
    CHECK("does not fit", !bfile_req_put(buf, 30, &q));
}

static int norm_is(const char *in, const char *want) {
    char out[SBXW_PATH_MAX];
    return bfile_norm(in, out, sizeof out) && !strcmp(out, want);
}
static int refused(const char *in) {
    char out[SBXW_PATH_MAX];
    return !bfile_norm(in, out, sizeof out);
}
static void paths(void) {
    CHECK("a drive's path", norm_is("c:/Games//Longshot/", "C:\\Games\\Longshot"));
    CHECK("\\\\?\\ dropped", norm_is("\\\\?\\D:\\x\\y", "D:\\x\\y"));
    CHECK("a share", norm_is("\\\\nas\\games\\Longshot\\save", "\\\\nas\\games\\Longshot\\save"));
    CHECK("a share's root", norm_is("//nas/games/", "\\\\nas\\games"));
    CHECK("\\\\?\\UNC\\", norm_is("\\\\?\\UNC\\nas\\games\\a", "\\\\nas\\games\\a"));
    CHECK("a server alone", refused("\\\\nas") && refused("\\\\nas\\"));
    CHECK("relative", refused("games\\x") && refused("\\games\\x") && refused("C:games"));
    CHECK("..", refused("C:\\G\\cache\\..\\image.bin") && refused("C:\\G\\..") && refused("\\\\nas\\games\\..\\other"));
    CHECK(".", refused("C:\\G\\.\\x"));
    CHECK("an alternate stream", refused("C:\\G\\cache\\a.bin:evil") && refused("C:\\G\\cache\\a.bin::$DATA") &&
                                  refused("\\\\nas\\games\\a:b"));
    CHECK("a trailing dot or space", refused("C:\\G\\cache.") && refused("C:\\G\\cache \\x"));
    CHECK("devices", refused("C:\\G\\CON") && refused("C:\\G\\cache\\nul.txt") && refused("C:\\G\\com1") &&
                     refused("C:\\G\\Lpt9.log") && refused("C:\\G\\AUX .log") && refused("C:\\G\\conin$") &&
                     refused("C:\\G\\COM\xc2\xb9"));
    CHECK("not devices", norm_is("C:\\G\\console", "C:\\G\\console") && norm_is("C:\\G\\com10", "C:\\G\\com10") &&
                         norm_is("C:\\G\\nully.txt", "C:\\G\\nully.txt") && norm_is("C:\\G\\COM", "C:\\G\\COM"));
    CHECK("a \\\\.\\ device path", refused("\\\\.\\C:\\x") && refused("\\\\.\\pipe\\longshot") && refused("//./PhysicalDrive0"));
    CHECK("wildcards and quotes", refused("C:\\G\\*") && refused("C:\\G\\a?b") && refused("C:\\G\\a\"b") && refused("C:\\G\\a|b"));
    char out[SBXW_PATH_MAX];
    CHECK("a final path", bfile_final_form("\\\\?\\C:\\Games\\Longshot\\cache\\a", out, sizeof out) && !strcmp(out, "C:\\Games\\Longshot\\cache\\a"));
    CHECK("a final share path", bfile_final_form("\\\\?\\UNC\\nas\\games\\a", out, sizeof out) && !strcmp(out, "\\\\nas\\games\\a"));
    CHECK("a final path not in that form", !bfile_final_form("C:\\x", out, sizeof out) &&
                                           !bfile_final_form("\\\\?\\Volume{1234}\\x", out, sizeof out));
    CHECK("under", bfile_under("C:\\Games\\a", "C:\\games") && bfile_under("C:\\Games", "C:\\Games") &&
                   !bfile_under("C:\\Games2\\a", "C:\\Games") && !bfile_under("C:\\Game", "C:\\Games") &&
                   bfile_under("\\\\nas\\games\\a", "\\\\NAS\\Games") && !bfile_under("\\\\nas\\games2", "\\\\nas\\games"));
    CHECK("parent", bfile_parent_len("C:\\a\\b") == 4 && bfile_parent_len("C:\\a") == 3 && bfile_parent_len("\\\\n\\s\\x") == 5);
    CHECK("pattern", bfile_match("*", "a.json") && bfile_match("*.JSON", "mod.json") && !bfile_match("*.json", "mod.jsonx") &&
                     bfile_match("a?c", "ABC") && !bfile_match("a?c", "ac") && bfile_match("a*b*c", "axxbyyc") && bfile_match("x", "X"));
}

static BfileRoots rs;
static void roots(void) {
    memset(&rs, 0, sizeof rs);
    CHECK("a drive's root never a root", !bfile_root_add(&rs, "C:\\", NULL, SBXW_READ));
    CHECK("roots added", bfile_root_add(&rs, "D:\\Games\\Longshot", "E:\\Real\\Longshot", SBXW_READ) &&
                         bfile_root_add(&rs, "D:\\Games\\Longshot\\cache", "E:\\Real\\Longshot\\cache", SBXW_WRITE) &&
                         bfile_root_add(&rs, "C:\\Users\\p\\AppData\\Roaming\\Longshot", NULL, SBXW_FILE_READ) &&
                         bfile_root_add(&rs, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\save", NULL, SBXW_WRITE) &&
                         bfile_root_add(&rs, "D:\\Games\\Longshot\\language.txt", "E:\\Real\\Longshot\\language.txt", SBXW_FILE_RW) &&
                         bfile_root_add(&rs, "\\\\nas\\saves\\p", NULL, SBXW_WRITE));
    CHECK("a bad root refused", !bfile_root_add(&rs, "D:\\G\\..\\x", NULL, SBXW_READ) && !bfile_root_add(&rs, "D:\\G", NULL, 9));
    char n[SBXW_PATH_MAX];
    bfile_norm("d:\\games\\longshot\\CACHE\\p.bin", n, sizeof n);
    CHECK("the most specific root", bfile_root_of(&rs, n) == 1);
    bfile_norm("D:\\Games\\Longshot\\image.bin", n, sizeof n);
    CHECK("the game folder's file", bfile_root_of(&rs, n) == 0);
    bfile_norm("D:\\Games\\Longshot\\language.txt", n, sizeof n);
    CHECK("a file root", bfile_root_of(&rs, n) == 4);
    bfile_norm("C:\\Users\\p\\AppData\\Roaming\\Longshot", n, sizeof n);
    CHECK("a folder listed", bfile_root_of(&rs, n) == 2);
    bfile_norm("C:\\Users\\p\\AppData\\Roaming\\Longshot\\launcher\\settings.json", n, sizeof n);
    CHECK("not what a listed folder holds", bfile_root_of(&rs, n) == -1);
    bfile_norm("D:\\Games\\Longshot2\\x", n, sizeof n);
    CHECK("a sibling with the root's prefix", bfile_root_of(&rs, n) == -1);
    bfile_norm("\\\\nas\\saves\\p\\a.sav", n, sizeof n);
    CHECK("a share's root", bfile_root_of(&rs, n) == 5);
    char f[SBXW_PATH_MAX];
    bfile_norm("E:\\Real\\Longshot\\cache\\p.bin", f, sizeof f);
    CHECK("after the open: under the real path", bfile_final_ok(&rs.r[1], f));
    bfile_norm("E:\\Elsewhere\\p.bin", f, sizeof f);
    CHECK("after the open: a junction out of the root", !bfile_final_ok(&rs.r[1], f) && !bfile_final_ok(&rs.r[0], f));
    bfile_norm("D:\\Games\\Longshot\\cache\\p.bin", f, sizeof f);
    CHECK("after the open: the root's path not its real one", !bfile_final_ok(&rs.r[1], f));
    bfile_norm("E:\\Real\\Longshot\\language.txt", f, sizeof f);
    CHECK("after the open: a file root's own file", bfile_final_ok(&rs.r[4], f));
    bfile_norm("E:\\Real\\Longshot\\language.txt2", f, sizeof f);
    CHECK("after the open: not another", !bfile_final_ok(&rs.r[4], f) && !bfile_final_ok(&rs.r[4], ""));
}

static int decide(int op, uint32_t access, uint32_t disp, uint32_t flags, const char *a, const char *b, uint32_t *got) {
    put(op, access, disp, a, b);
    q.flags = flags;
    char n1[SBXW_PATH_MAX], n2[SBXW_PATH_MAX];
    int r1, r2;
    uint32_t acc = 0;
    const int r = bfile_decide(&rs, &q, n1, n2, sizeof n1, &r1, &r2, &acc);
    if (got) *got = acc;
    return r;
}
#define GR 0x80000000u
#define GW 0x40000000u
static void policy(void) {
    uint32_t m = 0;
    const char *img = "D:\\Games\\Longshot\\image.bin", *cache = "D:\\Games\\Longshot\\cache\\p.bin", *lang = "D:\\Games\\Longshot\\language.txt";
    CHECK("read the game folder", decide(BFILE_OPEN, GR, 3, 0, img, NULL, &m) == BROKER_OK && m == 0x120089u);
    CHECK("write the game folder: no", decide(BFILE_OPEN, GR | GW, 3, 0, img, NULL, NULL) == BROKER_E_POLICY);
    CHECK("create in the game folder: no", decide(BFILE_OPEN, GR, 2, 0, "D:\\Games\\Longshot\\new.txt", NULL, NULL) == BROKER_E_POLICY &&
                                           decide(BFILE_OPEN, GR, 4, 0, "D:\\Games\\Longshot\\new.txt", NULL, NULL) == BROKER_E_POLICY);
    CHECK("delete-on-close in the game folder: no", decide(BFILE_OPEN, GR, 3, BFILE_DELETE_ON_CLOSE, img, NULL, NULL) == BROKER_E_POLICY);
    CHECK("DELETE in the game folder: no", decide(BFILE_OPEN, 0x10000u, 3, 0, img, NULL, NULL) == BROKER_E_POLICY);
    CHECK("write the cache", decide(BFILE_OPEN, GR | GW, 2, 0x80, cache, NULL, &m) == BROKER_OK && m == 0x12019fu);
    CHECK("delete-on-close in the cache", decide(BFILE_OPEN, GW | 0x10000u, 1, BFILE_DELETE_ON_CLOSE | 0x100, cache, NULL, NULL) == BROKER_OK);
    CHECK("the cache root itself: not deleted", decide(BFILE_OPEN, 0x10000u, 3, 0x02000000u, "D:\\Games\\Longshot\\cache", NULL, NULL) == BROKER_E_POLICY);
    CHECK("language.txt in place", decide(BFILE_OPEN, GR | GW, 4, 0, lang, NULL, NULL) == BROKER_OK &&
                                   decide(BFILE_OPEN, GW, 5, 0, lang, NULL, NULL) == BROKER_OK);
    CHECK("language.txt: no DELETE", decide(BFILE_OPEN, GW | 0x10000u, 3, 0, lang, NULL, NULL) == BROKER_E_POLICY &&
                                     decide(BFILE_DELETE, 0, 0, 0, lang, NULL, NULL) == BROKER_E_POLICY);
    CHECK("WRITE_DAC, WRITE_OWNER, SACL, MAXIMUM_ALLOWED, GENERIC_ALL",
          decide(BFILE_OPEN, 0x40000u, 3, 0, cache, NULL, NULL) == BROKER_E_FRAME &&
          decide(BFILE_OPEN, 0x80000u, 3, 0, cache, NULL, NULL) == BROKER_E_FRAME &&
          decide(BFILE_OPEN, 0x01000000u, 3, 0, cache, NULL, NULL) == BROKER_E_FRAME &&
          decide(BFILE_OPEN, 0x02000000u, 3, 0, cache, NULL, NULL) == BROKER_E_FRAME &&
          decide(BFILE_OPEN, 0x10000000u, 3, 0, cache, NULL, NULL) == BROKER_E_FRAME);
    CHECK("FILE_EXECUTE dropped", decide(BFILE_OPEN, 0x20u | 1u, 3, 0, img, NULL, &m) == BROKER_OK && !(m & 0x20u) &&
                                  decide(BFILE_OPEN, 0x20000000u, 3, 0, img, NULL, &m) == BROKER_OK && !(m & 0x20u));
    CHECK("a disposition out of range", decide(BFILE_OPEN, GR, 0, 0, img, NULL, NULL) == BROKER_E_FRAME &&
                                        decide(BFILE_OPEN, GR, 6, 0, img, NULL, NULL) == BROKER_E_FRAME);
    CHECK("an unknown flag", decide(BFILE_OPEN, GR, 3, 0x00100000u, img, NULL, NULL) == BROKER_E_FRAME &&
                             decide(BFILE_OPEN, GR, 3, 0x01000000u, img, NULL, NULL) == BROKER_E_FRAME &&
                             decide(BFILE_OPEN, GR, 3, 0x8u, img, NULL, NULL) == BROKER_E_FRAME);
    CHECK("the flags CRT and Rust use", decide(BFILE_OPEN, GR, 3, 0x02000000u | 0x00200000u | 0x08000000u | 0x80, img, NULL, NULL) == BROKER_OK);
    put(BFILE_OPEN, GR, 3, img, NULL);
    q.share = 8;
    {
        char n1[SBXW_PATH_MAX], n2[SBXW_PATH_MAX];
        int r1, r2;
        uint32_t acc;
        CHECK("an unknown share bit", bfile_decide(&rs, &q, n1, n2, sizeof n1, &r1, &r2, &acc) == BROKER_E_FRAME);
    }
    CHECK("outside every root", decide(BFILE_OPEN, GR, 3, 0, "C:\\Windows\\win.ini", NULL, NULL) == BROKER_E_POLICY &&
                                decide(BFILE_STAT, 0, 0, 0, "C:\\Users\\p\\Documents\\x", NULL, NULL) == BROKER_E_POLICY);
    CHECK("an escape refused before any root", decide(BFILE_OPEN, GR, 3, 0, "D:\\Games\\Longshot\\cache\\..\\..\\..\\Windows", NULL, NULL) == BROKER_E_POLICY &&
                                              decide(BFILE_OPEN, GR | GW, 2, 0, "D:\\Games\\Longshot\\cache\\a:s", NULL, NULL) == BROKER_E_POLICY);
    CHECK("stat and list anywhere in a root", decide(BFILE_STAT, 0, 0, 0, img, NULL, NULL) == BROKER_OK &&
                                              decide(BFILE_LIST, 0, 0, 0, "D:\\Games\\Longshot", NULL, NULL) == BROKER_OK &&
                                              decide(BFILE_LIST, 0, 0, 0, "C:\\Users\\p\\AppData\\Roaming\\Longshot", NULL, NULL) == BROKER_OK);
    CHECK("mkdir: a write root's", decide(BFILE_MKDIR, 0, 0, 0, "D:\\Games\\Longshot\\cache\\sub", NULL, NULL) == BROKER_OK &&
                                   decide(BFILE_MKDIR, 0, 0, 0, "D:\\Games\\Longshot\\sub", NULL, NULL) == BROKER_E_POLICY &&
                                   decide(BFILE_MKDIR, 0, 0, 0, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\launcher", NULL, NULL) == BROKER_E_POLICY);
    CHECK("delete and rmdir: a write root's, never the root", decide(BFILE_DELETE, 0, 0, 0, cache, NULL, NULL) == BROKER_OK &&
                                                              decide(BFILE_RMDIR, 0, 0, 0, "D:\\Games\\Longshot\\cache", NULL, NULL) == BROKER_E_POLICY &&
                                                              decide(BFILE_DELETE, 0, 0, 0, img, NULL, NULL) == BROKER_E_POLICY);
    CHECK("rename within write roots", decide(BFILE_RENAME, 1, 0, 0, "D:\\Games\\Longshot\\cache\\a.tmp", cache, NULL) == BROKER_OK &&
                                       decide(BFILE_RENAME, 0, 0, 0, cache, "C:\\Users\\p\\AppData\\Roaming\\Longshot\\save\\x", NULL) == BROKER_OK);
    CHECK("rename out of the write roots", decide(BFILE_RENAME, 1, 0, 0, cache, img, NULL) == BROKER_E_POLICY &&
                                           decide(BFILE_RENAME, 1, 0, 0, cache, "C:\\Windows\\x", NULL) == BROKER_E_POLICY &&
                                           decide(BFILE_RENAME, 1, 0, 0, cache, lang, NULL) == BROKER_E_POLICY &&
                                           decide(BFILE_RENAME, 1, 0, 0, img, cache, NULL) == BROKER_E_POLICY);
    CHECK("rename onto or of a root", decide(BFILE_RENAME, 1, 0, 0, cache, "D:\\Games\\Longshot\\cache", NULL) == BROKER_E_POLICY &&
                                      decide(BFILE_RENAME, 1, 0, 0, "D:\\Games\\Longshot\\cache", "D:\\Games\\Longshot\\cache\\x", NULL) == BROKER_E_POLICY);
    CHECK("rename: a flag past 1", decide(BFILE_RENAME, 2, 0, 0, "D:\\Games\\Longshot\\cache\\a.tmp", cache, NULL) == BROKER_E_POLICY);
}

static void rate(void) {
    BfileRate r;
    memset(&r, 0, sizeof r);
    int took = 0;
    for (int i = 0; i < 10000; i++) took += bfile_rate_take(&r, 1000);
    CHECK("a burst, then refused", took == (int)BFILE_BURST && !bfile_rate_take(&r, 1000));
    CHECK("refilled with time", bfile_rate_take(&r, 1001) && bfile_rate_take(&r, 1001) && !bfile_rate_take(&r, 1001));
    CHECK("time going back refills nothing", !bfile_rate_take(&r, 10));
    int more = 0;
    for (int i = 0; i < 10000; i++) more += bfile_rate_take(&r, 1000000);
    CHECK("never past the burst", more == (int)BFILE_BURST);
}

int main(void) {
    framing();
    paths();
    roots();
    policy();
    rate();
    printf("checks %d\n", checks);
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(src), "-o", str(exe)], check=True, timeout=120)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    lines = out.stdout.splitlines()
    bad = [line for line in lines if line.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    if len(lines) < 60:
        raise SystemExit("FAIL: only %d checks ran" % len(lines))
    print("PASS: %d checks of the Windows broker's file service: its requests, paths, roots, rules and rate" % (len(lines) - 1))


if __name__ == "__main__":
    sys.exit(main())
