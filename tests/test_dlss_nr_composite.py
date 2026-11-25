"""Run the production NR composite target and debug Original shader sampling on the CPU, no GPU/game.

The Vulkan fixture records the real descriptor target. The shader fixture executes the source-cut GLSL
sampling and debug branch with bounds-checked textures, including output larger than render/NR inputs.
"""
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
ROOT=Path(__file__).resolve().parents[1]

def main():
    p=argparse.ArgumentParser(); p.add_argument('--cxx',default='g++'); args=p.parse_args()
    source=(ROOT/'gpu/vk/vk_dlss.cpp').read_text(encoding='utf-8')
    shader=(ROOT/'gpu/vk/shaders/dlss_nr_composite.comp').read_text(encoding='utf-8')
    target=r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
using VkCommandBuffer=int; using VkDescriptorType=int;
enum { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
       VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
       VK_SUCCESS, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE,
       VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, VK_PIPELINE_BIND_POINT_COMPUTE, VK_SHADER_STAGE_COMPUTE_BIT };
struct TemporalImage { int view=0; uint32_t width=20,height=10; };
struct Image : TemporalImage {};
struct State {
    int nr_comp=1,nr_set=1,nr_layout=1,point=1;
    bool nr_hdr_active=false,nr_scaled=false,nr_stage_after=false;
    uint32_t nr_original_w=20,nr_original_h=10;
    struct { int debug=1,color=100; } nr_controls;
    TemporalImage color{3,10,5},depth{4,10,5},motion{5,10,5},nr_output{6,10,5},nr_hdr_original{2,30,15};
    Image nr_composed;
} state;
State& st() { return state; }
struct { int device=0; } dev;
struct VkSamplerCreateInfo { int sType=0,magFilter=0,minFilter=0,addressModeU=0,addressModeV=0,addressModeW=0; };
int vkCreateSampler(int,const VkSamplerCreateInfo*,void*,int*) { return VK_SUCCESS; }
bool make_image(int,Image& im,int,uint32_t w,uint32_t h) { im.view=99;im.width=w;im.height=h;return true; }
#define BUILTIN_SPV_ARGS(words) words,sizeof words
const int DLSS_NR_COMPOSITE_COMP_SPV[]={0};
bool make_pipeline(const int*,size_t,const int*,int,int,int&,int&,int&) { return true; }
struct VkDescriptorImageInfo { int sampler,view,layout; };
struct VkWriteDescriptorSet { int sType=0,dstBinding=0,descriptorCount=0,descriptorType=0; const VkDescriptorImageInfo* pImageInfo=nullptr; };
int written=0,original=0; int push[9]{};
void full_barrier(int) {}
void vkCmdBindPipeline(int,int,int) {}
void vkCmdPushDescriptorSetKHR(int,int,int,int,int n,VkWriteDescriptorSet* writes) {
    assert(n==6);written=writes[4].pImageInfo->view;original=writes[5].pImageInfo->view;
}
void vkCmdPushConstants(int,int,int,int,size_t n,const void* data) { assert(n==sizeof push);std::memcpy(push,data,n); }
void vkCmdDispatch(int,uint32_t,uint32_t,int) {}
FUNCTION
int main() {
    TemporalImage output{2,30,15};
    for(bool hdr : {false,true}) {
        state={}; state.nr_stage_after=true;state.nr_hdr_active=hdr;state.nr_scaled=!hdr;
        state.nr_original_w=30;state.nr_original_h=15;
        assert(nr_composite(0,10,5,true,output));
        assert(written==state.nr_composed.view && written!=0 && written!=output.view);
        assert(state.nr_composed.width==30 && state.nr_composed.height==15 && original==2);
    }
    state={};state.nr_scaled=true;state.nr_hdr_original={7,40,20};
    assert(nr_composite(0,10,5,true,output));
    assert(written==output.view); // Before debug writes the SR output directly.
    assert(push[4]==20 && push[5]==10); // Active render subrect, not the larger allocation.
    state.nr_controls.debug=0;
    assert(nr_composite(0,10,5,true,output));
    assert(written==state.nr_composed.view && state.nr_composed.width==40);
}
'''.replace('FUNCTION',block(source,'bool nr_composite('))
    sampling=r'''
