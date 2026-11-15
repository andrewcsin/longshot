"""Exercise the actual controller/keyboard column navigation after changing rows."""
import argparse, subprocess, tempfile
from pathlib import Path
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
p=argparse.ArgumentParser();p.add_argument('--cxx',default='clang++');a=p.parse_args()
src=(Path(__file__).resolve().parents[1]/'gpu/vk/vk_menu.cpp').read_text()
start=src.index('                // Moving onto Plus/Minus')
block=src[start:src.index('                const int col = keyboard_page',start)]
fixture=r'''
#include <cassert>
enum {kCtlPrimary,kCtlAlternate,kCtlKeyboard,kCtlToggle};
enum {HOS_SW_A=0,HOS_SW_PLUS=9,HOS_SW_MINUS=10,HOS_SW_N=20};
struct Control {int button;};
int navigate(int button,int column,bool keyboard_page,int direction) {
 const int kControls=1,i=0;Control controls[]={{button}};
 int ccol=column;bool press[8]{},changed=false;
 press[3]=direction<0;press[4]=direction>0;
 BLOCK
 (void)changed;return ccol;
}
int main() {
 assert(navigate(HOS_SW_PLUS,kCtlToggle,false,0)==kCtlPrimary);
 assert(navigate(HOS_SW_MINUS,kCtlToggle,false,0)==kCtlPrimary);
 assert(navigate(HOS_SW_A,kCtlToggle,false,0)==kCtlToggle);
 assert(navigate(HOS_SW_A,kCtlPrimary,false,1)==kCtlAlternate);
 assert(navigate(HOS_SW_A,kCtlAlternate,false,1)==kCtlToggle);
 assert(navigate(HOS_SW_A,kCtlToggle,false,1)==kCtlPrimary);
 assert(navigate(HOS_SW_PLUS,kCtlAlternate,false,1)==kCtlPrimary);
 assert(navigate(HOS_SW_PLUS,kCtlPrimary,false,-1)==kCtlAlternate);
 assert(navigate(HOS_SW_A,kCtlToggle,true,1)==kCtlKeyboard);
 assert(navigate(HOS_SW_PLUS,kCtlPrimary,true,-1)==kCtlKeyboard);
}
'''.replace('BLOCK',block)
assert 'if (!keyboard_page) opts.hold_toggle = 0;' in src
with tempfile.TemporaryDirectory() as d:
    cpp=Path(d)/'test.cpp';exe=Path(d)/'test.exe';cpp.write_text(fixture)
    subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print('PASS: disabled toggle cells, regular controller cycling, keyboard-only column and independent reset')
