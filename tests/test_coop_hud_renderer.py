"""Compile the production overlay renderer with a recording draw-list, no Vulkan device.
Checks callback-off, stale camera refusal, actual glyph/triangle bounds, and eight bounded marks; names are literal data;
the cutscene label (HOS_COOP_MARK_EVENT) is the menu's localized text, drawn under the name box or alone, inside the viewport.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
RUN_ALL_ARGS=['--cxx','{cxx}']
FIXTURE=r'''
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <atomic>
#include <cassert>
#define _Static_assert static_assert
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <cstdio>
#include <string>
#include "vk_api.h"
#include "dlss_math.h"
#include "coop_overlay_math.h"
struct ImVec2 {
    float x,y; ImVec2(float a=0,float b=0):x(a),y(b){}
    ImVec2 operator+(ImVec2 b) const { return {x+b.x,y+b.y}; }
    ImVec2 operator-(ImVec2 b) const { return {x-b.x,y-b.y}; }
};
struct ImFont {};
struct Draw {
    int texts=0,triangles=0,clips=0,rects=0;
    ImVec2 lo,hi;
    std::string seen[32]; ImVec2 where[32]; ImVec2 rect_lo[32],rect_hi[32];
    void point(ImVec2 p) { assert(std::isfinite(p.x)&&std::isfinite(p.y)&&p.x>=lo.x&&p.x<=hi.x&&p.y>=lo.y&&p.y<=hi.y); }
    void PushClipRect(ImVec2 a,ImVec2 b,bool) { lo=a;hi=b;clips++; }
    void PopClipRect() { clips--; }
    void AddRectFilled(ImVec2 a,ImVec2 b,unsigned,float) { point(a);point(b); if(rects<32) rect_lo[rects]=a,rect_hi[rects]=b; rects++; }
    void AddText(ImFont*,float px,ImVec2 at,unsigned,const char* text) {
        if(texts<32) seen[texts]=text,where[texts]=at;
        texts++;point(at);point(at+ImVec2(float(strlen(text))*px*.5f,px));
    }
    void AddTriangleFilled(ImVec2 a,ImVec2 b,ImVec2 c,unsigned) { triangles++;point(a);point(b);point(c); }
};
namespace mkwvk {
static const MkwVkHost* host;
static uint64_t frame=1;
uint64_t texture_frame_no() { return frame; }
static int label_asked;
static const char* const kLabel="en pleine cinematique";   // what the menu's translation says (vk_menu.cpp coop_cutscene_label), not the English source
const char* coop_cutscene_label() { label_asked++; return kLabel; }
namespace ui {
constexpr unsigned kBox=0,kInkBright=1,kGoldHi=2,kSoft=3;
struct Ctx { float s=1,w=1280,h=720; struct { ImFont* body=nullptr; } f; Draw* d; };
ImVec2 size_of(ImFont*,float px,const char* text) { return {float(strlen(text))*px*.5f,px}; }
}
}
@@SOURCE@@
static int reads;
static int snapshot(MkwVkCoopOverlay* out,int labels) {
    assert(labels==1||labels==2); reads++; out->nmarks=1;
    out->mark[0]={{0,0,-2},HOS_COOP_MARK_NAME|HOS_COOP_MARK_ARROW,"Literal %s name"}; return 1;
}
int main() {
    using namespace mkwvk;
    MkwVkHost h{};h.coop_overlay=snapshot;host=&h;
    MkwVkCoopOverlay v{};
    assert(!coop_overlay_read(v,0)&&reads==0&&!coop_overlay_wants_camera());
    coop_overlay_viewport(1,2,3,4,0,0,1,1); assert(destination[2]==0);
    assert(coop_overlay_read(v,2)&&reads==1&&coop_overlay_wants_camera());
    Draw draw;ui::Ctx c; c.d=&draw;
    coop_overlay_viewport(20,40,1280,720,0,0,1,1);
    coop_overlay_draw(c,v);assert(!draw.texts&&!draw.triangles);
    const float m[]={1,0,0,0,0,1,0,0,0,0,-1,-.2f,0,0,-1,0}, jitter[]={0,0};
    coop_overlay_camera(m,jitter,frame);
    coop_overlay_draw(c,v); assert(draw.texts==1&&!draw.triangles&&!draw.clips);
    v.mark[0].position[2]=2;
    coop_overlay_draw(c,v);assert(draw.texts==2&&draw.triangles==1&&!draw.clips);
    v.mark[0].flags=HOS_COOP_MARK_NAME;
    coop_overlay_draw(c,v);assert(draw.texts==2&&draw.triangles==1);
    v.mark[0].position[2]=-2;v.mark[0].flags=HOS_COOP_MARK_ARROW;
    coop_overlay_draw(c,v);assert(draw.texts==2);
    frame+=2;coop_overlay_draw(c,v);assert(draw.texts==2);
    coop_overlay_camera(m,jitter,frame);
    v.nmarks=HOS_COOP_MEMBERS+1;
    for(auto& mark:v.mark) mark={{20,20,-2},HOS_COOP_MARK_ARROW,"A long bounded friend"};
    coop_overlay_draw(c,v);assert(draw.texts==2+HOS_COOP_MEMBERS&&draw.triangles==1+HOS_COOP_MEMBERS&&!draw.clips);
    {   // the cutscene label: HOS_COOP_MARK_EVENT draws the menu's localized text under the name box; the name stays literal data
        Draw d; ui::Ctx k; k.d=&d;
        v.nmarks=1; label_asked=0;
        v.mark[0]={{0,0,-2},HOS_COOP_MARK_NAME|HOS_COOP_MARK_EVENT,"Literal %s name"};
        coop_overlay_draw(k,v);
        assert(d.texts==2&&d.rects==2&&!d.triangles&&!d.clips&&label_asked==1);
        assert(d.seen[0]=="Literal %s name"&&d.seen[1]==kLabel);                 // the name as data, the label from the menu
        assert(d.where[1].y>=d.where[0].y+18&&d.rect_hi[0].y<=d.rect_lo[1].y);   // under the name, the two boxes apart
        Draw e; k.d=&e;                                                           // names off (the host leaves the name empty): the label alone
        v.mark[0]={{0,0,-2},HOS_COOP_MARK_EVENT,""};
        coop_overlay_draw(k,v);
        assert(e.texts==1&&e.rects==1&&e.seen[0]==kLabel&&!e.triangles);
        Draw f; k.d=&f; label_asked=0;                                            // no EVENT: no label, and none is asked for
        v.mark[0]={{0,0,-2},HOS_COOP_MARK_NAME,"Literal %s name"};
        coop_overlay_draw(k,v);
        assert(f.texts==1&&f.seen[0]=="Literal %s name"&&!label_asked);
        Draw g; k.d=&g;                                                           // off the picture: the arrow, the name and the label, inside the viewport
        v.mark[0]={{20,20,-2},HOS_COOP_MARK_ARROW|HOS_COOP_MARK_EVENT,"Edge"};
        coop_overlay_draw(k,v);
        assert(g.texts==2&&g.triangles==1&&g.seen[0]=="Edge"&&g.seen[1]==kLabel&&!g.clips);
        Draw n; k.d=&n;                                                           // behind the camera without an arrow: nothing, as for a name
        v.mark[0]={{0,0,2},HOS_COOP_MARK_EVENT,""};
        coop_overlay_draw(k,v);
        assert(!n.texts&&!n.triangles&&!n.rects);
        Draw all; k.d=&all; label_asked=0;                                        // eight marks with name and label: sixteen texts, a ninth never read
        v.nmarks=HOS_COOP_MEMBERS+1;
        for(auto& mark:v.mark) mark={{0,0,-2},HOS_COOP_MARK_NAME|HOS_COOP_MARK_EVENT,"A long bounded friend"};
        coop_overlay_draw(k,v);
        assert(all.texts==2*HOS_COOP_MEMBERS&&all.rects==2*HOS_COOP_MEMBERS&&label_asked==HOS_COOP_MEMBERS&&!all.clips);
    }
    puts("PASS HUD renderer: off/no callback, fresh submitted camera, literal names, front/behind visibility, bounded text/triangles and member count, the localized cutscene label under the name or alone");
}
'''

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cxx',default='g++');a=p.parse_args()
    source=(ROOT/'gpu/vk/vk_coop_overlay.cpp').read_text();source=source[source.index('namespace mkwvk {'):]
    with tempfile.TemporaryDirectory(prefix='coop-hud-renderer-') as tmp:
        d=Path(tmp);(d/'test.cpp').write_text(FIXTURE.replace('@@SOURCE@@',source))
        subprocess.run([a.cxx,'-std=c++17','-Wall','-Wextra','-Werror','-I'+str(ROOT/'gpu/vk'),str(d/'test.cpp'),'-o',str(d/'test')],check=True)
        subprocess.run([str(d/'test')],check=True)

if __name__=='__main__':main()
