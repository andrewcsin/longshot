"""The shared map canvas: hide only its minimap draw, preserve its update and restore every projection bit.

Hidden says once a run, in the log, that it reached a gameplay canvas: the line a test plan checks for Hidden engaged."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    hook = getattr(oot_patches, "patch_hud_screen", None)
    assert hook, "map visibility needs a scoped screen-update hook, not construction-time hiding"
    authored = '#include "a64.h"\n' + oot_patches.MENU_TICK_HEAD + '    if (c->x[1] == 1) { render(c); return; }\n    if (c->x[1] == 2) TAILCALL(render);\n    render(c);\n}\n'
    patched = hook(authored)
    assert patched and hook(patched) == patched
    assert hook("unrelated") is None
    assert "patch_hud_screen(out) if protect_hearts else None" in (ROOT / "nx2/oot_patches.py").read_text()
    host = (ROOT / "host/oot_hud.c").read_text()
    host = "".join(line for line in host.splitlines(keepends=True) if not line.startswith("#include"))
    source = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#define A64_NOESC
#define TAILCALL(f) do { f(c); return; } while (0)
#define HOS_OPT_HUD_MODE 62
typedef struct { uint64_t x[32]; unsigned char vreg[32][16]; } Ctx;
typedef void (*A64Fn)(Ctx *);
static unsigned char memory[0x10000];
static int mode = 0, reads, writes, rendered, expect_hidden;
static uint64_t canvas = 0x1000 + 0x1b8 + 8;
static void *ptr(uint64_t a, unsigned n) { assert(a >= 0x1000 && a+n <= sizeof memory); return memory+a; }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; uint64_t v; reads++; memcpy(&v,ptr(a,8),8); return v; }
static uint32_t recomp_load32(Ctx *c, uint64_t a) { (void)c; uint32_t v; reads++; memcpy(&v,ptr(a,4),4); return v; }
static uint8_t recomp_load8(Ctx *c, uint64_t a) { (void)c; reads++; return *(uint8_t *)ptr(a,1); }
static void recomp_store32(Ctx *c, uint64_t a, uint32_t v) { (void)c; writes++; memcpy(ptr(a,4),&v,4); }
static void put64(uint64_t a,uint64_t v) { memcpy(ptr(a,8),&v,8); }
static void put32(uint64_t a,uint32_t v) { memcpy(ptr(a,4),&v,4); }
static void putf(uint64_t a,float f) { memcpy(ptr(a,4),&f,4); }
static int options;
int rx_option(int id,int otherwise) { assert(id==HOS_OPT_HUD_MODE && otherwise==1); options++; return mode; }
static int engaged_lines, other_lines;
void hos_log(const char *fmt, ...) {
    char line[256]; va_list a; va_start(a, fmt); vsnprintf(line, sizeof line, fmt, a); va_end(a);
    if (!strcmp(line, "hud: Hidden: the gameplay HUD's map hidden (the first time this run)")) engaged_lines++;
    else other_lines++;
}
HOST
static const unsigned coefficients[] = {0,5,16,21};
static void render(Ctx *c) {
    rendered++;
    for (unsigned i=0;i<4;i++) {
        float f; memcpy(&f,ptr(canvas+4*coefficients[i],4),4);
        assert(expect_hidden ? f==0 : f!=0);
    }
    c->x[0]=0x1234; // the wrapper preserves the update's register results, not its entry registers
}
PATCHED
static void setup(float x,float scale) {
    memset(memory,0,sizeof memory);
    put64(0x1000,0x84c08300ULL);
    put64(0x1000+40,0x2000); put64(0x2000+128,0x3000);
    put64(0x3000+0xf8,0x4000); put64(0x4000+0x18,0x5000);
    strcpy(ptr(0x5000,11),"MapMenu_00");
    put64(0x4000+0x20,0x6000); put64(0x3000+0x100,0x7000);
    put32(0x3000+0x13c,0xffff0002u); // the pane count is the low half
    put64(0x6000,0x5100); strcpy(ptr(0x5100,6),"Other");
    put64(0x6008,0x5200); strcpy(ptr(0x5200,13),"N_MapIcon_00");
    putf(0x7000+0xb0+0x4c,x); putf(0x7000+0xb0+0x50,-644);
    putf(canvas,2.0f/3840*scale); putf(canvas+20,(2.0f/2160)*scale);
    putf(canvas+64,2.0f/3840*scale); putf(canvas+84,(-2.0f/2160)*scale);
}
static void run(int hidden) {
    for (int path=0;path<3;path++) {
    Ctx c={0}; c.x[0]=0x1000; c.x[1]=path;
    unsigned char before[sizeof memory]; memcpy(before,memory,sizeof memory);
    expect_hidden=hidden; rendered=reads=writes=0;
    hos_oot_hud_start(); // (rx_start: the start's mode, once)
    const int asked=options;
    f_802f1380(&c);
    assert(options==asked); // (the update hook reads only hos_oot_hud_hide, never the option)
    assert(rendered==1 && c.x[0]==0x1234);
    assert(!memcmp(before,memory,sizeof memory)); // no retained projection, layout or saved-state change
    assert(hidden ? writes==8 : writes==0);
    }
}
int main(void) {
    for(int shape=0;shape<2;shape++) {
        float scale=shape ? (2448.0f/1848)/(16.0f/9) : 1;
        setup(1490,scale); mode=1; run(0); assert(!reads);
        assert(engaged_lines==(shape ? 1 : 0)); // (Normal says nothing)
        mode=0; run(1);
        assert(engaged_lines==1); // (Hidden on a gameplay canvas: said once, however often it hides it)
        putf(0x7000+0xb0+0x4c,0); run(0); // full map, including its vertical slide
        putf(0x7000+0xb0+0x4c,1490); run(1); // back to gameplay, same canvas
        putf(0x7000+0xb0+0x4c,NAN); run(0);
        setup(1490,scale); put64(0x1000,0xdeadbeef); run(0);
        setup(1490,scale); put64(0x1000+40,0); run(0);
        setup(1490,scale); put32(0x3000+0x13c,0); run(0);
        setup(1490,scale); strcpy(ptr(0x5200,13),"Unknown"); run(0);
        setup(1490,scale); putf(canvas+84,0.1f); run(0); // unknown projection stays visible
    }
    assert(engaged_lines==1 && !other_lines);
    puts("PASS: minimap/full-map transitions, scoped projection restoration, unknown layouts, zero Normal reads, and "
         "Hidden's one log line");
}
'''.replace("HOST", host).replace("PATCHED", patched.replace('#include "a64.h"\n', ""))
    with tempfile.TemporaryDirectory(prefix="longshot-hud-map-") as temp:
        c, exe = Path(temp) / "map.c", Path(temp) / "map"
        c.write_text(source)
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", str(c), "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
