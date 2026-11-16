"""Exercise the actual pre-HID tap gate and direct native equip path, without a game/GPU."""
from pathlib import Path
import argparse,subprocess,tempfile
RUN_ALL_ARGS=['--cxx','{cxx}']
ROOT=Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
def main():
 p=argparse.ArgumentParser();p.add_argument('--cxx',default='clang++');a=p.parse_args();s=(ROOT/'gpu/vk/vk_menu.cpp').read_text()
 native='\n'.join(block(s,k) for k in ['int pc_wheel_cycle_index(','bool pc_wheel_cycle_live(','void pc_wheel_quick_tick('])
 fixture=r'''
#include <cassert>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
enum {HOS_SW_L=6,HOS_SW_R=7,HOS_BIND_KEY=0};
static uint64_t now=1000;static bool r=false,q=false,focused=true;static uint32_t pad=0;
static int equipped=0,equips=0,nuts=13;
static std::unordered_map<uint64_t,uint64_t> memory;
constexpr uint64_t db=0x200000,game=0x300000;
const char* names[]={"Item_DekuStick","Weapon_Range_SlingShot","Item_DekuNut","Pouch_Amiibo"};
template<class T>T pc_read(uint64_t at){return T(memory[at]);}
std::string pc_item_key(uint64_t s){return s>=100 && s<104 ? names[s-100] : "";}
int pc_wheel_quantity(const std::string& k){return k=="Item_DekuNut"?nuts:10;}
uint64_t pc_guest_call(void*,uint64_t entry,uint64_t a=0,uint64_t b=0,uint64_t c=0,uint64_t=0,uint64_t=0){
 switch(entry){
 case 0x80a8f690:assert(a==db);return 0x400000;
 case 0x8019b6e0:assert(a==db && b==0 && c==1);return 10+equipped;
 case 0x833c6860:assert(a==db && b>=0x800000 && b<0x800040);return 10+(b-0x800000)/16;
 case 0x8002a520:return 0x700000;
 case 0x80d666a0:return 0x900000+b*16;
 case 0x8002a4c0:return 0x800000+(a-0x900000);
 case 0x81231c00:assert(a==db && b==0 && c>=10 && c<14);equipped=int(c-10);++equips;return 1;
 default:assert(false && "tap must not call any native screen/menu methods");return 0;
 }
}
uint64_t GetTickCount64(){return now;}void* app_window(){return (void*)1;}
void* GetForegroundWindow(){return (void*)(uintptr_t)(focused?1:0);}
int GetAsyncKeyState(int k){return (k=='R'?r:k=='Q'?q:false)?0x8000:0;}
struct Options {int pc_controls=1,item_wheels=1,pc_wheel_quick=1,pc_wheel_hold_ms=180;}opts;
std::atomic<bool> open_now{false};std::atomic<uint64_t> pc_hud_stamp{1000};std::atomic<int> pc_wheel_key_block{0};
struct Host {uint32_t(*pad_raw)();int(*binding)(int,int,int);};
uint32_t pads(){return pad;}int bind(int,int b,int slot){return slot?0:b==7?'R':'Q';}
Host host_value{pads,bind},*host=&host_value;
NATIVE
int main(){
 memory[0x84c9e0d0]=0x210000;memory[0x210000]=db;memory[db+0x498]=4;memory[db+0x4a0]=0x500000;
 memory[0x84c9e2a8]=0x310000;memory[0x310000]=game;
 memory[0x400000+8]=1;memory[0x400000+0x10]=0x410000;memory[0x410000]=0x420000;
 for(int i=0;i<4;++i){memory[0x500000+i*8]=0x600000+i*16;memory[0x600000+i*16]=0;memory[0x600000+i*16+4]=i;memory[0x800000+i*16]=100+i;}
 auto tick=[](int ms=0){now+=ms;pc_hud_stamp=now;pc_wheel_quick_tick(nullptr);};
 tick();r=true;tick();assert(pc_wheel_key_block==192 && equips==0);tick(100);assert(equips==0);
 r=false;tick();assert(equipped==1 && equips==1 && pc_wheel_key_block==192);
 q=true;tick();q=false;tick(100);assert(equipped==0 && equips==2);
 r=true;tick();tick(180);assert(pc_wheel_key_block==64 && equips==2);r=false;tick();assert(equips==2); // Held key reaches native menu; release is not a quick equip.
 nuts=0;equipped=1;assert(pc_wheel_cycle_live(nullptr,1));assert(equipped==0); // Skip depleted items and non-equippable Amiibo action.
 focused=false;r=true;tick();assert(pc_wheel_key_block==0);focused=true;tick();r=false;tick();assert(equips==3); // Returning focus cannot turn a foreign held key into a tap.
 pad=1;r=true;tick();assert(pc_wheel_key_block==0);r=false;pad=0;tick();assert(equips==3);
 opts.pc_wheel_quick=0;r=true;tick();assert(pc_wheel_key_block==0 && equips==3);r=false;tick();
 opts.pc_wheel_quick=1;tick();r=true;tick();
 pc_wheel_quick_tick(nullptr,true);assert(pc_wheel_key_block==0 && equips==3);
 r=false;tick(100);assert(equips==3); // A note released after instrument ownership cannot equip.
 memory[db+0x498]=0;assert(!pc_wheel_cycle_live(nullptr,1));assert(equips==3);
}
'''.replace('NATIVE',native)
 with tempfile.TemporaryDirectory() as tmp:
  p=Path(tmp);(p/'quick.cpp').write_text(fixture)
  subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror',str(p/'quick.cpp'),'-o',str(p/'quick.exe')],check=True);subprocess.run([str(p/'quick.exe')],check=True)
 print('PASS: actual tap gate suppresses modal input; direct equip, hold passthrough, focus/pad cancellation and invalid data')
if __name__=='__main__':main()
