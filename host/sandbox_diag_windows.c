/* (longshot, Windows) host/sandbox_diag_windows.h: a debug loop over one process while it loads. Which DLL's
   initialisation failed is read from the process itself, not from what Windows reports (0xc0000142 names no DLL): a
   breakpoint at each DLL's entry point, taken once (its process attach), and one where that call returns to, with what it
   returned. The loader's own lines ("loader snaps": FLG_SHOW_LDR_SNAPS set in the process's PEB before its first
   instruction, no registry value and no administrator needed) come as debug strings. Nothing here is a part of a run
   that loads. tests/test_sandbox_diag_wine.py runs this under Wine. */
#ifdef _WIN32
#include "sandbox_diag_windows.h"
#if defined(_M_X64) || defined(__x86_64__)
#define SBX_DIAG_X64 1
#endif

#define PEB_NT_GLOBAL_FLAG 0xBCu   /* (x64's PEB.NtGlobalFlag) */
#define FLG_SNAPS 0x2u             /* (FLG_SHOW_LDR_SNAPS) */

typedef struct {
    HANDLE process;
    SbxwDiag *d;
    uint8_t entry_byte[SBXW_DIAG_MODULES], entry_armed[SBXW_DIAG_MODULES];
    struct { DWORD tid; int module; uint64_t sp, ret; } call[SBXW_DIAG_OPEN];
    int ncall;
    struct { uint64_t at; uint8_t byte, armed; } back[SBXW_DIAG_OPEN];
    int nback;
    struct { DWORD tid; uint64_t at; } step[SBXW_DIAG_OPEN];   /* (a return's breakpoint to set again after one step) */
    int nstep;
} Watch;

