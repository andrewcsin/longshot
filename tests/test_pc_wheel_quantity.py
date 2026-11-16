"""Compile the wheel's inventory reader against the real item table, without a game/GPU."""
from pathlib import Path
import argparse,re,subprocess,tempfile
RUN_ALL_ARGS=['--cxx','{cxx}']
ROOT=Path(__file__).resolve().parents[1]
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
def main():
 p=argparse.ArgumentParser();p.add_argument('--cxx',default='clang++');a=p.parse_args()
 menu=(ROOT/'gpu/vk/vk_menu.cpp').read_text(encoding='utf8');fn=block(menu,'int pc_wheel_quantity(')
 fixture=r'''
#include <atomic>
#include <string>
#include <cstring>
#include <cassert>
#include "gpu/vk/oot_cheat_items.h"
#define SECTION(title)
#define KIND(label,name,kind) kind,
constexpr unsigned char item_kinds[]={OOT_CHEAT_ITEMS(SECTION,KIND)};
#undef KIND
#define KEY(label,name,kind) name,
constexpr const char* names[]={OOT_CHEAT_ITEMS(SECTION,KEY)};
#undef KEY
#undef SECTION
constexpr int kItems=sizeof names/sizeof names[0];
std::atomic<int> item_counts[kItems];
FUNCTION
void set(const char* key,int value){for(int i=0;i<kItems;++i)if(!strcmp(names[i],key)){item_counts[i]=value;return;}assert(false);}
int main(){
 for(auto& n:item_counts)n=-1;
 assert(pc_wheel_quantity("Item_DekuStick")==-1);
 set("Item_DekuStick",10);set("Item_DekuNut",13);set("Item_DekuSeed",26);set("Item_Arrow_Normal",42);
 assert(pc_wheel_quantity("Item_DekuStick")==10 && pc_wheel_quantity("Item_DekuNut")==13);
 assert(pc_wheel_quantity("Weapon_Range_SlingShot")==26);
 assert(pc_wheel_quantity("Weapon_Range_Bow")==42 && pc_wheel_quantity("Item_Arrow_Fire")==42);
 assert(pc_wheel_quantity("Item_Arrow_Ice")==42 && pc_wheel_quantity("Item_Arrow_Light")==42);
 set("Item_DekuSeed",25);assert(pc_wheel_quantity("Weapon_Range_SlingShot")==25);
 set("Item_DekuNut",0);assert(pc_wheel_quantity("Item_DekuNut")==0);
 set("Weapon_Sword_Kokiri",1);assert(pc_wheel_quantity("Weapon_Sword_Kokiri")==-1);
 assert(pc_wheel_quantity("Pouch_Amiibo")==-1 && pc_wheel_quantity("Unknown")==-1);
 set("Item_DekuStick",-2);assert(pc_wheel_quantity("Item_DekuStick")==-1);
}
'''.replace('FUNCTION',fn)
 with tempfile.TemporaryDirectory() as tmp:
  f=Path(tmp)/'count.cpp';exe=Path(tmp)/'count.exe';f.write_text(fixture)
  subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-I'+str(ROOT),str(f),'-o',str(exe)],check=True);subprocess.run([str(exe)],check=True)
 print('PASS: real stack counts, ammo aliases, live refresh, zero and unavailable values')
if __name__=='__main__':main()
