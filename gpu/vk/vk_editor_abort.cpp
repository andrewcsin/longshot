// (longshot) See vk_editor_abort.h. The handler allocates nothing and takes no lock: static buffers, hand-written hex, CreateFileA / WriteFile.
#include "vk_editor_abort.h"

#ifdef _WIN32   // (the net is Windows-only; elsewhere install() does nothing)

#include <windows.h>

#include <csignal>
#include <cstdlib>
#include <exception>

namespace editor_abort {
namespace {

char g_line[512];
size_t g_len;

void put(const char* s) {
    while (*s && g_len < sizeof g_line - 1) g_line[g_len++] = *s++;
}

void put_hex(unsigned long long v) {
    static const char digits[] = "0123456789abcdef";
    char tmp[17];
    int n = 0;
    do tmp[n++] = digits[v & 15], v >>= 4;
    while (v && n < 16);
    put("0x");
    while (n && g_len < sizeof g_line - 1) g_line[g_len++] = tmp[--n];
}

void flush(HANDLE file, HANDLE err) {
    g_line[g_len++] = '\n';
    DWORD wrote = 0;
    if (file != INVALID_HANDLE_VALUE) WriteFile(file, g_line, (DWORD)g_len, &wrote, nullptr);
    if (err && err != INVALID_HANDLE_VALUE) WriteFile(err, g_line, (DWORD)g_len, &wrote, nullptr);
    g_len = 0;
}

void write_stack(const char* why) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1)) return;   // (a second abort while writing: nothing more)
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    HANDLE file = CreateFileA("longshot_editor_abort.txt", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    g_len = 0;
    put("map editor: ABORT: "), put(why), flush(file, err);
    for (USHORT i = 0; i < n; i++) {
        HMODULE mod = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)frames[i], &mod) && mod) GetModuleFileNameA(mod, name, sizeof name);
        const char* base = name;
        for (const char* p = name; *p; p++)
            if (*p == '\\' || *p == '/') base = p + 1;
        put("  frame "), put_hex(i), put(": "), put(base), put(" + "), put_hex((unsigned long long)((const char*)frames[i] - (const char*)mod)), flush(file, err);
    }
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

void on_abort(int) { write_stack("SIGABRT (a failed assertion, or abort())"); }
void on_terminate() {
    write_stack("std::terminate (an uncaught exception)");
    std::abort();
}

}  // namespace

void install() {
    static bool done = false;
    if (done) return;
    done = true;
    std::signal(SIGABRT, on_abort);
    std::set_terminate(on_terminate);
}

}  // namespace editor_abort
#else

namespace editor_abort {
void install() {}
}  // namespace editor_abort

#endif
