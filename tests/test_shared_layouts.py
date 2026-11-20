"""Programs whose layouts are defined alike share one (gpu/vk/vk_draw.cpp, RX_VK_SHARED_LAYOUTS=1).

bind_descriptors pushes only the changed writes while the pipeline layout is the one it pushed with; with a layout a program,
every switch to another program pushed its whole set again. With the switch, ensure_layout takes the layouts from layout_take:
one set layout and one pipeline layout for each definition (the bindings in order, their types, counts and stages, the push
flag and the push constant stages), counted, and destroyed by layout_release with their last program. Checked here, with the
functions cut from the source and the driver's calls counted:

- the same definition gives the same objects, made once; any one difference (a type, a count, a binding's stages, the order,
  the push flag, the push constant stages) gives others;
- the last release destroys them, once; a layout not made whole stays the program's own, and so does every layout with the
  switch off: released by destroying them at once;
- the source: ensure_layout takes them from layout_take with the switch, from make_layouts without; the two places that let a
  program's layouts go (the prepare's warm_compute, program_cache_borrow and program_cache_borrow_all) do it through
  layout_release; nothing else destroys
  a program's layouts; and bind_descriptors still keys its changed-only pushes on the layout it pushed with.

python -I -B tests/test_shared_layouts.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


FIXTURE = r"""
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>
typedef int32_t VkResult;
enum : int32_t { VK_SUCCESS = 0, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
typedef uint32_t VkDescriptorType;
typedef uint32_t VkShaderStageFlags;
typedef struct VkDescriptorSetLayout_T* VkDescriptorSetLayout;
typedef struct VkPipelineLayout_T* VkPipelineLayout;
#define VK_NULL_HANDLE nullptr
enum { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO = 30, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32 };
enum { VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR = 1 };
struct VkDescriptorSetLayoutBinding { uint32_t binding; VkDescriptorType descriptorType; uint32_t descriptorCount; VkShaderStageFlags stageFlags; const void* pImmutableSamplers; };
struct VkDescriptorSetLayoutCreateInfo { int sType; const void* pNext; uint32_t flags; uint32_t bindingCount; const VkDescriptorSetLayoutBinding* pBindings; };
struct VkPushConstantRange { VkShaderStageFlags stageFlags; uint32_t offset; uint32_t size; };
struct VkPipelineLayoutCreateInfo { int sType; const void* pNext; uint32_t flags; uint32_t setLayoutCount; const VkDescriptorSetLayout* pSetLayouts; uint32_t pushConstantRangeCount; const VkPushConstantRange* pPushConstantRanges; };
constexpr uint32_t kPushSize = 128;
struct Program { VkPipelineLayout layout = VK_NULL_HANDLE; VkDescriptorSetLayout set_layout = VK_NULL_HANDLE; };
struct { int device = 1; } dev;
// (the driver: handles counted up, every set layout made and every destroy counted; fail_set / fail_layout: the next one is
// not made, its handle left as garbage, as Vulkan leaves a failed create's handle undefined)
uintptr_t next_handle = 0x1000;
int made = 0, destroyed_sets = 0, destroyed_layouts = 0;
bool fail_set = false, fail_layout = false;
VkResult vkCreateDescriptorSetLayout(int, const VkDescriptorSetLayoutCreateInfo*, const void*, VkDescriptorSetLayout* out) {
    if (fail_set) return *out = (VkDescriptorSetLayout)0xBAD0, VK_ERROR_OUT_OF_DEVICE_MEMORY;
    made++;
    return *out = (VkDescriptorSetLayout)(next_handle += 16), VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(int, const VkPipelineLayoutCreateInfo* pi, const void*, VkPipelineLayout* out) {
    if (fail_layout || pi->setLayoutCount != 1 || !*pi->pSetLayouts)
        return *out = (VkPipelineLayout)0xBAD0, VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return *out = (VkPipelineLayout)(next_handle += 16), VK_SUCCESS;
}
void vkDestroyPipelineLayout(int, VkPipelineLayout, void*) { destroyed_layouts++; }
void vkDestroyDescriptorSetLayout(int, VkDescriptorSetLayout, void*) { destroyed_sets++; }
void logf(const char*, ...) {}
@CODE@
static int bad;
static void check(bool ok, const char* what) { if (!ok) std::printf("FAIL: %s\n", what), bad = 1; }
using B = std::vector<VkDescriptorSetLayoutBinding>;
Program take(const B& b, bool push, VkShaderStageFlags stages) {
    Program p;
    layout_take(b, push, stages, &p.set_layout, &p.layout);
    return p;
}
int main() {
    const B base{{0, 6, 2, 1, nullptr}, {1, 1, 4, 16, nullptr}, {2, 7, 1, 16, nullptr}};   // (UBOs, a sampler array, an SSBO)
    Program a = take(base, true, 17), b = take(base, true, 17);
    check(a.layout && a.layout == b.layout && a.set_layout == b.set_layout && made == 1, "one definition: one pair of objects, made once");
    // (each difference alone: other objects)
    B type = base, count = base, stage = base, order = base;
    type[2].descriptorType = 8, count[1].descriptorCount = 5, stage[0].stageFlags = 17;
    std::swap(order[1], order[2]), order[1].binding = 1, order[2].binding = 2;
    const B shorter(base.begin(), base.end() - 1);
    std::vector<Program> others{take(type, true, 17), take(count, true, 17), take(stage, true, 17), take(order, true, 17),
                                take(base, false, 17), take(base, true, 1), take(shorter, true, 17)};
    for (size_t i = 0; i < others.size(); i++) {
        check(others[i].layout && others[i].layout != a.layout, "a difference in the definition: another layout");
        for (size_t j = 0; j < i; j++) check(others[i].layout != others[j].layout, "two different definitions: two layouts");
    }
    check(made == 8, "each different definition made once");
    // (released: the shared pair destroyed with its last program, once; the program's handles cleared)
    layout_release(a);
    check(!a.layout && !a.set_layout && destroyed_layouts == 0 && destroyed_sets == 0, "the first of two let go: nothing destroyed");
    Program c = take(base, true, 17);
    check(c.layout == b.layout && made == 8, "taken again while held: the same objects");
    layout_release(b), layout_release(c);
    check(destroyed_layouts == 1 && destroyed_sets == 1, "the last let go: both destroyed, once");
    Program d = take(base, true, 17);
    check(d.layout && made == 9, "after its last release: made anew");
    layout_release(d);
    for (Program& o : others) layout_release(o);
    check(destroyed_layouts == 9 && destroyed_sets == 9 && layout_shares.empty() && layout_share_of.empty(), "every share destroyed and forgotten");
    // (a pipeline layout not made: the set layout made is the program's own, not shared, and destroyed by its release)
    fail_layout = true;
    Program e = take(base, true, 17);
    fail_layout = false;
    check(!e.layout && e.set_layout && layout_shares.empty(), "not made whole: the program's own");
    Program f = take(base, true, 17);
    check(f.layout && f.set_layout != e.set_layout, "the next program of that definition: made, shared");
    layout_release(e);
    check(destroyed_sets == 10 && destroyed_layouts == 9, "a program's own: its set layout destroyed at once");
    layout_release(f);
    // (a set layout not made: neither handle kept, nothing shared, nothing to destroy)
    fail_set = true;
    Program h = take(base, true, 17);
    fail_set = false;
    check(!h.layout && !h.set_layout && layout_shares.empty(), "a set layout not made: no handles, nothing shared");
    layout_release(h);
    // (made without the switch: the program's own, destroyed at once by layout_release)
    Program g;
    make_layouts(base, true, 17, &g.set_layout, &g.layout);
    layout_release(g);
    check(!g.layout && !g.set_layout && destroyed_layouts == 11 && destroyed_sets == 12, "a program's own layouts: destroyed at once");
    if (!bad) std::puts("ok");
    return bad;
}
"""


# (the switch: its reader cut from the source and run in fresh processes, each case twice, the variable set as the case says
# (unset: taken out of the child's environment); then set to the other answer after the first read: read once, the first
# answer stands, logged once)
SWITCH_FIXTURE = r"""#include "longshot_env.h"
#include <cstdio>
#include <cstdlib>
namespace t {
int logs = 0;
void logf(const char*, ...) { logs++; }
@READER@
}  // namespace t
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool first = t::@FN@();
#ifdef _WIN32
    _putenv_s("@NAME@", argv[1]);
#else
    setenv("@NAME@", argv[1], 1);
#endif
    const bool again = t::@FN@();
    std::printf("%d %d %d\n", first, again, t::logs);
    return 0;
}
"""


def check_switch(cxx, source, fn, name, default, logs_off, tmp):
    """Unset gives default; 0, off and false give off; 1, on and a value no rule names give on; logged once (logs_off: also
    when off)"""
    c, exe = Path(tmp) / "switch.cpp", Path(tmp) / ("switch.exe" if os.name == "nt" else "switch")
    c.write_text(SWITCH_FIXTURE.replace("@READER@", block(source, "bool %s() {" % fn)).replace("@FN@", fn).replace("@NAME@", name),
                 encoding="utf-8")
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c),
                    "-o", str(exe)], check=True, timeout=120)
    clean = {k: v for k, v in os.environ.items() if k.upper() != name}
    for value, want in ((None, default), ("0", 0), ("off", 0), ("false", 0), ("1", 1), ("on", 1), ("sometimes", 1)):
        env = clean if value is None else dict(clean, **{name: value})
        for _ in range(2):
            got = subprocess.run([str(exe), "0" if want else "1"], env=env, capture_output=True, text=True, check=True,
                                 timeout=30).stdout.split()
            logged = 1 if want or logs_off else 0
            if got != [str(want), str(want), str(logged)]:
                raise SystemExit("FAIL: %s %s: read %s, after a flip %s, logged %s; wanted %d, %d, %d"
                                 % (name, "unset" if value is None else "=" + value, *got, want, want, logged))
    print("ok: %s unset is %s; 0, off and false are off; 1, on and any other value on; read once"
          % (name, "on" if default else "off"))


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    cache = (ROOT / "gpu" / "vk" / "vk_progcache.cpp").read_text(encoding="utf-8")

    # ---- the source ----
    ensure = block(draw, "void ensure_layout(Program& p) {")
    need("if (shared_layouts_on()) layout_take(bindings, p.push, stages, &p.set_layout, &layout);" in ensure and
         "else make_layouts(bindings, p.push, stages, &p.set_layout, &layout);" in ensure,
         "ensure_layout does not take its layouts from layout_take with the switch and make them without")
    need("vkCreatePipelineLayout" not in ensure and "vkCreateDescriptorSetLayout" not in ensure, "ensure_layout makes layouts itself")
    warm = draw[draw.index("const auto warm_compute = [&](Program& p) {"):]
    warm = warm[:warm.index("\n    };\n")]
    need("layout_release(p);" in warm, "the prepare's warm_compute does not let its layouts go through layout_release")
    for fn in ("void program_cache_borrow(", "void program_cache_borrow_all("):
        borrow = block(cache, fn)
        need("program_layout_release(*p);" in borrow and "vkDestroyPipelineLayout" not in borrow, fn[5:-1] + " destroys layouts itself")
    need("SW(RX_VK_SHARED_LAYOUTS, attempt, bool," in (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8"),
         "gpu/vk/switches.def has no attempt row for the switch")
    need("void program_layout_release(Program& p) { layout_release(p); }" in draw, "program_layout_release is not layout_release")
    release = block(draw, "void layout_release(Program& p) {")
    for name, text in (("vk_draw.cpp", draw.replace(release, "")), ("vk_progcache.cpp", cache)):
        need(not re.search(r"vkDestroy(PipelineLayout|DescriptorSetLayout)\([^;]*\bp(->|\.)(layout|set_layout)", text),
             name + ": a program's layouts destroyed past layout_release")
    bind = block(draw, "bool bind_descriptors(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p) {")
    need("ps.layout != p.layout" in bind, "bind_descriptors no longer keys its changed-only pushes on the layout")

    code = "\n".join([block(draw, "void make_layouts("), block(draw, "std::vector<uint64_t> layout_key("),
                      block(draw, "struct LayoutShare {") + ";",
                      "std::mutex layout_share_mu;",
                      "std::map<std::vector<uint64_t>, LayoutShare> layout_shares;",
                      "std::unordered_map<VkPipelineLayout, std::map<std::vector<uint64_t>, LayoutShare>::iterator> layout_share_of;",
                      block(draw, "void layout_take("), block(draw, "void layout_release(Program& p) {")])
    need("std::map<std::vector<uint64_t>, LayoutShare> layout_shares;" in draw and
         "std::unordered_map<VkPipelineLayout, std::map<std::vector<uint64_t>, LayoutShare>::iterator> layout_share_of;" in draw,
         "the shares' tables are not as this check declares them")
    with tempfile.TemporaryDirectory(prefix="shared-layouts-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE.replace("@CODE@", code), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", str(c), "-o",
                        str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit("FAIL: the shared layouts")
        check_switch(a.cxx, draw, "shared_layouts_on", "RX_VK_SHARED_LAYOUTS", 0, False, tmp)
    print("PASS: programs whose layouts are defined alike share one, counted, destroyed with the last; the switch's wiring")


if __name__ == "__main__":
    main()