#include <algorithm>
#include <cassert>
#include <cmath>
struct vec2;
struct ivec2 {
    int x,y;
    explicit ivec2(int v):x(v),y(v){} ivec2(int a,int b):x(a),y(b){}
    explicit ivec2(vec2 v);
};
struct vec2 {
    float x,y;
    vec2(float a,float b):x(a),y(b){} explicit vec2(ivec2 v):x(float(v.x)),y(float(v.y)){}
};
ivec2::ivec2(vec2 v):x(int(v.x)),y(int(v.y)){}
vec2 operator*(vec2 a,vec2 b) { return {a.x*b.x,a.y*b.y}; }
vec2 operator-(vec2 a,float b) { return {a.x-b,a.y-b}; }
ivec2 operator+(ivec2 a,ivec2 b) { return {a.x+b.x,a.y+b.y}; }
ivec2 operator-(ivec2 a,int b) { return {a.x-b,a.y-b}; }
vec2 floor(vec2 v) { return {std::floor(v.x),std::floor(v.y)}; }
vec2 fract(vec2 v) { return {v.x-std::floor(v.x),v.y-std::floor(v.y)}; }
ivec2 clamp(ivec2 v,ivec2 lo,ivec2 hi) { return {std::clamp(v.x,lo.x,hi.x),std::clamp(v.y,lo.y,hi.y)}; }
struct vec4 { float x,y,z,w; };
vec4 mix(vec4 a,vec4 b,float t) { return {a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,a.w+(b.w-a.w)*t}; }
struct sampler2D { int width,height; } hdr_original{40,20};
ivec2 textureSize(sampler2D t,int) { return {t.width,t.height}; }
vec4 texelFetch(sampler2D t,ivec2 p,int) {
    assert(p.x>=0 && p.y>=0 && p.x<t.width && p.y<t.height);
    return {float(p.x),float(p.y),1,1};
}
struct { int debug_view=1,hdr=2; ivec2 input_size{10,5},original_size{20,10}; } pc;
ivec2 dst{29,14};vec2 uv{29.5f/30,14.5f/15};
vec4 a{-1,-2,-3,1},stored{};
int result=0;
void imageStore(int,ivec2,vec4 value) { stored=value; }
SAMPLE
void debug_pixel() {
DEBUG
    assert(false);
}
int main() {
    for(int hdr : {1,2}) {
        pc.hdr=hdr;
        for(int y=0;y<15;++y) for(int x=0;x<30;++x) {
            dst={x,y};uv={(x+.5f)/30,(y+.5f)/15};
            debug_pixel();
            assert(std::abs(stored.x-std::clamp(uv.x*20-.5f,0.f,19.f))<.0001f);
            assert(std::abs(stored.y-std::clamp(uv.y*10-.5f,0.f,9.f))<.0001f);
        }
    }
    pc.hdr=0;debug_pixel();assert(stored.x==a.x && stored.y==a.y);
}
'''.replace('SAMPLE',block(shader,'vec4 sample_low(')).replace('DEBUG',block(shader,'    if (pc.debug_view == 1)'))
    failed=[]
    with tempfile.TemporaryDirectory(prefix='nr-composite-') as tmp:
        for name,fixture in [('target',target),('sampling',sampling)]:
            cpp=Path(tmp)/(name+'.cpp');exe=Path(tmp)/(name+'.exe');cpp.write_text(fixture,encoding='utf-8')
            subprocess.run([args.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-Wno-unused-function',str(cpp),'-o',str(exe)],check=True)
            completed=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            if completed.returncode: failed.append(name);print(completed.stdout+completed.stderr)
    assert not failed, 'NR composite regressions: '+', '.join(failed)
    print('PASS: actual composite target and bounds-checked Original sampling at different extents')
if __name__=='__main__':main()
