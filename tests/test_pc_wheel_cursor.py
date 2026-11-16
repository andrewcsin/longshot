"""Exercise actual cursor ownership and WM_SETCURSOR routing with Win32 spies."""
from pathlib import Path
import argparse,subprocess,tempfile
RUN_ALL_ARGS=['--cxx','{cxx}']
ROOT=Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
def main():
 p=argparse.ArgumentParser();p.add_argument('--cxx',default='clang++');a=p.parse_args();d=(ROOT/'host/display.c').read_text();m=(ROOT/'gpu/vk/vk_menu.cpp').read_text()
 route=d[d.index('    case WM_SETCURSOR:'):d.index('    case WM_MOVE:',d.index('    case WM_SETCURSOR:'))]
 fixture=r'''
#include <cassert>
#include <cstddef>
#include <atomic>
#include <cstdint>
using HWND=void*;using LONG=int;using LONG64=int64_t;
struct POINT {int x,y;};struct RECT {int left,top,right,bottom;};
enum {HOS_OPT_PC_WHEEL_CURSOR=0x50430003,WM_SETCURSOR=1,HTCLIENT=1,TRUE=1};
#define LOWORD(x) ((x)&0xffff)
static int menu_open,mouse_captured,hidden;static volatile LONG gm_shown=1;static volatile LONG64 gm_mouse_ns=0;
static bool wheel=true,front=true,inside=true;static uint32_t pads;
struct Options {int pc_controls=1,item_wheels=1;}opts;std::atomic<bool> open_now{false};
struct Host {uint32_t(*pad_raw)();};uint32_t pad(){return pads;}Host value{pad},*host=&value;
bool pc_wheel_active(){return wheel;}void* app_window(){return (void*)1;}void* GetForegroundWindow(){return (void*)(uintptr_t)(front?1:2);}
OWNERSHIP
int rx_option(int,int){return menu_pc_wheel_cursor();}
int64_t hos_player_input_ns(){return 0;}
LONG64 InterlockedCompareExchange64(volatile LONG64*p,LONG64,LONG64){return *p;}
LONG InterlockedExchange(volatile LONG*p,LONG n){LONG old=*p;*p=n;return old;}
bool GetCursorPos(POINT*p){*p={inside?10:200,10};return true;}bool ScreenToClient(HWND,POINT*){return true;}
bool GetClientRect(HWND,RECT*p){*p={0,0,100,100};return true;}bool PtInRect(RECT*r,POINT p){return p.x>=r->left && p.x<r->right && p.y>=r->top && p.y<r->bottom;}
void SetCursor(void*p){assert(!p);++hidden;}
SHOWN
OFF
int route(int msg,int lp){switch(msg){ROUTE}return 0;}
int main(){
 for(int i=0;i<20;++i){gm_shown=1;assert(route(WM_SETCURSOR,HTCLIENT)==TRUE);}assert(hidden==20); // Mouse use cannot reveal it.
 wheel=false;assert(route(WM_SETCURSOR,HTCLIENT)==0);assert(hidden==20);
 wheel=true;open_now=true;assert(route(WM_SETCURSOR,HTCLIENT)==0);open_now=false;
 pads=1;assert(route(WM_SETCURSOR,HTCLIENT)==0);pads=0;
 front=false;assert(route(WM_SETCURSOR,HTCLIENT)==0);front=true;
 opts.pc_controls=0;assert(route(WM_SETCURSOR,HTCLIENT)==0);opts.pc_controls=1;
 assert(route(WM_SETCURSOR,2)==0); // Native title bar/non-client cursor stays native.
 inside=false;gm_cursor_off((void*)1);assert(hidden==20);inside=true;gm_cursor_off((void*)1);assert(hidden==21);
 mouse_captured=1;wheel=false;assert(route(WM_SETCURSOR,HTCLIENT)==TRUE);assert(hidden==22);
}
'''.replace('OWNERSHIP',block(m,'int menu_pc_wheel_cursor(')).replace('SHOWN',block(d,'static int gm_cursor_shown(')).replace('OFF',block(d,'static void gm_cursor_off(')).replace('ROUTE',route)
 with tempfile.TemporaryDirectory() as tmp:
  p=Path(tmp);(p/'cursor.cpp').write_text(fixture)
  subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror',str(p/'cursor.cpp'),'-o',str(p/'cursor.exe')],check=True);subprocess.run([str(p/'cursor.exe')],check=True)
 print('PASS: actual cursor route stays hidden across mouse moves; close, settings, pad, focus and non-client restore native handling')
if __name__=='__main__':main()
