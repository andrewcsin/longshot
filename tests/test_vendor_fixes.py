"""Which GPUs get which of the translation's vendor workarounds (gpu/vk/device_policy.h: fetch_bounds, nan_bits and
gather_offset, which were gpu/vk/vk_vendor.h's), on made-up devices, and where the renderer uses them.

device_policy() is compiled with the Vulkan headers and run on the properties of GPUs players have: NVIDIA's driver on
Windows and Linux (and NVK on the same cards), AMD's Windows driver in its two branches (RDNA 1/2: "AMD proprietary
shader compiler"; RDNA 3/4: LLPC), RADV, AMDVLK, Intel's Windows driver on an integrated GPU and on an Arc card, ANV,
llvmpipe, MoltenVK on Apple silicon. Each fix must be on for the GPUs it is for and off for every other, and NVIDIA's
driver must get none: that is what keeps the renderer and the translated shaders on NVIDIA as they were. The RX_VK_
switches force each one either way (device_policy_fixes_env: 0 off, another number on, empty as unset). Then the source:
the device's fixes are made from its properties at device creation, the translator is told fetch_bounds, nan_bits and the
gather offset (and the program cache's stamp tells the three apart), and the pipeline layouts are told set_for_tables and
set_for_lengths, which are not translation inputs (in neither the profile nor the stamp); set_for_lengths reads each
stage's OpArrayLength note, made where the program cache writes or reads its SPIR-V.
Last, the two Apple drivers' decisions together: make_profile (vk_shader.cpp) and seg_variants_on (vk_draw.cpp) with the
vendor fixes, where MoltenVK keeps every fix made for it and KosmicKrisp gets TexOrder's stored reads alone of them, beside
segmented binding (every Apple driver) and the out-of-bounds fetches (every GPU but NVIDIA's).

    python -I -B tests/test_vendor_fixes.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

# name, vendor, driver id, device type, driverInfo -> fetch_bounds, nan_bits, gather_offset, set_for_tables, set_for_lengths, index8_size, index8_raw
DEVICES = [
    ("RTX 3090, NVIDIA's Linux driver", 0x10DE, "NVIDIA_PROPRIETARY", "DISCRETE_GPU", "580.105.08", "00000000"),
    ("RTX 4070 laptop, NVIDIA's Windows driver", 0x10DE, "NVIDIA_PROPRIETARY", "DISCRETE_GPU", "581.57", "00000000"),
    ("GTX 1650, NVK", 0x10DE, "MESA_NVK", "DISCRETE_GPU", "Mesa 26.0.1", "00000000"),
    ("RX 6700 XT, AMD's Windows driver (RDNA 2 branch)", 0x1002, "AMD_PROPRIETARY", "DISCRETE_GPU",
     "26.10.1 (AMD proprietary shader compiler)", "11100000"),
    ("RX 5700, AMD's Windows driver (RDNA 1 branch)", 0x1002, "AMD_PROPRIETARY", "DISCRETE_GPU",
     "25.9.1 (AMD proprietary shader compiler)", "11100000"),
    ("RX 9070 XT, AMD's Windows driver (LLPC)", 0x1002, "AMD_PROPRIETARY", "DISCRETE_GPU", "26.10.1 (LLPC)", "10100000"),
    ("RX 7600, AMD's Windows driver, no driverInfo", 0x1002, "AMD_PROPRIETARY", "DISCRETE_GPU", "", "10100000"),
    ("AMD's driver naming another shader compiler", 0x1002, "AMD_PROPRIETARY", "DISCRETE_GPU", "26.10.1 (LLPC shader compiler)",
     "10100000"),
    ("RX 580, RADV", 0x1002, "MESA_RADV", "DISCRETE_GPU", "Mesa 26.2.5", "10100000"),
    ("Steam Deck, RADV", 0x1002, "MESA_RADV", "INTEGRATED_GPU", "Mesa 25.1.0", "10100000"),
    ("RX 6800, AMDVLK", 0x1002, "AMD_OPEN_SOURCE", "DISCRETE_GPU", "2025.Q2.1 (LLPC)", "10100000"),
    ("UHD Graphics, Intel's Windows driver", 0x8086, "INTEL_PROPRIETARY_WINDOWS", "INTEGRATED_GPU", "101.7088", "10100000"),
    ("Iris Xe, Intel's Windows driver", 0x8086, "INTEL_PROPRIETARY_WINDOWS", "INTEGRATED_GPU", "101.7092", "10100000"),
    ("Arc B580, Intel's Windows driver", 0x8086, "INTEL_PROPRIETARY_WINDOWS", "DISCRETE_GPU", "101.8132", "10100000"),
    ("Iris Xe, ANV", 0x8086, "INTEL_OPEN_SOURCE_MESA", "INTEGRATED_GPU", "Mesa 26.0.1", "10100000"),
    ("llvmpipe", 0x10005, "MESA_LLVMPIPE", "CPU", "Mesa 26.0.1 (LLVM 20.1.8)", "10000000"),
    ("Apple M4 Max, MoltenVK", 0x106B, "MOLTENVK", "INTEGRATED_GPU", "1.4.2", "10011111"),
]
FIELDS = ['fetch_bounds', 'nan_bits', 'gather_offset', 'set_for_tables', 'set_for_lengths', 'index8_size', 'index8_raw',
          'worker_caches']
SWITCHES = ["RX_VK_FETCH_BOUNDS", "RX_VK_NAN_BITS", "RX_VK_GATHER_OFFSET", "RX_VK_SET_FOR_TABLES",
            "RX_VK_SET_FOR_LENGTHS", "RX_VK_INDEX8_SIZE", "RX_VK_INDEX8_RAW", "RX_VK_WORKER_CACHES"]   # (FIELDS' order)

FIXTURE = r"""
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "device_policy.h"
using namespace mkwvk;
static std::map<std::string, std::string> env;
static const char* get(const char* name) {
    auto it = env.find(name);
    return it == env.end() ? nullptr : it->second.c_str();
}
static void print(const char* what, const DevicePolicy& x) {
    std::printf("%s %d%d%d%d%d%d%d%d\n", what, x.fetch_bounds, x.nan_bits, x.gather_offset, x.set_for_tables, x.set_for_lengths, x.index8_size, x.index8_raw, x.worker_caches);
}
int main() {
    struct D { const char* name; uint32_t vendor; VkDriverId driver; VkPhysicalDeviceType type; const char* info; };
    const D devices[] = {
@@DEVICES@@
    };
    for (const D& d : devices) {
        DeviceFacts f;
        f.vendor_id = d.vendor, f.driver_id = d.driver, f.device_type = d.type, f.driver_info = d.info;
        DevicePolicy x = device_policy(f);
        print(d.name, x);
        device_policy_fixes_env(x, get);   // (no switch set: as it was)
        print(d.name, x);
        const char* names[] = {@@SWITCHES@@};
        for (const char* n : names)
            for (const char* v : {"0", "1", ""}) {
                env.clear();
                env[n] = v;
                DevicePolicy y = device_policy(f);
                device_policy_fixes_env(y, get);
                std::printf("%s=%s ", n, v);
                print(d.name, y);
            }
        env.clear();
    }
    return 0;
}
"""


def cut(text, marker):
    at = text.index(marker)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


def check_source():
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    at = main.index("dev.policy = device_policy(pf);")
    for text in ("device_policy_fixes_env(dev.policy,",):
        if main.find(text, at) < 0:
            raise SystemExit("FAIL: vk_main.cpp: %s not after the fixes are made" % text)
    if main.index("device_policy_fixes_env(dev.policy,") > main.index("vkCreateDevice(dev.physical, &ci"):
        raise SystemExit("FAIL: the fixes are made after the device")
    for field in ("vendor_id = dev.props.vendorID", "driver_id = dev.driver.driverID", "device_type = dev.props.deviceType",
                  "driver_info = dev.driver.driverInfo"):
        if "pf." + field not in main:
            raise SystemExit("FAIL: vk_main.cpp does not fill the facts' %s" % field)
    coop = (VK / "vk_coopmat.cpp").read_text(encoding="utf-8")
    for text in ("Shader::Backend::SPIRV::fetch_bounds = dev.policy.fetch_bounds;", "Shader::Backend::SPIRV::nan_bits = dev.policy.nan_bits;",
                 "Shader::Backend::SPIRV::fetch_bounds_buffers = dev.policy.fetch_bounds && !dev.features.robustBufferAccess;"):
        if text not in cut(coop, "void coopmat_init() {"):
            raise SystemExit("FAIL: coopmat_init does not set %s" % text)
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    if "p.need_gather_subpixel_offset = dev.policy.gather_offset;" not in cut(shader, "Shader::Profile make_profile() {"):
        raise SystemExit("FAIL: make_profile does not set the gather offset")
    stamp = cut(shader, "uint64_t translator_stamp() {")
    for text in ("fetch_bounds ? 16u : 0u", "nan_bits ? 32u : 0u", "profile().need_gather_subpixel_offset ? 64u : 0u",
                 "fetch_bounds_buffers ? 128u : 0u"):
        if text not in stamp:
            raise SystemExit("FAIL: the program cache's stamp lacks %s" % text)
    # (set_for_tables and set_for_lengths choose how a set is bound, not what the shaders are: the layouts read them, the
    # translation does not)
    for fix in ("set_for_tables", "set_for_lengths", "array_length"):
        if fix in stamp or fix in cut(shader, "Shader::Profile make_profile() {"):
            raise SystemExit("FAIL: %s reaches the translation: it would translate every program again" % fix)
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    pushes = cut(draw, "bool layout_pushes(")
    for text in ("dev.policy.set_for_tables", "dev.policy.set_for_lengths", "st.array_length > 0",
                 "st.array_length < 0 && st.info.uses_global_memory"):
        if text not in pushes:
            raise SystemExit("FAIL: layout_pushes does not read %s" % text)
    if "p.push = layout_pushes(p, bindings, stage_first, total);" not in cut(draw, "void ensure_layout(Program& p) {"):
        raise SystemExit("FAIL: ensure_layout does not decide the push through layout_pushes")
    # (the programs set_for_tables gives a set for their read_write textures, and for a stage's buffers, textures or samplers past
    # a Metal function's tables, are counted, and logged at close)
    for count in ("st_sets_for_rw_textures", "st_sets_for_buffers", "st_sets_for_textures", "st_sets_for_samplers"):
        if count + "++" not in pushes or count not in cut(draw, "void draw_layouts_report() {"):
            raise SystemExit("FAIL: the programs set_for_tables gives a set are not counted for the close's log (%s)" % count)
    # (set_for_tables' ordinary sets are update-after-bind layouts, test_set_for_tables; the recording's pools, which hold them, are
    # made update-after-bind under the same fix)
    pool_flag = "if (dev.policy.set_for_tables) ci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;"
    if pool_flag not in cut(draw, "VkDescriptorPool make_pool(uint32_t shift = 0) {"):
        raise SystemExit("FAIL: make_pool does not make set_for_tables' pools update-after-bind")
    for fix in ("dev.policy.set_for_tables", "dev.policy.set_for_lengths"):
        if fix not in main[at:main.index("vkCreateDevice(dev.physical, &ci")]:
            raise SystemExit("FAIL: the vendor fixes' log line at device creation does not say %s" % fix)
    if "draw_layouts_report();" not in cut(main, "void mkwvk_close_asked(void) {"):
        raise SystemExit("FAIL: the close does not log how many programs set_for_lengths gave a set")
    # (each stage's note is made wherever its SPIR-V passes the program cache: saved after translation, read whole, and read
    # later for a program read without its code), beside its phis
    cache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    note = "array_length = spirv_lengths::array_length(spirv%s.data(), spirv%s.size());"
    for where, text in (("void program_cache_save(", "p.stages[k]." + note % ("[k]", "[k]")),
                        ("void program_cache_read(FILE* in,", "st." + note % ("", "")),
                        ("bool complete_from(", "st." + note % ("", ""))):
        if text not in cut(cache, where):
            raise SystemExit("FAIL: vk_progcache.cpp %s does not note the stage's OpArrayLength" % where)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    rows = ",\n".join('        {"%s", 0x%X, VK_DRIVER_ID_%s, VK_PHYSICAL_DEVICE_TYPE_%s, "%s"}' % (n, v, d, t, i)
                      for n, v, d, t, i, _ in DEVICES)
    with tempfile.TemporaryDirectory(prefix="vendor-fixes-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture"
        cpp.write_text(FIXTURE.replace("@@DEVICES@@", rows).replace("@@SWITCHES@@", ", ".join('"%s"' % s for s in SWITCHES)),
                       encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Werror", "-I" + str(VK), "-I" + str(args.headers),
                            str(cpp), "-o", str(exe)], capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("the fixture did not build")
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, check=True).stdout.splitlines()
    per_device = 2 + len(FIELDS) * 3
    if len(out) != per_device * len(DEVICES):
        raise SystemExit("FAIL: %d lines" % len(out))
    failures = []
    for k, (name, _, _, _, _, want) in enumerate(DEVICES):
        lines = out[k * per_device:(k + 1) * per_device]
        for line in lines[:2]:
            if line.split()[-1] != want:
                failures.append("%s: %s, expected %s" % (name, line.split()[-1], want))
        for i, line in enumerate(lines[2:]):
            switch, value = SWITCHES[i // 3], ["0", "1", ""][i % 3]
            got = list(line.split()[-1])
            expect = list(want)
            if value:
                field = i // 3
                expect[field] = "1" if value == "1" else "0"
            if got != expect:
                failures.append("%s with %s=%s: %s, expected %s" % (name, switch, value, "".join(got), "".join(expect)))
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    print("ok: %d devices, each fix on only where it is for, none on NVIDIA's driver; every switch forces its fix both ways"
          % len(DEVICES))
    check_cache_fixes(args.cxx, args.headers)
    check_apple_drivers(args.cxx, args.headers)


# (the pipeline cache fixes, MoltenVK's alone, checked last by main: a cache per preparation worker, and the cache's files neither
# read nor written, on the same devices and on MoltenVK, in the vendor fixes' log line. worker_caches has its own switch;
# pcache_no_load is the device's default for RX_VK_PCACHE_LOAD, which vk_draw.cpp applies where the files are read (over the
# device's default), so device_policy_fixes_env leaves it alone whatever that switch says)
CACHE_FIXTURE = r"""
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "device_policy.h"
using namespace mkwvk;
static std::map<std::string, std::string> env;
static const char* get(const char* name) {
    auto it = env.find(name);
    return it == env.end() ? nullptr : it->second.c_str();
}
int main() {
    struct D { const char* name; uint32_t vendor; VkDriverId driver; };
    const D devices[] = {
@@DEVICES@@
    };
    for (const D& d : devices) {
        DeviceFacts f;
        f.vendor_id = d.vendor, f.driver_id = d.driver;
        const char* cases[][2] = {{"", ""}, {"RX_VK_WORKER_CACHES", "0"}, {"RX_VK_WORKER_CACHES", "1"},
                                  {"RX_VK_PCACHE_LOAD", "0"}, {"RX_VK_PCACHE_LOAD", "1"}};
        for (const auto& c : cases) {
            env.clear();
            if (*c[0]) env[c[0]] = c[1];
            DevicePolicy x = device_policy(f);
            device_policy_fixes_env(x, get);
            std::printf("%s|%s=%s|%d%d\n", d.name, c[0], c[1], (int)x.worker_caches, (int)x.pcache_no_load);
        }
    }
    return 0;
}
"""


def check_cache_fixes(cxx, headers):
    devices = [(n, v, d) for n, v, d, _, _, _ in DEVICES] + [("Apple M4 Max, MoltenVK 1.4.2", 0x106B, "MOLTENVK")]
    rows = ",\n".join('        {"%s", 0x%X, VK_DRIVER_ID_%s}' % row for row in devices)
    with tempfile.TemporaryDirectory(prefix="vendor-cache-fixes-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture"
        cpp.write_text(CACHE_FIXTURE.replace("@@DEVICES@@", rows), encoding="utf-8")
        r = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Werror", "-I" + str(VK), "-I" + str(headers), str(cpp), "-o", str(exe)],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the pipeline cache fixes' fixture did not build (device_policy.h: worker_caches, pcache_no_load)")
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, check=True).stdout.splitlines()
    failures = []
    if len(out) != 5 * len(devices):
        failures.append("%d lines" % len(out))
    for line in out:
        name, case, got = line.split("|")
        moltenvk = "MoltenVK" in name
        worker = {"RX_VK_WORKER_CACHES=0": "0", "RX_VK_WORKER_CACHES=1": "1"}.get(case, "1" if moltenvk else "0")
        want = worker + ("1" if moltenvk else "0")   # (pcache_no_load: the driver's alone, RX_VK_PCACHE_LOAD or not)
        if got != want:
            failures.append("%s with %s: worker_caches, pcache_no_load %s, expected %s" % (name, case or "no switch", got, want))
    # (the device's fixes logged as it is made, and the files' switch applied where they are read, over the device's default)
    main_cpp = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    log = main_cpp[main_cpp.index('logf("vk: vendor fixes for'):]
    log = log[:log.index(";")]
    for text in ("(int)dev.policy.worker_caches", "(int)dev.policy.pcache_no_load"):
        if text not in log:
            failures.append("vk_main.cpp: the vendor fixes' log line lacks %s" % text)
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    load = cut(draw, "bool pcache_load_off() {")
    if 'getenv("RX_VK_PCACHE_LOAD")' not in load or "dev.policy.pcache_no_load" not in load or \
            load.index('getenv("RX_VK_PCACHE_LOAD")') > load.index("dev.policy.pcache_no_load"):
        failures.append("vk_draw.cpp: pcache_load_off does not take RX_VK_PCACHE_LOAD over the device's pcache_no_load")
    if "bool pcache_files_unused() { return pcache_load_off() && dev.policy.pcache_no_load; }" not in draw:
        failures.append("vk_draw.cpp: no pcache_files_unused, the files left unused where the driver carries nothing itself")
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    print("ok: %d devices: a cache per worker and the cache's files unread on MoltenVK alone; RX_VK_WORKER_CACHES forces the first, "
          "RX_VK_PCACHE_LOAD is applied where the files are read" % len(devices))


# (the Apple drivers' decisions together: make_profile cut from vk_shader.cpp and seg_variants_on from vk_draw.cpp, run with the
# real device_policy.h on made-up devices. MoltenVK keeps every fix made for it. KosmicKrisp (Mesa's driver on Metal 4: nullDescriptor,
# its own NIR to MSL, no SPIRV-Cross) gets only TexOrder's stored reads and image barriers of them: TO-01 with the flag off read a
# whole image buffer after the same invocation's later atomic there, and every other MoltenVK fix's probe matched Vulkan without
# it, or was not measured (the pipeline cache's and the compiler service's: reports/2026-11-14-kosmickrisp.md, section 6).
# Segmented binding is every Apple driver's, the out-of-bounds fetches every GPU's but NVIDIA's. Built twice: as the compiler has
# it, and with the Apple gates of make_profile and seg_variants_on taken as true, so a host that is not a Mac checks them too. The
# columns are the fixes this tree makes; the MSL nesting bound's, the pipeline cache's and the compiler service's join them where
# the tree has those)
APPLE_COLUMNS = ["materialize_image_reads", "emulate_null_descriptors", "set_for_tables", "set_for_lengths", "fetch_bounds",
                 "seg_variants_on"]
APPLE_GATED = {"materialize_image_reads", "emulate_null_descriptors", "seg_variants_on"}   # (off, not Apple: no segmented domain)
# name, vendor, driver id, nullDescriptor -> APPLE_COLUMNS on Apple
APPLE_DEVICES = [
    ("Apple M4 Max, MoltenVK", 0x106B, "MOLTENVK", 0, "111111"),
    ("Apple M4 Max, KosmicKrisp", 0x106B, "MESA_KOSMICKRISP", 1, "100011"),
    ("RTX 3090, NVIDIA's Linux driver", 0x10DE, "NVIDIA_PROPRIETARY", 1, "000001"),
    ("RX 9070 XT, RADV", 0x1002, "MESA_RADV", 1, "000011"),
]
APPLE_FIXTURE = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "device_policy.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/stage.h"   // (make_profile: MoltenVK's vertex-function stages, SubgroupVertex)
using namespace mkwvk;
struct {   // (vk_internal.h's Device: what make_profile reads)
    uint32_t subgroup_max = 32;
    VkShaderStageFlags subgroup_stages = VK_SHADER_STAGE_ALL;   // (every stage lists subgroups: none cleared)
    VkDriverId driver_id{};
    bool float_atomic_add = false, null_descriptor = false;
    struct { uint32_t driverVersion = 0; struct { uint64_t minStorageBufferOffsetAlignment = 16; } limits; } props;
    struct {
        VkShaderFloatControlsIndependence denormBehaviorIndependence = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL,
                                          roundingModeIndependence = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL;
        VkBool32 shaderSignedZeroInfNanPreserveFloat16 = 1, shaderSignedZeroInfNanPreserveFloat32 = 1,
                 shaderDenormPreserveFloat32 = 1, shaderDenormFlushToZeroFloat32 = 1;
    } float_controls;
    struct { bool shaderStorageImageArrayNonUniformIndexing = true, shaderUniformTexelBufferArrayNonUniformIndexing = true,
             shaderStorageTexelBufferArrayNonUniformIndexing = true;
        uint32_t shaderBufferInt64Atomics = 1; } vk12;
    DevicePolicy policy;
} dev;
inline bool texel_codecs_on() { return false; }
inline bool table_loops_on() { return false; }   // (GmLoop's switch: not one of the columns checked here)
inline bool local_zero_loop_on() { return false; }   // (LocalMemBuffer's switch: not one of the columns checked here)
inline bool gpu_span_any() { return false; }   // (no segmented domain)
@@ALIGN@@
@@PROFILE@@
@@SEG@@
int main() {
    struct D { const char* name; uint32_t vendor; VkDriverId driver; bool null_descriptor; };
    const D devices[] = {
@@DEVICES@@
    };
    for (const D& d : devices) {
        DeviceFacts f;
        f.vendor_id = d.vendor, f.driver_id = d.driver;
        dev.driver_id = d.driver, dev.null_descriptor = d.null_descriptor;
        dev.policy = device_policy(f);
        const Shader::Profile p = make_profile();
        const DevicePolicy& x = dev.policy;
        std::printf("%s|%d%d%d%d%d%d\n", d.name, p.materialize_image_reads, p.emulate_null_descriptors, x.set_for_tables,
                    x.set_for_lengths, x.fetch_bounds, seg_variants_on());
    }
#if defined(__APPLE__)
    std::printf("apple|1\n");
#else
    std::printf("apple|0\n");
#endif
    return 0;
}
"""


