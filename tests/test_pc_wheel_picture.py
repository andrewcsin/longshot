"""Exercise the actual GPU-copy guard with fake Vulkan calls; no game or GPU."""
from pathlib import Path
import argparse,subprocess,tempfile
RUN_ALL_ARGS=['--cxx','{cxx}']
ROOT=Path(__file__).resolve().parents[1]
def main():
 a=argparse.ArgumentParser();a.add_argument('--cxx',default='clang++');args=a.parse_args()
 s=(ROOT/'gpu/vk/vk_replay.cpp').read_text();i=s.index('struct PcWheelPicture {');j=s.index('// A completed capture copy',i);helper=s[i:j]
 fixture=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
using VkImage=uint64_t; using VmaAllocation=void*;using VkCommandBuffer=int;using VkFormat=int;
constexpr uint64_t VK_NULL_HANDLE=0;
enum {VK_FORMAT_UNDEFINED,VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,VK_IMAGE_TYPE_2D,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_USAGE_TRANSFER_SRC_BIT=4,VK_IMAGE_USAGE_TRANSFER_DST_BIT=8,VK_IMAGE_LAYOUT_UNDEFINED=16,VK_IMAGE_LAYOUT_GENERAL=32,VK_IMAGE_ASPECT_COLOR_BIT=64};
struct Extent {uint32_t width,height,depth;};
struct Sub {int aspect;uint32_t level,layer,count;};struct Offset {int x,y,z;};
struct VkImageCopy {Sub src;Offset srcOffset;Sub dst;Offset dstOffset;Extent extent;};
struct VkImageCreateInfo {int kind,imageType;VkFormat format;Extent extent;uint32_t mipLevels,arrayLayers;int samples,usage;};
struct Texture {VkImage image;uint32_t width,height;VkFormat format;};
static int input_phase,copies,allocs,destroys;static bool fail;static uint64_t finished=9999;static VkImage from,to;
static int64_t presents=0;std::atomic<int64_t> world_drawn_at{-1};
int menu_pc_wheel_phase(){return input_phase;}
uint64_t completed(){return finished;}
bool create_image(const VkImageCreateInfo& ci,VkImage& im,VmaAllocation& a){assert(ci.extent.width && ci.extent.height && ci.usage==12);if(fail)return false;im=100+(++allocs);a=nullptr;return true;}
void destroy_image(VkImage im,VmaAllocation){assert(im);++destroys;}
void image_barrier(VkCommandBuffer,VkImage im,int,int){assert(im);}
void vkCmdCopyImage(VkCommandBuffer,VkImage f,int,VkImage t,int,int n,const VkImageCopy* c){assert(f && t && f!=t && n==1 && c->extent.depth==1);from=f;to=t;++copies;}
HELPER
int main(){
 Texture tex{1,2560,1440,77};auto step=[&]{pc_wheel_present_picture(0,&tex,100);++presents;};
 step();assert(!allocs && !copies);
 input_phase=1;step();assert(allocs==1 && from==1 && to==101);
 step();assert(copies==2);input_phase=2;step();assert(from==101 && to==1);
 for(int i=0;i<2;++i){world_drawn_at=presents;int old=copies;step();assert(copies==old+1);}
 world_drawn_at=presents;int old=copies;step();assert(copies==old);
 for(int i=0;i<50;++i)step();assert(copies==old); // No copies during normal play.
 input_phase=1;step();input_phase=2;step();world_drawn_at=-1;
 for(int i=0;i<120;++i)step();old=copies;step();assert(copies==old); // Missing world event cannot hold forever.
 input_phase=1;step();input_phase=0;step();assert(!pc_wheel_picture.valid && !pc_wheel_picture.image && destroys==1);
 input_phase=2;old=copies;step();assert(copies==old); // Controller/disabled reset cannot reuse stale picture.
 input_phase=1;fail=true;step();assert(!pc_wheel_picture.image);fail=false;step();assert(allocs==2);
 tex.width=1920;finished=0;old=copies;step();assert(copies==old && destroys==1); // No destruction while GPU uses old size.
 finished=9999;step();assert(destroys==2 && allocs==3 && pc_wheel_picture.width==1920);
 input_phase=0;finished=0;step();assert(destroys==2);finished=9999;step();assert(destroys==3);
}
'''.replace('HELPER',helper)
 with tempfile.TemporaryDirectory() as tmp:
  p=Path(tmp);(p/'fixture.cpp').write_text(fixture)
  subprocess.run([args.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers',str(p/'fixture.cpp'),'-o',str(p/'fixture.exe')],check=True)
  subprocess.run([str(p/'fixture.exe')],check=True)
 print('PASS: real wheel picture cache; normal play has no copies; bounded resume, controller fallback, allocation and resize retirement')
if __name__=='__main__':main()
