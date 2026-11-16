"""Exercise the real wheel ownership publisher and native selector draw hook; no game/GPU."""
from pathlib import Path
import argparse
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]


import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    host = (ROOT / "host/pc_controls.c").read_text(encoding="utf-8")
    record = block(api, "typedef struct MkwVkPcControls {") + " MkwVkPcControls;"
    publisher = block(menu, "void pc_wheel_native_visibility(")
    close = block(menu, "void pc_wheel_close(")
    projection = block(host, "int hos_pc_wheel_hide(")
    import sys
    sys.path.insert(0,str(ROOT/'nx2'))
    import oot_pc_controls as hooks
    draw_site=next(site for site in hooks.SITES if site[0]==0x8379bc90)
    assert draw_site[1]==0x3946a008
    hook=draw_site[2]
    assert all(site[0]!=0x80794368 for site in hooks.SITES), "cached projection setup cannot hide a live selector"
    fixture = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
RECORD
struct Ctx { uint64_t x[32]; uint8_t vreg[32][16]; };
static MkwVkPcControls controls;
static MkwVkPcControls* shared() { return &controls; }
struct Host { MkwVkPcControls* (*pc_controls)(); } host_value{shared}, *host=&host_value;
enum { HOS_OPT_PC_CONTROLS=1,HOS_OPT_ITEM_WHEEL=2 };
static int enabled=1,wheels=1;
static uint32_t pads;
static uint64_t vt=0x84c0d430ULL;
int rx_option(int id, int) { return id==HOS_OPT_PC_CONTROLS ? enabled : wheels; }
uint32_t hos_pad_raw() { return pads; }
uint64_t recomp_load64(Ctx*, uint64_t address) { assert(address==0x200000); return vt; }
static uint64_t close_entry=0x802eda10ULL;
static int closes;
static uint8_t close_state=1;
template<class T> T pc_read(uint64_t address) { return T(address==0x200000 ? vt : address==0x200000+422 ? close_state : address==0x84c0d430ULL+0x240 ? close_entry : 0); }
uint64_t pc_guest_call(void*,uint64_t entry,uint64_t screen) { assert(entry==0x802eda10 && screen==0x200000); ++closes; return 0; }
CLOSE
PUBLISHER
PROJECTION
static Ctx frame() { Ctx c; std::memset(&c,0x5a,sizeof c); c.x[0]=0x200000; return c; }
static int draws;
static void draw(Ctx* c) { HOOK ++draws; }
static void unchanged() { Ctx c=frame(), old=c; int before=draws; draw(&c); assert(draws==before+1 && !std::memcmp(&c,&old,sizeof c)); }
static void hidden() { Ctx c=frame(), old=c; int before=draws; draw(&c); assert(draws==before && !std::memcmp(&c,&old,sizeof c)); }
int main() {
    pc_wheel_close(nullptr,0x200000); assert(closes==1);
    close_state=2; pc_wheel_close(nullptr,0x200000); assert(closes==1); // Never restart Closing.
    close_state=0; pc_wheel_close(nullptr,0x200000); assert(closes==1); // Closed is also a no-op.
    close_state=3; pc_wheel_close(nullptr,0x200000); assert(closes==1); // Unknown state cannot start a transition.
    close_state=1;
    vt=0x84c08300; pc_wheel_close(nullptr,0x200000); assert(closes==1);
    vt=0x84c0d430; close_entry=0; pc_wheel_close(nullptr,0x200000); assert(closes==1);
    close_entry=0x802eda10;
    unchanged(); // Native fallback before the replacement has successfully opened.
    pc_wheel_native_visibility(true,false); hidden();
    pc_wheel_native_visibility(false,false); hidden(); // Released key: native closing animation is still hidden.
    for(int n=0;n<90;++n) { pc_wheel_native_visibility(false,false); hidden(); }
    vt=0x84c08300; unchanged(); // HUD and unrelated screens are unaffected.
    vt=0x84c0d430;
    pads=1u<<5; unchanged(); assert(!controls.wheel_native_hidden); // Physical controller wins.
    pads=0; unchanged();
    pc_wheel_native_visibility(true,false); hidden(); // Keyboard can claim a subsequent opening.
    pc_wheel_native_visibility(false,true); unchanged(); // Failed wheel input/data restores native fallback.
    pc_wheel_native_visibility(true,false); enabled=0; unchanged(); assert(!controls.wheel_native_hidden);
    enabled=1; unchanged();
    pc_wheel_native_visibility(true,false);wheels=0;unchanged();assert(!controls.wheel_native_hidden);wheels=1;
    host=nullptr; pc_wheel_native_visibility(true,false); assert(!controls.wheel_native_hidden);
    host=&host_value; host_value.pc_controls=nullptr; pc_wheel_native_visibility(true,false);
    assert(!controls.wheel_native_hidden);
}
'''.replace("CLOSE", close).replace("HOOK", hook).replace("RECORD", record).replace("PUBLISHER", publisher).replace("PROJECTION", projection)
    with tempfile.TemporaryDirectory(prefix="wheel-visibility-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: native column hidden through release/close; controller, disabled mode and invalid data restore native drawing")


if __name__ == "__main__":
    main()
