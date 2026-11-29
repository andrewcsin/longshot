"""The Windows broker's file service run for real under Wine (host/broker_files_windows.c serving, host/hos_file_windows.c the
confined game's side; the policy alone is tests/test_broker_files.py's): a broker process holds the roots (a game folder
read, its cache\\ written, its language.txt written in place) and serves BROKER_FILE on a message-mode pipe it made and
connected itself, as the builder does (build_core::sandbox_windows pipe_pair: the first instance, its client end opened
by the maker and passed in the child's handle list, its value in LONGSHOT_BROKER_HANDLES's files slot), and a second
process (not in an AppContainer: Wine has none, nor ACLs) installs the file layer in its import tables and is made to see
every native open refused, as Windows refuses a container's (hos_file_test_force). It then uses the CRT and Win32 as the
game does and checks what it gets:

- fopen of the game folder's file reads its bytes through a handle the broker duplicated into it; a write there refused;
- the cache: a file made with fopen("w"), written, renamed over another with rename/MoveFileExW, its size read back with
  GetFileAttributesExW, removed with remove(); a folder made and removed; FindFirstFile/FindNextFile list the game folder
  (the file, the cache) and a pattern ("*.bin");
- language.txt written in place, never deleted;
- refused: a path outside the roots, a ".." out of the cache, an alternate data stream, a DOS device's name, a rename out
  of the cache, a junction in the cache that points out of it (when Wine can make one);
- a malformed request: answered BROKER_E_FRAME, and the channel dropped.

    python -I -B tests/test_broker_files_wine.py      (needs LONGSHOT_MINGW, llvm-mingw's folder, and wine)
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

BROKER = r"""
#include <windows.h>
#include <stdio.h>
#include "broker_files_windows.h"

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    char p[1024];
    snprintf(p, sizeof p, "%s\\game", argv[1]);
    int ok = bfw_root(p, SBXW_READ);
    snprintf(p, sizeof p, "%s\\game\\cache", argv[1]);
    ok &= bfw_root(p, SBXW_WRITE);
    snprintf(p, sizeof p, "%s\\game\\language.txt", argv[1]);
    ok &= bfw_root(p, SBXW_FILE_RW);
    if (!ok) return printf("roots not added\n"), 3;
    /* (a link in the cache that points out of it: made here as Windows makes one, when this system can) */
    char link[1024], target[1024];
    snprintf(link, sizeof link, "%s\\game\\cache\\esc", argv[1]);
    snprintf(target, sizeof target, "%s\\outside", argv[1]);
    if (!CreateSymbolicLinkA(link, target, SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2 /* ALLOW_UNPRIVILEGED_CREATE */))
        printf("no link made (error %lu)\n", (unsigned long)GetLastError());
    /* (the files pipe as the builder makes it: a name no one knows, one instance, connected here; the client end inherited
       by the child alone, through its handle list) */
    char name[128];
    snprintf(name, sizeof name, "\\\\.\\pipe\\longshot-builder-%lu-0-0123456789abcdef", (unsigned long)GetCurrentProcessId());
    HANDLE pipe = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                                   65536, 0, NULL);
    if (pipe == INVALID_HANDLE_VALUE) return printf("no pipe\n"), 4;
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE theirs = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, &inherit, OPEN_EXISTING, 0, NULL);
    if (theirs == INVALID_HANDLE_VALUE) return printf("no client end\n"), 6;
    if (!ConnectNamedPipe(pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) return printf("not connected\n"), 6;
    char handles[96];
    snprintf(handles, sizeof handles, ",,,0x%llx", (unsigned long long)(uintptr_t)theirs);   /* (BROKER_WIN_FILES: the fourth) */
    SetEnvironmentVariableA("LONGSHOT_BROKER_HANDLES", handles);
    char line[2048];
    snprintf(line, sizeof line, "\"%s\" \"%s\"", argv[2], argv[1]);
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!list || !InitializeProcThreadAttributeList(list, 1, 0, &bytes) ||
        !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &theirs, sizeof theirs, NULL, NULL))
        return printf("no handle list\n"), 5;
    STARTUPINFOEXA si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.lpAttributeList = list;
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &si.StartupInfo, &pi))
        return printf("no child\n"), 5;
    DeleteProcThreadAttributeList(list);
    CloseHandle(theirs);   /* (the child's now: a broker gone breaks its pipe) */
    const DWORD pid = pi.dwProcessId;
    HANDLE client = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    static uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX + 1], out[BROKER_PAYLOAD_MAX], frame[BROKER_HEADER + BROKER_PAYLOAD_MAX];
    BfileRate rate;
    memset(&rate, 0, sizeof rate);
    int served = 0, frames = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(pipe, buf, sizeof buf, &got, NULL)) break;
        BrokerFrame f;
        if (broker_frame_parse(buf, got, 0, 0, &f) != BROKER_PARSE_OK || f.type != BROKER_FILE) break;
        size_t n = 0;
        const int r = bfw_serve(client, &rate, f.payload, f.length, out + 4, sizeof out - 4, &n);
        broker_put32(out, (uint32_t)r);
        const size_t fn = broker_frame_put(frame, sizeof frame, BROKER_FILE | BROKER_REPLY, out, n + 4);
        DWORD put = 0;
        WriteFile(pipe, frame, (DWORD)fn, &put, NULL);
        served++;
        if (r == BROKER_E_FRAME) {
            frames++;
            FlushFileBuffers(pipe);
            break;   /* (as host/broker_windows.c: the channel is done) */
        }
    }
    DisconnectNamedPipe(pipe);
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    printf("served %d, dropped %d, child %lu\n", served, frames, (unsigned long)code);
    return (int)code;
}
"""

CHILD = r"""
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>
#include <errno.h>
#include "broker.h"
#include "broker_files.h"
#include "hos_file_windows.h"

