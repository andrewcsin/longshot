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
options=block((ROOT/'gpu/vk/vk_menu.h').read_text(encoding='utf-8'),'struct Options {')+';'
controls=block((ROOT/'gpu/vk/vk_dlss.h').read_text(encoding='utf-8'),'struct DlssNrControls {')+';'
loader=block(block(menu,'void menu_init() {'),'for (Row& r : rows) {')
fixture=r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "gpu/vk/dlss_nr_controls.h"
#include "gpu/vk/dlss_nr_support.h"
namespace mkwvk {
OPTIONS
CONTROLS
Options opts;
DlssNrControls published;
void dlss_nr_publish(const DlssNrControls& c) { published=c; }
dlss_nr::Issue issue=dlss_nr::Issue::none;
auto dlss_nr_check() { return issue; }
int saves=0,override_value=-1,page=0;
enum { TAB_DLSS5 };
int cur_tab=0;
bool menu_refresh=false;
std::atomic<bool> open_now{true},comparison_open{false},comparison_release{false};
dlss_nr::Comparison nr_comparison;
int saved_value(int* value) { return *value; }
void save() { ++saves; }
void dlss_nr_compare(int v) { override_value=v; }
int override_enable=-1,override_intensity=-1;
void env_override(int* value,int v) { *value=v; if(value==&opts.dlss5) override_enable=v; else override_intensity=v; }
bool env_value_off(const char* s) { return !strcmp(s,"0"); }
struct Row { int* value; int lo,hi; };
Row rows[]={{&opts.dlss5,0,1},{&opts.dlss5_intensity,0,200},{&opts.dlss5_stage,0,1},{&opts.dlss5_scale,25,100},{&opts.dlss5_debug,0,5},{&opts.game_lang,0,13},{&opts.volume,0,100}};
KEY
const char* ini_key(const Row& r) { return r.value==&opts.volume ? "volume" : nr_ini_key(r.value); }
int parse_output(const char* s) { return atoi(s); }
void load(const char* text) {
    char line[128]; snprintf(line,sizeof line,"%s",text); char* eq=strchr(line,'='); assert(eq); *eq=0;
LOADER
}
MODEL
PUBLISH
ENVIRONMENT
SAVED
ENTER
LEAVE
} using namespace mkwvk;
void environment(const char* value) {
#ifdef _WIN32
    _putenv_s("RX_VK_DLSS_NR_INTENSITY",value);
#else
    setenv("RX_VK_DLSS_NR_INTENSITY",value,1);
#endif
    nr_environment();
}
int main() {
    opts.dlss5=1; opts.dlss5_intensity=45;
    load("dlss5_intensity=invalid"); assert(opts.dlss5_intensity==45);
    load("dlss5_intensity=999999999999999999999999"); assert(opts.dlss5_intensity==200);
    load("dlss5_intensity=-99"); assert(!opts.dlss5_intensity);
    load("dlss5_intensity=35"); load("dlss5_debug=5"); assert(!opts.dlss5_debug);
    opts.volume=50; load("volume=invalid"); assert(opts.volume==0); // upstream atoi behavior
    load("dlss5_style=2"); load("dlss5_history=1"); nr_publish();
    assert(published.model.style==0 && !published.history && published.color==100);
    for(const char* invalid : {"", "abc", "NaN", "1.5x"}) { environment(invalid); assert(opts.dlss5_intensity==35); }
    environment("1.5"); assert(opts.dlss5_intensity==150);
    load("dlss5_scale=50"); load("dlss5_stage=1"); nr_publish();
    assert(published.scale==50 && published.stage==1);
    opts.dlss5_debug=4;
    nr_compare_enter(); assert(comparison_open && override_value==1 && !opts.dlss5_debug);
    opts.dlss5_stage=0; opts.dlss5_scale=75;
    assert(nr_persisted_value(&opts.dlss5_stage)==1 && nr_persisted_value(&opts.dlss5_scale)==50);
    opts.dlss5_intensity=80; nr_comparison.toggle();
    assert(nr_persisted_value(&opts.dlss5_intensity)==150 && nr_persisted_value(&opts.dlss5)==1);
    nr_compare_leave(false); assert(opts.dlss5_intensity==150 && opts.dlss5==1 && opts.dlss5_debug==4 && !saves);
    assert(opts.dlss5_stage==1 && opts.dlss5_scale==50);
    nr_compare_enter(); opts.dlss5_stage=0; opts.dlss5_scale=100; opts.dlss5_intensity=60; nr_comparison.toggle(); nr_compare_leave(true);
    assert(saves==1 && opts.dlss5==0 && opts.dlss5_intensity==60 && override_value==-1 && !comparison_open);
    assert(published.stage==0 && published.scale==100);
    issue=dlss_nr::Issue::missing_runtime; nr_compare_enter(); assert(!comparison_open);
}
"""
saved=between(menu,'struct NrSaved {','void nr_compare_enter() {')
for key,value in {'OPTIONS':options,'CONTROLS':controls,'KEY':block(menu,'const char* nr_ini_key('),
                  'LOADER':loader,'MODEL':block(menu,'dlss_nr::Settings nr_model('),'PUBLISH':block(menu,'void nr_publish('),
                  'ENVIRONMENT':block(menu,'void nr_environment('),'SAVED':saved,
                  'ENTER':block(menu,'void nr_compare_enter() {'),'LEAVE':block(menu,'void nr_compare_leave(')}.items():
    fixture=fixture.replace(key,value)
run(fixture)