static int peek(HANDLE p, uint64_t at, void *out, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(p, (const void *)(uintptr_t)at, out, n, &got) && got == n;
}
/* one byte of the process's code replaced, its old one in *old */
static int poke(HANDLE p, uint64_t at, uint8_t value, uint8_t *old) {
    void *a = (void *)(uintptr_t)at;
    DWORD was = 0, ignored = 0;
    if (!VirtualProtectEx(p, a, 1, PAGE_EXECUTE_READWRITE, &was)) return 0;
    SIZE_T n = 0;
    const int ok = (!old || peek(p, at, old, 1)) && WriteProcessMemory(p, a, &value, 1, &n) && n == 1;
    VirtualProtectEx(p, a, 1, was, &ignored);
    FlushInstructionCache(p, a, 1);
    return ok;
}
static void snaps_on(HANDLE p) {
    typedef LONG(NTAPI * Query)(HANDLE, int, void *, ULONG, ULONG *);
    Query query = (Query)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    struct { void *status, *peb, *rest[4]; } basic;
    DWORD flags = 0;
    SIZE_T n = 0;
    if (!query || query(p, 0, &basic, sizeof basic, NULL) < 0 || !basic.peb) return;
    const uint64_t at = (uint64_t)(uintptr_t)basic.peb + PEB_NT_GLOBAL_FLAG;
    if (!peek(p, at, &flags, sizeof flags)) return;
    flags |= FLG_SNAPS;
    WriteProcessMemory(p, (void *)(uintptr_t)at, &flags, sizeof flags, &n);
}
static void path_of(HANDLE file, void *base, char *out, size_t cap) {
    wchar_t w[SBXW_PATH_MAX];
    const DWORD n = file ? GetFinalPathNameByHandleW(file, w, SBXW_PATH_MAX, 0) : 0;
    const wchar_t *s = n && n < SBXW_PATH_MAX ? w : NULL;
    if (s && !wcsncmp(s, L"\\\\?\\", 4)) s += 4;
    if (!s || WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL) <= 0)
        snprintf(out, cap, "(a module at %p)", base);
}
static void loaded(Watch *w, HANDLE file, void *base) {
    char path[SBXW_PATH_MAX];
    path_of(file, base, path, sizeof path);
    const uint64_t b = (uint64_t)(uintptr_t)base;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    uint64_t entry = 0;
    uint32_t size = 0x1000;
    if (peek(w->process, b, &dos, sizeof dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        peek(w->process, b + (uint64_t)dos.e_lfanew, &nt, sizeof nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        size = nt.OptionalHeader.SizeOfImage;
        if ((nt.FileHeader.Characteristics & IMAGE_FILE_DLL) && nt.OptionalHeader.AddressOfEntryPoint)
            entry = b + nt.OptionalHeader.AddressOfEntryPoint;
    }
    const int i = sbxw_diag_module(w->d, b, size, entry, path);
    if (i >= 0 && entry) w->entry_armed[i] = (uint8_t)poke(w->process, entry, 0xCC, &w->entry_byte[i]);
}
static void unloaded(Watch *w, void *base) {
    for (int i = w->d->n - 1; i >= 0; i--)
        if (w->d->m[i].base == (uint64_t)(uintptr_t)base) {
            w->entry_armed[i] = 0;
            w->d->m[i].size = 0;   /* (its addresses are no one's now; its name stays in the list) */
            return;
        }
}
static void said(Watch *w, const OUTPUT_DEBUG_STRING_INFO *s) {
    char raw[1024];
    wchar_t wide[SBXW_DIAG_LINE];
    memset(raw, 0, sizeof raw);
    memset(wide, 0, sizeof wide);
    const uint64_t at = (uint64_t)(uintptr_t)s->lpDebugStringData;
    if (s->fUnicode) {
        const size_t n = s->nDebugStringLength < SBXW_DIAG_LINE - 1 ? s->nDebugStringLength : SBXW_DIAG_LINE - 1;
        if (!peek(w->process, at, wide, n * sizeof *wide) ||
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, raw, sizeof raw - 1, NULL, NULL) <= 0)
            return;
    } else {
        const size_t n = s->nDebugStringLength < sizeof raw - 1 ? s->nDebugStringLength : sizeof raw - 1;
        if (!peek(w->process, at, raw, n)) return;
    }
    sbxw_diag_snap(w->d, raw);
}
#if SBX_DIAG_X64
/* the thread's registers read, changed by the caller and written back */
static HANDLE registers(DWORD tid, CONTEXT *c) {
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
    memset(c, 0, sizeof *c);
    c->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (t && !GetThreadContext(t, c)) CloseHandle(t), t = NULL;
    return t;
}
/* a breakpoint of ours at `at` taken: 1, or 0 when it is not ours */
static int ours(Watch *w, DWORD tid, uint64_t at) {
    CONTEXT c;
    for (int i = 0; i < w->d->n; i++) {
        if (!w->entry_armed[i] || w->d->m[i].entry != at) continue;
        poke(w->process, at, w->entry_byte[i], NULL);
        w->entry_armed[i] = 0;
        HANDLE t = registers(tid, &c);
        if (!t) return 1;
        c.Rip = at;
        uint64_t ret = 0;
        if ((DWORD)c.Rdx == DLL_PROCESS_ATTACH && w->ncall < SBXW_DIAG_OPEN && peek(w->process, c.Rsp, &ret, sizeof ret)) {
            sbxw_diag_entered(w->d, i);
            w->call[w->ncall].tid = tid, w->call[w->ncall].module = i, w->call[w->ncall].sp = c.Rsp + 8;
            w->call[w->ncall++].ret = ret;
            int k = 0;
            while (k < w->nback && w->back[k].at != ret) k++;
            if (k == w->nback && k < SBXW_DIAG_OPEN) w->back[k].at = ret, w->back[k].armed = 0, w->nback++;
            if (k < w->nback && !w->back[k].armed) w->back[k].armed = (uint8_t)poke(w->process, ret, 0xCC, &w->back[k].byte);
        }
        SetThreadContext(t, &c);
        CloseHandle(t);
        return 1;
    }
    for (int k = 0; k < w->nback; k++) {
        if (!w->back[k].armed || w->back[k].at != at) continue;
        poke(w->process, at, w->back[k].byte, NULL);
        w->back[k].armed = 0;
        HANDLE t = registers(tid, &c);
        if (!t) return 1;
        c.Rip = at;
        for (int i = w->ncall - 1; i >= 0; i--)
            if (w->call[i].tid == tid && w->call[i].ret == at && w->call[i].sp == c.Rsp) {
                sbxw_diag_returned(w->d, w->call[i].module, (DWORD)c.Rax != 0);
                for (; i + 1 < w->ncall; i++) w->call[i] = w->call[i + 1];
                w->ncall--;
                break;
            }
        for (int i = 0; i < w->ncall; i++)   /* (another call returns here too: set again once this thread is past) */
            if (w->call[i].ret == at && w->nstep < SBXW_DIAG_OPEN) {
                w->step[w->nstep].tid = tid, w->step[w->nstep++].at = at;
                c.EFlags |= 0x100;
                break;
            }
        SetThreadContext(t, &c);
        CloseHandle(t);
        return 1;
    }
    return 0;
}
static int stepped(Watch *w, DWORD tid) {
    int was = 0;
    for (int i = w->nstep - 1; i >= 0; i--) {
        if (w->step[i].tid != tid) continue;
        for (int k = 0; k < w->nback; k++)
            if (w->back[k].at == w->step[i].at && !w->back[k].armed)
                w->back[k].armed = (uint8_t)poke(w->process, w->back[k].at, 0xCC, &w->back[k].byte);
        for (int j = i; j + 1 < w->nstep; j++) w->step[j] = w->step[j + 1];
        w->nstep--, was = 1;
    }
    return was;
}
#else
static int ours(Watch *w, DWORD tid, uint64_t at) { (void)w, (void)tid, (void)at; return 0; }
static int stepped(Watch *w, DWORD tid) { (void)w, (void)tid; return 0; }
#endif

void hos_sbx_diag_watch(HANDLE process, DWORD pid, DWORD timeout_ms, SbxwDiag *d) {
    static Watch w;
    memset(&w, 0, sizeof w);
    sbxw_diag_init(d);
    w.process = process, w.d = d;
    ULONGLONG end = GetTickCount64() + timeout_ms;
    int first_break = 1;
    for (;;) {
        DEBUG_EVENT e;
        if (!WaitForDebugEvent(&e, 100)) {
            if (GetLastError() != ERROR_SEM_TIMEOUT) break;   /* (nothing to watch) */
        } else {
            DWORD how = DBG_CONTINUE;
            if (e.dwProcessId == pid) switch (e.dwDebugEventCode) {
                case CREATE_PROCESS_DEBUG_EVENT:   /* (before the process's first instruction) */
                    snaps_on(process);
                    loaded(&w, e.u.CreateProcessInfo.hFile, e.u.CreateProcessInfo.lpBaseOfImage);   /* (no DllMain: no breakpoint) */
                    if (e.u.CreateProcessInfo.hFile) CloseHandle(e.u.CreateProcessInfo.hFile);
                    break;
                case LOAD_DLL_DEBUG_EVENT:
                    loaded(&w, e.u.LoadDll.hFile, e.u.LoadDll.lpBaseOfDll);
                    if (e.u.LoadDll.hFile) CloseHandle(e.u.LoadDll.hFile);
                    break;
                case UNLOAD_DLL_DEBUG_EVENT: unloaded(&w, e.u.UnloadDll.lpBaseOfDll); break;
                case OUTPUT_DEBUG_STRING_EVENT: said(&w, &e.u.DebugString); break;
                case EXCEPTION_DEBUG_EVENT: {
                    const EXCEPTION_RECORD *x = &e.u.Exception.ExceptionRecord;
                    const uint64_t at = (uint64_t)(uintptr_t)x->ExceptionAddress;
                    if (x->ExceptionCode == (DWORD)EXCEPTION_BREAKPOINT && ours(&w, e.dwThreadId, at)) break;
                    if (x->ExceptionCode == (DWORD)EXCEPTION_SINGLE_STEP && stepped(&w, e.dwThreadId)) break;
                    if (x->ExceptionCode == (DWORD)EXCEPTION_BREAKPOINT && first_break) {   /* (the loader's, for a debugger) */
                        first_break = 0;
                        break;
                    }
                    sbxw_diag_exception(d, x->ExceptionCode, at, e.u.Exception.dwFirstChance != 0);
                    how = DBG_EXCEPTION_NOT_HANDLED;
                    break;
                }
                case EXIT_PROCESS_DEBUG_EVENT:
                    d->exited = 1, d->exit_code = e.u.ExitProcess.dwExitCode;
                    break;
                default: break;
            }
            ContinueDebugEvent(e.dwProcessId, e.dwThreadId, how);
            if (d->exited) break;
        }
        if (GetTickCount64() > end) {
            if (d->timed_out) break;   /* (it would not even end) */
            d->timed_out = 1, end = GetTickCount64() + 5000;
            TerminateProcess(process, 1);
        }
    }
}
#else
typedef int sandbox_diag_windows_unused;   /* (Linux: host/sandbox_linux.c) */
#endif