static HANDLE pipe = INVALID_HANDLE_VALUE;
/* (host/broker_windows.c's, without the rest of the broker: one TransactNamedPipe per request) */
int hos_broker_file(const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n) {
    static uint8_t frame[BROKER_HEADER + BROKER_PAYLOAD_MAX], back[BROKER_HEADER + BROKER_PAYLOAD_MAX + 1];
    *out_n = 0;
    const size_t fn = broker_frame_put(frame, sizeof frame, BROKER_FILE, payload, n);
    DWORD got = 0;
    if (!fn || !TransactNamedPipe(pipe, frame, (DWORD)fn, back, sizeof back, &got, NULL)) return -1;
    BrokerFrame f;
    if (broker_frame_parse(back, got, 0, 1, &f) != BROKER_PARSE_OK || f.length < 4 || f.length - 4 > out_cap) return -1;
    memcpy(out, f.payload + 4, f.length - 4);
    *out_n = f.length - 4;
    return (int)broker_le32(f.payload);
}

static int failed, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s (error %lu)\n", name, (unsigned long)GetLastError()); failed = 1; } } while (0)

static char root[1024];
static const char *at(const char *rel) {
    static char bufs[8][1200];
    static int k;
    char *b = bufs[k++ & 7];
    snprintf(b, 1200, "%s\\%s", root, rel);
    return b;
}
static long file_size(const char *p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    return GetFileAttributesExA(p, GetFileExInfoStandard, &d) ? (long)d.nFileSizeLow : -1;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(root, sizeof root, "%s", argv[1]);
    /* (the files slot of LONGSHOT_BROKER_HANDLES, as host/broker_windows.c connect_pipe_slot takes it) */
    const char *handles = getenv("LONGSHOT_BROKER_HANDLES");
    const char *slot = handles;
    for (int i = 0; i < 3 && slot; i++) slot = strchr(slot, ','), slot = slot ? slot + 1 : NULL;
    if (slot) pipe = (HANDLE)(uintptr_t)strtoull(slot, NULL, 16);
    SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0);
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!slot || !SetNamedPipeHandleState(pipe, &mode, NULL, NULL)) return printf("no broker\n"), 3;
    CHECK("the layer installed", hos_file_hooks_install());
    CHECK("the exe's imports patched", hos_file_patch_module(GetModuleHandleW(NULL)) == 0);   /* (once: install did them) */
    hos_file_test_force(1);

    FILE *f = fopen(at("game\\image.bin"), "rb");
    char got[32] = {0};
    CHECK("the game folder's file read through the broker", f && fread(got, 1, sizeof got - 1, f) == 11 && !strcmp(got, "image bytes"));
    if (f) fclose(f);
    CHECK("a write in the game folder refused", !fopen(at("game\\image.bin"), "r+b") && errno == EACCES);
    CHECK("a new file in the game folder refused", !fopen(at("game\\new.txt"), "wb"));
    f = fopen(at("game\\cache\\a.tmp"), "wb");
    CHECK("a file made in the cache", f && fwrite("hello cache", 1, 11, f) == 11);
    if (f) fclose(f);
    CHECK("its size", file_size(at("game\\cache\\a.tmp")) == 11);
    f = fopen(at("game\\cache\\b.bin"), "wb");
    if (f) fputs("old", f), fclose(f);
    CHECK("renamed over another (MoveFileExW)", MoveFileExA(at("game\\cache\\a.tmp"), at("game\\cache\\b.bin"), MOVEFILE_REPLACE_EXISTING) &&
                                               file_size(at("game\\cache\\b.bin")) == 11 && file_size(at("game\\cache\\a.tmp")) < 0);
    f = fopen(at("game\\cache\\c.tmp"), "wb");
    if (f) fclose(f);
    CHECK("rename() of the CRT", rename(at("game\\cache\\c.tmp"), at("game\\cache\\d.bin")) == 0 && file_size(at("game\\cache\\d.bin")) == 0);
    CHECK("a folder made", _mkdir(at("game\\cache\\sub")) == 0 && (GetFileAttributesA(at("game\\cache\\sub")) & FILE_ATTRIBUTE_DIRECTORY));
    CHECK("a folder there already", !CreateDirectoryA(at("game\\cache\\sub"), NULL) && GetLastError() == ERROR_ALREADY_EXISTS);
    CHECK("a folder removed", _rmdir(at("game\\cache\\sub")) == 0 && GetFileAttributesA(at("game\\cache\\sub")) == INVALID_FILE_ATTRIBUTES);
    CHECK("a missing file is not found", GetFileAttributesA(at("game\\cache\\none")) == INVALID_FILE_ATTRIBUTES &&
                                         GetLastError() == ERROR_FILE_NOT_FOUND);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(at("game\\*"), &fd);
    int image = 0, cache = 0, n = 0;
    while (h != INVALID_HANDLE_VALUE) {
        n++;
        image |= !strcmp(fd.cFileName, "image.bin") && fd.nFileSizeLow == 11;
        cache |= !strcmp(fd.cFileName, "cache") && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        if (!FindNextFileA(h, &fd)) break;
    }
    CHECK("the game folder listed", h != INVALID_HANDLE_VALUE && image && cache && GetLastError() == ERROR_NO_MORE_FILES);
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    h = FindFirstFileA(at("game\\cache\\*.bin"), &fd);
    n = 0;
    while (h != INVALID_HANDLE_VALUE) {
        n += strstr(fd.cFileName, ".bin") != NULL ? 1 : 100;
        if (!FindNextFileA(h, &fd)) break;
    }
    CHECK("a pattern", n == 2);
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    CHECK("no match", FindFirstFileA(at("game\\cache\\*.none"), &fd) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND);
    CHECK("removed (remove())", remove(at("game\\cache\\b.bin")) == 0 && file_size(at("game\\cache\\b.bin")) < 0);
    f = fopen(at("game\\language.txt"), "r+b");
    CHECK("language.txt written in place", f && fputs("fr", f) >= 0);
    if (f) fclose(f);
    CHECK("language.txt never deleted", !DeleteFileA(at("game\\language.txt")) && GetLastError() == ERROR_ACCESS_DENIED);
    CHECK("outside the roots", !fopen(at("outside\\secret.txt"), "rb") && GetFileAttributesA(at("outside\\secret.txt")) == INVALID_FILE_ATTRIBUTES);
    CHECK("a .. out of the cache", !fopen(at("game\\cache\\..\\..\\outside\\secret.txt"), "rb"));
    CHECK("an alternate stream", !fopen(at("game\\cache\\x.bin:hidden"), "wb"));
    CHECK("a device's name", !fopen(at("game\\cache\\nul.txt"), "wb") || GetLastError() == ERROR_ACCESS_DENIED);
    f = fopen(at("game\\cache\\e.bin"), "wb");
    if (f) fclose(f);
    CHECK("a rename out of the cache", !MoveFileExA(at("game\\cache\\e.bin"), at("game\\e.bin"), 0) &&
                                       !MoveFileExA(at("game\\cache\\e.bin"), at("outside\\e.bin"), 0));
    if (GetFileAttributesA(at("game\\cache\\esc")) != INVALID_FILE_ATTRIBUTES) {
        CHECK("a junction out of the cache", !fopen(at("game\\cache\\esc\\secret.txt"), "rb") && !fopen(at("game\\cache\\esc\\new.txt"), "wb"));
    } else {
        printf("ok (no junction: Wine made none)\n");
    }
    CHECK("brokered requests counted", hos_file_brokered() > 10 && hos_file_denied() > 3);

    /* a malformed request: the broker answers BROKER_E_FRAME and drops the channel */
    uint8_t bad[BFILE_HEAD + 4];
    memset(bad, 0, sizeof bad);
    bad[0] = BFILE_OPEN, bad[1] = 1;
    uint8_t back[64];
    size_t bn = 0;
    CHECK("a malformed request refused", hos_broker_file(bad, sizeof bad, back, sizeof back, &bn) == BROKER_E_FRAME);
    CHECK("and the channel dropped", hos_broker_file(bad, sizeof bad, back, sizeof back, &bn) == -1);
    printf("checks %d\n", checks);
    return failed;
}
"""


def main():
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    wine = shutil.which("wine")
    if not clang or not clang.exists() or not wine:
        print("SKIP: needs LONGSHOT_MINGW and wine")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "broker.c").write_text(BROKER, encoding="utf-8")
        (tmp / "child.c").write_text(CHILD, encoding="utf-8")

        def cc(*args):
            subprocess.run([str(clang), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), *args],
                           cwd=tmp, check=True, timeout=120)

        cc("broker.c", str(ROOT / "host/broker_files_windows.c"), "-o", "broker.exe")
        cc("child.c", str(ROOT / "host/hos_file_windows.c"), "-o", "child.exe")
        files = tmp / "files"
        (files / "game" / "cache").mkdir(parents=True)
        (files / "outside").mkdir()
        (files / "game" / "image.bin").write_bytes(b"image bytes")
        (files / "game" / "language.txt").write_bytes(b"en")
        (files / "outside" / "secret.txt").write_bytes(b"secret")
        env = dict(os.environ, WINEDEBUG="-all", WINEPREFIX=str(tmp / "prefix"), WINEDLLOVERRIDES="mscoree,mshtml=")
        win_root = "Z:" + str(files).replace("/", "\\")
        try:
            r = subprocess.run([wine, str(tmp / "broker.exe"), win_root, "Z:" + str(tmp / "child.exe").replace("/", "\\")],
                               cwd=tmp, env=env, capture_output=True, text=True, errors="replace", timeout=300)
        finally:
            subprocess.run(["wineserver", "-k"], env=env, capture_output=True, timeout=60)
        out = r.stdout.replace("\r", "")
        bad = [line for line in out.splitlines() if line.startswith("FAIL")]
        if bad or r.returncode or "dropped 1" not in out:
            raise SystemExit("FAIL: %s\n%s\n%s" % ("; ".join(bad) or "ended with %d" % r.returncode, out[-3000:], r.stderr[-1500:]))
        if (files / "outside" / "e.bin").exists() or (files / "game" / "new.txt").exists():
            raise SystemExit("FAIL: a file was made outside the roots")
    print("PASS: the broker's file service under Wine: %d checks%s" % (
        out.count("\nok "), "" if "ok a junction out of the cache" in out else " (no link: this Wine made none)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
