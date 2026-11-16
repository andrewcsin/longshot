"""Run the real wheel input function with a small native UI model, without a game/GPU."""
from pathlib import Path
import argparse,subprocess,tempfile
RUN_ALL_ARGS=['--cxx','{cxx}']
ROOT=Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
def main():
 p=argparse.ArgumentParser();p.add_argument('--cxx',default='clang++');a=p.parse_args()
 s=(ROOT/'gpu/vk/vk_menu.cpp').read_text()
 helpers='\n'.join(block(s,k) for k in ['struct PcWheelView {','int pc_wheel_cycle_index(','void pc_wheel_select(','void pc_wheel_pointer(','void pc_wheel_tick_impl('])
 helpers=helpers.replace('struct PcWheelView {', 'struct PcWheelView {',1).replace('std::vector<std::string> labels, keys;\n}', 'std::vector<std::string> labels, keys;\n};',1)
 fixture=r'''
#include <cassert>
#include <cmath>
#include <atomic>
#include <mutex>
#include <vector>
#include <string>
#include <cstdint>
#include <unordered_map>
enum {HOS_SW_R=7,HOS_SW_L=6,HOS_BIND_KEY=0,HOS_BIND_PAD=1,HOS_PAD_N=16};
struct POINT {int x,y;};struct RECT {int left,top,right,bottom;};
static uint64_t now=1000;static int selected=0,closes=0,ownership=0,moves=0;static bool r=false,q=false;static uint32_t pad=0;
static POINT cursor{540,540};static bool focused=true;
uint64_t GetTickCount64(){return now;}
void* app_window(){return (void*)1;}
void* GetForegroundWindow(){return (void*)(uintptr_t)(focused?1:0);}
int GetAsyncKeyState(int k){return (k=='R'?r:k=='Q'?q:false)?0x8000:0;}
bool GetClientRect(void*,RECT* p){*p={0,0,1080,1080};return true;}
bool ClientToScreen(void*,POINT*){return true;}bool ScreenToClient(void*,POINT*){return true;}
bool SetCursorPos(int x,int y){cursor={x,y};return true;}bool GetCursorPos(POINT*p){*p=cursor;return true;}
struct Options {int pc_controls=1,item_wheels=1,pc_wheel_quick=1,pc_wheel_hold_ms=180,pc_wheel_deadzone=75,pc_wheel_sensitivity=100;}opts;
std::atomic<bool> open_now{false};std::atomic<uint64_t> pc_hud_stamp{0},pc_wheel_stamp{0};std::mutex pc_wheel_mutex;
constexpr uint64_t screen=0x200000,widget=0x300000,generic=0x400000,db=0x500000;
std::unordered_map<uint64_t,uint64_t> memory;
template<class T>T pc_read(uint64_t at){if(at==generic+0x4c)return T(selected);return T(memory[at]);}
uint64_t pc_guest_call(void*,uint64_t entry,uint64_t a=0,uint64_t b=0,uint64_t c=0,uint64_t=0,uint64_t=0){
 if(entry==0x83794350){assert(a==generic && b<4);selected=(int)b;}
 if(entry==0x833e9800){assert(a==widget && b<4 && (int)c==selected);++moves;}
 if(entry==0x833e8f50){assert(a==widget && (int)b==selected);}
 return 0;
}
std::string pc_item_key(uint64_t){return "";}std::string pc_item_label(uint64_t){return "";}
void pc_wheel_close(void*,uint64_t){++closes;}
void pc_wheel_native_visibility(bool claim,bool reset){if(reset)ownership=0;else if(claim)ownership=1;else if(ownership==1)ownership=2;}
struct Host {uint32_t(*pad_raw)();int(*binding)(int,int,int);void(*pc_menu_focus)(uint64_t);void(*pc_mouse)(int*,int*,int*,int*,uint32_t*,int*);};
uint32_t pads(){return pad;}int bind(int set,int b,int slot){return set==HOS_BIND_KEY && !slot?(b==7?'R':'Q'):-1;}
void focus(uint64_t){}void mouse(int*x,int*y,int*w,int*h,uint32_t*,int*){*x=cursor.x;*y=cursor.y;*w=*h=1080;}
Host host_value{pads,bind,focus,mouse},*host=&host_value;
VIEW
PcWheelView pc_wheel_view;
void pc_wheel_quick_tick(void*,bool=false){}
FUNCTIONS
int main(){
 memory[screen]=0x84c0d430;memory[screen+0x2b0]=widget;memory[widget+0x68]=generic;
 memory[0x84c9e0d0]=0x600000;memory[0x600000]=db;memory[db+0x498]=4;memory[db+0x4a0]=0x700000;
 for(int i=0;i<4;++i){memory[0x700000+i*8]=0x800000+i*16;memory[0x800000+i*16]=uint64_t(-1);}
 auto tick=[](){pc_wheel_tick_impl(nullptr,screen);};
 r=true;tick();assert(selected==0 && pc_wheel_view.active && ownership==1);
 cursor.y=940;tick();assert(selected==2 && pc_wheel_view.pointer_y>0 && moves==1);
 r=false;tick();assert(selected==2 && closes==1 && ownership==2);
 q=true;now+=50;tick();assert(selected==2 && pc_wheel_view.active);q=false;tick();
 opts.pc_wheel_quick=0;r=true;now+=50;tick();assert(selected==2 && pc_wheel_view.active);r=false;tick();
 float x=0,y=0;pc_wheel_pointer(x,y,.1f,0,2.f,.42f);assert(std::abs(x-.2f)<.0001f);
 pc_wheel_pointer(x,y,1,1,3,.42f);assert(std::abs(std::sqrt(x*x+y*y)-.42f)<.0001f);
 assert(pc_wheel_cycle_index(0,0,1)==-1 && pc_wheel_cycle_index(-1,4,1)==-1);
 pad=1;tick();assert(!pc_wheel_view.active && ownership==0);pad=0;
 opts.pc_controls=0;tick();assert(ownership==0);
}
'''
 view=helpers[:helpers.index('int pc_wheel_cycle_index(')];funcs=helpers[helpers.index('int pc_wheel_cycle_index('):]
 fixture=fixture.replace('VIEW',view).replace('FUNCTIONS',funcs)
 with tempfile.TemporaryDirectory() as tmp:
  p=Path(tmp);(p/'wheel.cpp').write_text(fixture)
  subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror',str(p/'wheel.cpp'),'-o',str(p/'wheel.exe')],check=True)
  subprocess.run([str(p/'wheel.exe')],check=True)
 print('PASS: real held-wheel input, mouse selection/gain/clamp, immediate display and controller fallback')
if __name__=='__main__':main()
