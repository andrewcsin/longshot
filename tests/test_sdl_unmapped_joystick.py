"""Joysticks SDL lists but has no gamepad mapping for: the real loader, listing and log call, without SDL or a controller.

SDL_GetGamepads (hos_sdl_pads_list) leaves such a joystick out, so the game never opened it and the log only said that no
controller was found. hos_sdl_unmapped_list names them and note_unmapped_joysticks (host/pad_sdl.c) logs each once.
Covers SDL2 and SDL3: mapped joysticks left out, name/vid/pid/GUID in the line, a quote in a name, missing optional
calls, allocation ownership, a line once per joystick, another for a new one, and still one for each after many have come
and gone.
Run against --source <base checkout> the check stops because the new functions are not there.
python -I -B tests/test_sdl_unmapped_joystick.py [--cc compiler] [--source repository]   (the compiler: CC, else gcc or clang)
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from compiler_command import parse_compiler
from srccut import between, block

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]


PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
typedef void *HMODULE;
typedef void (*FARPROC)(void);
static FARPROC GetProcAddress(HMODULE module, const char *name);
static char logged[8192];
static void hos_log(const char *format, ...) {
    char message[1024];   /* host/hos_thread.c's real per-message limit */
    va_list ap;
    va_start(ap, format);
    vsnprintf(message, sizeof message, format, ap);
    va_end(ap);
    strncat(logged, message, sizeof logged - strlen(logged) - 1);
    strncat(logged, "\n", sizeof logged - strlen(logged) - 1);
}
static int version;
#define CALL(type, fn) ((type)f.fn)
enum { HOS_SDL_JOY_DESC = 200 };
'''

FIXTURE = r'''
enum { NO_VENDOR = 1, NO_GUID = 2, NO_NAME = 8, NO_ISPAD = 16, NO_LIST = 32 };
static int missing, checks, failures, frees, unexpected_calls;
static uint32_t listed[4];       /* SDL3: the joystick instance ids SDL lists */
static int listed_n;
static uint32_t *allocated;
static void dummy(void) { unexpected_calls++; }
/* The logger remembers the ids it has said (it must, to say each once), so each pass uses ids of its own: `base` is the
   known gamepad's instance id (SDL2: device index 0), base + 2 * j the id of device index j. Every other one has no mapping. */
static uint32_t base;
static uint32_t id_of(int n) { return base + (uint32_t)(n - 7); }   /* (the test's names: 7 the gamepad, 9 and 11 unknown) */
static int mapped3(uint32_t id) { return id == base; }
static const char *name_of(unsigned key) { return key == base ? "Known pad" : key == base + 2 ? "Fake Nova \"Pro\"" : "Other pad"; }
static HosSdlGuid guid_for(unsigned key) {
    HosSdlGuid guid = {{0}};
    const unsigned char bytes[16] = {3,0,0x6c,0x2e,0x37,0x35,0,0,0x0f,0x10,0,0,0,0,0,(unsigned char)(key - base + 7)};
    memcpy(guid.data, bytes, sizeof bytes);
    return guid;
}
static uint32_t *get_joysticks(int *count) {
    *count = listed_n;
    allocated = malloc(sizeof listed);
    memcpy(allocated, listed, sizeof listed);
    return allocated;
}
static void free_list(void *ptr) { if (ptr != allocated) unexpected_calls++; frees++; free(ptr); allocated = NULL; }
static _Bool is_gamepad3(uint32_t id) { return mapped3(id); }
static const char *name3(uint32_t id) { return name_of(id); }
static uint16_t vendor3(uint32_t id) { (void)id; return 0x3537; }
static uint16_t product3(uint32_t id) { (void)id; return 0x100f; }
static HosSdlGuid guid3(uint32_t id) { return guid_for(id); }
/* SDL2: by device index; the instance id at index j is the one listed there */
static int num_joysticks2(void) { return listed_n; }
static int is_controller2(int j) { return mapped3(listed[j]); }
static const char *name2(int j) { return name_of(listed[j]); }
static uint16_t vendor2(int j) { (void)j; return 0x3537; }
static uint16_t product2(int j) { (void)j; return 0x100f; }
static HosSdlGuid guid2(int j) { return guid_for(listed[j]); }
static int32_t instance2(int j) { return (int32_t)listed[j]; }
#define ANSWER(sym3, sym2, bit, fn3, fn2) \
    if (!strcmp(name, version == 3 ? sym3 : sym2)) return missing & (bit) ? NULL : (FARPROC)(version == 3 ? (FARPROC)fn3 : (FARPROC)fn2)
static FARPROC GetProcAddress(HMODULE module, const char *name) {
    (void)module;
    if (!strcmp(name, "SDL_GetJoysticks")) return missing & NO_LIST ? NULL : (FARPROC)get_joysticks;
    if (!strcmp(name, "SDL_free")) return (FARPROC)free_list;
    ANSWER("SDL_IsGamepad", "SDL_IsGameController", NO_ISPAD, is_gamepad3, is_controller2);
    ANSWER("SDL_GetJoystickNameForID", "SDL_JoystickNameForIndex", NO_NAME, name3, name2);
    ANSWER("SDL_GetJoystickVendorForID", "SDL_JoystickGetDeviceVendor", NO_VENDOR, vendor3, vendor2);
    ANSWER("SDL_GetJoystickProductForID", "SDL_JoystickGetDeviceProduct", NO_VENDOR, product3, product2);
    ANSWER("SDL_GetJoystickGUIDForID", "SDL_JoystickGetDeviceGUID", NO_GUID, guid3, guid2);
    if (!strcmp(name, "SDL_NumJoysticks")) return (FARPROC)num_joysticks2;
    if (!strcmp(name, "SDL_JoystickGetDeviceInstanceID")) return (FARPROC)instance2;
    if (strstr(name, "Serial") || strstr(name, "Path")) unexpected_calls++;
    return dummy;   /* required unrelated entry points are resolved, never called */
}
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr,"FAIL SDL%d line %d: %s\n  %s\n",version,__LINE__,#c,logged); failures++; } } while (0)
static void set_listed(int n, uint32_t a, uint32_t b, uint32_t c) { listed_n = n; listed[0] = a; listed[1] = b; listed[2] = c; }
static void load(int absent) {
    memset(&f, 0, sizeof f);
    missing = absent;
    frees = 0;
    logged[0] = 0;
    CHECK(get_all((HMODULE)(uintptr_t)1, version == 3));
}
int main(void) {
    for (version = 2; version <= 3; version++) {
        int32_t ids[16];
        char desc[16][HOS_SDL_JOY_DESC];
        base = version == 3 ? 107 : 7;

        /* a known pad (7) and an unknown one (9): only the unknown one is listed, with what identifies it */
        set_listed(2, id_of(7), id_of(9), 0);
        load(0);
        CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 1);
        CHECK(ids[0] == (int32_t)id_of(9));
        CHECK(strstr(desc[0], "\"Fake Nova \"Pro\"\"") != NULL);   /* (the name goes in as it is, a quote in it too) */
        CHECK(strstr(desc[0], "vid=3537 pid=100f") != NULL);
        CHECK(strstr(desc[0], "guid=03006c2e37350000" "0f10" "0000000000" "09") != NULL);
        CHECK(version == 2 || (frees == 1 && !allocated));   /* (SDL3's list is SDL's: freed once) */

        /* nothing unmapped: nothing listed */
        set_listed(1, id_of(7), 0, 0);
        CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 0);

        /* the max cuts the list, and SDL3's list is still freed */
        set_listed(3, id_of(9), id_of(11), id_of(13));
        frees = 0;
        CHECK(hos_sdl_unmapped_list(ids, desc, 1) == 1);
        CHECK(version == 2 || frees == 1);

        /* optional calls missing: the line still comes, with what is left */
        set_listed(2, id_of(7), id_of(9), 0);
        load(NO_VENDOR | NO_GUID);
        CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 1);
        CHECK(strstr(desc[0], "vid=0000 pid=0000 guid=unavailable") != NULL);

        /* calls the listing cannot do without: an empty list, never a crash */
        load(NO_NAME);
        CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 0);
        if (version == 3) {   /* (SDL2's get_all already requires SDL_IsGameController) */
            load(NO_ISPAD);
            CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 0);
            load(NO_LIST);
            CHECK(hos_sdl_unmapped_list(ids, desc, 16) == 0);
        }

        /* the log: one line for the joystick, however often the scan runs; another line for a joystick that arrives */
        set_listed(2, id_of(7), id_of(9), 0);
        load(0);
        note_unmapped_joysticks();
        note_unmapped_joysticks();
        CHECK(strstr(logged, "hid: SDL lists a joystick it has no gamepad mapping for") != NULL);
        CHECK(strstr(logged, "vid=3537 pid=100f") != NULL);
        CHECK(strstr(logged, "SDL_GAMECONTROLLERCONFIG") != NULL);
        {
            const char *first = strstr(logged, "no gamepad mapping for");
            CHECK(first && !strstr(first + 1, "no gamepad mapping for"));
        }
        set_listed(3, id_of(7), id_of(9), id_of(11));
        note_unmapped_joysticks();
        {
            const char *first = strstr(logged, "no gamepad mapping for");
            const char *second = first ? strstr(first + 1, "no gamepad mapping for") : NULL;
            CHECK(second && !strstr(second + 1, "no gamepad mapping for"));
        }
        printf("SDL%d: %s\n", version, logged);
        /* a hundred joysticks coming and going one at a time, more than were once remembered: each new one is still said,
           and one that stays is not said again */
        int said_each = 1, said_once = 1;
        for (int k = 0; k < 100; k++) {
            set_listed(2, id_of(7), id_of(101 + 2 * k), 0);
            logged[0] = 0;
            note_unmapped_joysticks();
            said_each &= strstr(logged, "no gamepad mapping for") != NULL;
            logged[0] = 0;
            note_unmapped_joysticks();
            said_once &= !logged[0];
        }
        CHECK(said_each);
        CHECK(said_once);
        CHECK(!unexpected_calls);
    }
    printf("%s: %d checks, %d failures; unmapped joysticks, SDL2/SDL3\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or "clang")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    sdl = (args.source / "host/hos_sdl.c").read_text(encoding="utf-8")
    pad = (args.source / "host/pad_sdl.c").read_text(encoding="utf-8")
    state = between(sdl, "static struct {\n    void *InitSubSystem", "} f;") + "} f;"
    guid = re.search(r"typedef struct \{[^}]*\} HosSdlGuid;", sdl).group(0)
    code = PRELUDE + state + "\n" + guid + "\n"
    code += block(sdl, "static int get_all(") + "\n"
    code += block(sdl, "static void joystick_describe(") + "\n"
    code += block(sdl, "int hos_sdl_unmapped_list(") + "\n"
    code += block(pad, "static void note_unmapped_joysticks(") + "\n"
    code += FIXTURE
    with tempfile.TemporaryDirectory(prefix="longshot-unmapped-joystick-") as temp:
        src, exe = Path(temp) / "test.c", Path(temp) / "test.exe"
        src.write_text(code, encoding="utf-8")
        subprocess.run(parse_compiler(args.cc) + ["-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
