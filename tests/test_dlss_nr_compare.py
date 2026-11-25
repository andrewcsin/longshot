"""NR review regression checks: production source cuts, no GPU or game."""
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
import argparse
from pathlib import Path
import subprocess
import tempfile
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between
ROOT=Path(__file__).resolve().parents[1]
def run(source):
    p=argparse.ArgumentParser(); p.add_argument('--cxx',default='g++'); args=p.parse_args()
    with tempfile.TemporaryDirectory(prefix='nr-review-') as tmp:
        cpp=Path(tmp)/'test.cpp'; exe=Path(tmp)/'test.exe'
        cpp.write_text(source,encoding='utf-8')
        subprocess.run([args.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-pthread','-I'+str(ROOT),str(cpp),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True,timeout=15)

menu=(ROOT/'gpu/vk/vk_menu.cpp').read_text(encoding='utf-8')
navigation=between(menu,'        int adjust = 0;', '        if (press[5]) nr_compare_leave')
fixture=r"""
#include <algorithm>
#include <cassert>
struct { int dlss5_intensity=35; } opts;
struct { bool on=false; void toggle() { on=!on; } } nr_comparison;
int nr_compare_selected=0, saved=0,cancelled=0,published=0;
void nr_compare_leave(bool commit) { if(commit) ++saved; else ++cancelled; }
void nr_publish() { ++published; }
constexpr int HOS_MOUSE_LEFT=1,HOS_MOUSE_RIGHT=2;
namespace menu_hit { constexpr int kNrButton=9; }
struct Hit { int part=0,index=-1,side=0; };
struct { Hit hit; Hit at(float,float) { return hit; } } hits;
struct { int pressed=0,wheel=0; } ptr;
bool mouse=false,moved=false; int mx=0,my=0;
bool step(int key) {
    bool press[8]{}; if(key>=0) press[key]=true;
    bool tab_left=false,tab_right=false,changed=false;
NAV
    return changed;
}
int main() {
    assert(step(3) && nr_compare_selected==3); // wrap left
    assert(step(4) && nr_compare_selected==0);
    step(7); assert(nr_comparison.on);
    step(4); assert(nr_compare_selected==1);
    step(1); assert(opts.dlss5_intensity==40);
    step(2); assert(opts.dlss5_intensity==35);
    opts.dlss5_intensity=200; step(1); assert(opts.dlss5_intensity==200);
    mouse=true; hits.hit={menu_hit::kNrButton,1,0}; ptr.wheel=-1;
    step(-1); assert(opts.dlss5_intensity==195);
    ptr.wheel=0; ptr.pressed=HOS_MOUSE_LEFT; hits.hit.index=2;
    step(-1); assert(saved==1 && !cancelled);
    hits.hit.index=3; step(-1); assert(cancelled==1);
    assert(published>=6);
}
""".replace('NAV',navigation)
run(fixture)