def check_apple_drivers(cxx, headers):
    gate = "#if defined(__APPLE__)"
    profile = cut((VK / "vk_shader.cpp").read_text(encoding="utf-8"), "Shader::Profile make_profile() {")
    seg = cut((VK / "vk_draw.cpp").read_text(encoding="utf-8"), "bool seg_variants_on() {")
    if profile.count(gate) != 1 or seg.count(gate) != 1:
        raise SystemExit("FAIL: make_profile or seg_variants_on no longer has one Apple gate: update this check")
    align = cut((VK / "vk_internal.h").read_text(encoding="utf-8"), "inline uint64_t storage_binding_align() {")
    rows = ",\n".join('        {"%s", 0x%X, VK_DRIVER_ID_%s, %s}' % (n, v, d, "true" if null else "false")
                      for n, v, d, null, _ in APPLE_DEVICES)
    failures = []
    with tempfile.TemporaryDirectory(prefix="vendor-apple-drivers-") as tmp:
        tmp = Path(tmp)
        for forced in (False, True):
            cpp, exe = tmp / ("forced.cpp" if forced else "native.cpp"), tmp / ("forced" if forced else "native")
            text = APPLE_FIXTURE.replace("@@ALIGN@@", align).replace("@@DEVICES@@", rows)
            text = text.replace("@@PROFILE@@", profile.replace(gate, "#if 1") if forced else profile)
            text = text.replace("@@SEG@@", seg.replace(gate, "#if 1") if forced else seg)
            cpp.write_text(text, encoding="utf-8")
            r = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Werror", "-I" + str(VK), "-I" + str(VK / "eden"),
                                "-I" + str(ROOT / "gpu" / "third_party" / "suyu"), "-I" + str(headers), str(cpp), "-o", str(exe)],
                               capture_output=True, text=True, timeout=300)
            if r.returncode:
                print(r.stdout + r.stderr)
                raise SystemExit("FAIL: the Apple drivers' fixture did not build (make_profile, seg_variants_on, device_policy.h)")
            out = dict(line.split("|") for line in
                       subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, check=True).stdout.splitlines())
            apple = out.pop("apple", "") == "1" or forced
            if len(out) != len(APPLE_DEVICES):
                failures.append("%d devices printed" % len(out))
            for name, _, _, _, want in APPLE_DEVICES:
                got = out.get(name, "")
                for k, column in enumerate(APPLE_COLUMNS):
                    expect = want[k] if apple or column not in APPLE_GATED else "0"
                    if got[k:k + 1] != expect:
                        failures.append("%s%s: %s %s, expected %s" % (name, " (Apple gates taken as true)" if forced else "",
                                                                       column, got[k:k + 1] or "missing", expect))
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    print("ok: Apple drivers: MoltenVK keeps all %d of its fixes; KosmicKrisp gets materialize_image_reads alone of them, with "
          "segmented binding and fetch_bounds (as compiled, and with the Apple gates taken as true)" % (len(APPLE_COLUMNS) - 2))


if __name__ == "__main__":
    main()