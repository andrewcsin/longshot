"""HDR readiness UX: upfront probe cache, LS_CAP_HDR preservation, SDR sub-row locks, Recheck HDR, and unobstructed tune bar.

Checks (no game or GPU needed):
1. gpu/vk/settings/caps.cpp preserves LS_CAP_HDR when opts.hdr == 0 even if dev.hdr_sdr_why is
   hdr_sdr_no_extension or hdr_sdr_driver, so the HDR row stays visible to show the readiness hint.
2. gpu/vk/vk_main.cpp create_swapchain probes HDR readiness when opts.hdr == 0, caches the Win32
   system_hdr_on() query per (surface, monitor) so SDR swapchain resizes do not re-query CCD, and
   re-probes on surface/monitor change or explicit recheck_hdr action.
3. gpu/vk/settings/settings.cpp locks hdr_paper_white, hdr_peak_brightness, hdr_contrast, and
   hdr_tone_mapper with "hdr_inactive" whenever opts.hdr != 0 && !dev.hdr, registers RENDERER_ACTION
   "recheck_hdr", and vk_replay.cpp triggers swapchain recreation when a recheck is pending.
4. game/mods/hdr/mod.toml declares value == 0 readiness hints, single-line help strings, and the
   recheck_hdr button; renderer_reasons.rs maps "hdr_inactive".
5. menu_frame.rs / ui.rs and system/menu suppress $shade while live-tuning active HDR sliders, and
   LS_CAPS_LAYOUT / hdr_encode.comp stay untouched (zero ABI or shader split churn).

Run with: python -I tests/test_hdr_readiness_ux.py [--cxx g++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import SETTINGS_CXX  # noqa: E402


def block(text, marker):
    start = text.index(marker)
    opening = text.index("{", start)
    depth = 0
    for at in range(opening, len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated block: " + marker)


CAPS_FIXTURE = r"""
#include <cstdint>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL caps %d: %s\n", __LINE__, #x); return 1; } } while (0)
enum : uint32_t { LS_CAP_HDR = 1u << 11 };
/* ENUM */
struct Device { bool hdr = false; HdrSdrWhy hdr_sdr_why = hdr_sdr_none; } dev;
struct Options { int hdr = 0; } opts;
uint32_t hdr_cap_bit(bool hdr, int opt_hdr, HdrSdrWhy why) {
    dev.hdr = hdr;
    opts.hdr = opt_hdr;
    dev.hdr_sdr_why = why;
    uint32_t bits = 0;
    /* CAP_LINE */
    return bits;
}
int main() {
    // When HDR is Off (opts.hdr == 0), LS_CAP_HDR must stay set even on driver/extension mismatch
    // so the HDR row stays visible and shows the upfront readiness hint.
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_none) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_os_off) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_no_extension) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_driver) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_unknown) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(false, 0, hdr_sdr_headset) == LS_CAP_HDR);
    // When HDR is On (opts.hdr != 0) and swapchain stayed SDR due to driver/extension, existing hide rule holds.
    CHECK(hdr_cap_bit(false, 1, hdr_sdr_no_extension) == 0);
    CHECK(hdr_cap_bit(false, 1, hdr_sdr_driver) == 0);
    CHECK(hdr_cap_bit(false, 1, hdr_sdr_os_off) == LS_CAP_HDR);
    CHECK(hdr_cap_bit(true, 1, hdr_sdr_none) == LS_CAP_HDR);
    std::puts("PASS: LS_CAP_HDR preserved when opts.hdr == 0");
}
"""

PROBE_FIXTURE = r"""
/* SETTINGS */
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL probe %d: %s (why=%d sys_calls=%d lines=%d)\n", __LINE__, #x, (int)dev.hdr_sdr_why, sys_calls, lines); return 1; } } while (0)
enum VkFormat { VK_FORMAT_B8G8R8A8_UNORM = 44, VK_FORMAT_A2R10G10B10_UNORM_PACK32 = 58, VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64 };
enum VkColorSpaceKHR { VK_COLOR_SPACE_SRGB_NONLINEAR_KHR = 0, VK_COLOR_SPACE_HDR10_ST2084_EXT = 1000104008 };
struct VkSurfaceFormatKHR { VkFormat format; VkColorSpaceKHR colorSpace; };
/* ENUM */
struct Device {
    bool swapchain_colorspace = true;
    bool hdr = false;
    HdrSdrWhy hdr_sdr_why = hdr_sdr_none;
    void* surface = (void*)0x1000;
} dev;
struct Options { int hdr = 0; } opts;
namespace headset { bool is = false; bool on() { return is; } }
int windows_says = 0;
const char* windows_display = "Monitor A";
int sys_calls = 0;
[[maybe_unused]] uintptr_t cur_monitor = 0x1;
[[maybe_unused]] bool recheck_pending = false;
[[maybe_unused]] uintptr_t hdr_probe_monitor() { return cur_monitor; }
[[maybe_unused]] bool hdr_recheck_take() {
    const bool r = recheck_pending;
    recheck_pending = false;
    return r;
}
int system_hdr_on(std::string* display) {
    sys_calls++;
    if (display) *display = windows_display;
    return windows_says;
}
std::string said;
int lines = 0;
void logf(const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    said = b;
    lines++;
}
VkFormat pick(const std::vector<VkSurfaceFormatKHR>& formats) {
    VkSurfaceFormatKHR fmt = formats[0];
/* PICK */
    return fmt.format;
}
int main() {
    mkwvk::test_settings().hdr_paper_white = 200;
    mkwvk::test_settings().hdr_peak_brightness = 1000;
    const std::vector<VkSurfaceFormatKHR> sdr{{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};
    std::vector<VkSurfaceFormatKHR> hdr = sdr;
    hdr.push_back({VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT});

    // 1. opts.hdr == 0 with SDR-only surface: probes once upfront, reports hdr_sdr_os_off, emits no log line.
    opts.hdr = 0;
    windows_says = 0;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_os_off);
    CHECK(sys_calls == 1 && lines == 0);

    // 2. Subsequent SDR swapchain resize on the same surface & monitor: uses cached probe (0 new CCD calls).
    windows_says = 1;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_os_off);
    CHECK(sys_calls == 1 && lines == 0);

    // 3. Monitor change invalidates cache and runs one fresh probe.
    cur_monitor = 0x2;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_driver);
    CHECK(sys_calls == 2 && lines == 0);

    // 4. Surface change invalidates cache and runs one fresh probe.
    dev.surface = (void*)0x2000;
    windows_says = -1;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_unknown);
    CHECK(sys_calls == 3 && lines == 0);

    // 5. Explicit recheck_hdr invalidates cache on the same surface & monitor.
    windows_says = 0;
    recheck_pending = true;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_os_off);
    CHECK(sys_calls == 4 && lines == 0);

    // 6. HDR10 surface listed while opts.hdr == 0: ready (hdr_sdr_none), no OS query needed.
    CHECK(pick(hdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_none);
    CHECK(sys_calls == 4 && lines == 0);

    // 6b. Returning from HDR10 to SDR on the same (surface, monitor) invalidates stale cache and re-probes.
    windows_says = 1;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_driver);
    CHECK(sys_calls == 5 && lines == 0);
    CHECK(pick(hdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_none);
    windows_says = 0;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_os_off);
    CHECK(sys_calls == 6 && lines == 0);

    // 6c. Headset transition on the same (surface, monitor) invalidates stale cache and re-probes.
    headset::is = true;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_headset);
    CHECK(sys_calls == 6 && lines == 0);
    headset::is = false;
    windows_says = 1;
    CHECK(pick(sdr) == VK_FORMAT_B8G8R8A8_UNORM && !dev.hdr && dev.hdr_sdr_why == hdr_sdr_driver);
    CHECK(sys_calls == 7 && lines == 0);

    // 7. Turning HDR On picks HDR10 and logs once.
    opts.hdr = 1;
    CHECK(pick(hdr) == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && dev.hdr && dev.hdr_sdr_why == hdr_sdr_none);
    CHECK(lines == 1);

    std::puts("PASS: cached SDR HDR readiness probe + monitor/surface/recheck invalidation");
}
"""

LOCK_FIXTURE = r"""
#include <cstdio>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL lock %d: %s\n", __LINE__, #x); return 1; } } while (0)
struct Device { bool hdr = false; } dev;
struct Options { int hdr = 0; } opts;
/* LOCK_FN */
int main() {
    opts.hdr = 0, dev.hdr = false;
    CHECK(lock_hdr_subrow() == nullptr);
    opts.hdr = 1, dev.hdr = true;
    CHECK(lock_hdr_subrow() == nullptr);
    opts.hdr = 2, dev.hdr = true;
    CHECK(lock_hdr_subrow() == nullptr);
    opts.hdr = 1, dev.hdr = false;
    CHECK(lock_hdr_subrow() && std::strcmp(lock_hdr_subrow(), "hdr_inactive") == 0);
    opts.hdr = 2, dev.hdr = false;
    CHECK(lock_hdr_subrow() && std::strcmp(lock_hdr_subrow(), "hdr_inactive") == 0);
    std::puts("PASS: HDR sub-row lock gates on opts.hdr && !dev.hdr");
}
"""


def compile_and_run(cxx, source, name):
    with tempfile.TemporaryDirectory(prefix="hdr-readiness-") as tmp:
        src = Path(tmp) / (name + ".cpp")
        exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
        src.write_text(source, encoding="utf-8")
        if Path(cxx).name.lower() in ("cl", "cl.exe", "clang-cl", "clang-cl.exe"):
            cmd = [cxx, "/nologo", "/std:c++20", "/EHsc", "/W3", "/WX", "/D_CRT_SECURE_NO_WARNINGS", str(src),
                   "/Fo" + str(Path(tmp) / (name + ".obj")), "/Fe" + str(exe)]
        else:
            cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", str(src), "-o", str(exe)]
        subprocess.run(cmd, cwd=tmp, check=True)
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        if res.returncode != 0:
            raise AssertionError(f"{name} failed:\n{res.stdout}\n{res.stderr}".strip())
        if res.stdout.strip():
            print(res.stdout.strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    errors = []
    internal = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    enum_m = re.search(r"enum HdrSdrWhy : int \{[^}]*\};", internal)
    if not enum_m:
        raise SystemExit("FAIL: enum HdrSdrWhy not found in vk_internal.h")
    enum_src = enum_m.group(0)

    # 1. LS_CAP_HDR preservation in gpu/vk/settings/caps.cpp
    caps_cpp = (ROOT / "gpu/vk/settings/caps.cpp").read_text(encoding="utf-8")
    cap_line = next((line.strip() for line in caps_cpp.splitlines() if "bits |= LS_CAP_HDR;" in line), None)
    if not cap_line:
        errors.append("caps.cpp: LS_CAP_HDR line not found")
    else:
        try:
            compile_and_run(args.cxx, CAPS_FIXTURE.replace("/* ENUM */", enum_src).replace("/* CAP_LINE */", cap_line), "caps")
        except AssertionError as e:
            errors.append(str(e))

    # 2. Cached HDR readiness probe in gpu/vk/vk_main.cpp
    main_cpp = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    swap = block(main_cpp, "bool create_swapchain(")
    begin = swap.find("    dev.hdr = false;\n")
    end = swap.find("    // mailbox when the driver has it")
    if begin < 0 or end < begin:
        errors.append("vk_main.cpp: create_swapchain HDR block not found")
    else:
        pick = swap[begin:end]
        try:
            compile_and_run(
                args.cxx,
                PROBE_FIXTURE.replace("/* SETTINGS */", SETTINGS_CXX).replace("/* ENUM */", enum_src).replace("/* PICK */", pick),
                "probe",
            )
        except AssertionError as e:
            errors.append(str(e))

    # 3. RENDERER_LOCK for HDR sub-rows, RENDERER_ACTION "recheck_hdr", vk_replay wiring, renderer_reasons
    settings_cpp = (ROOT / "gpu/vk/settings/settings.cpp").read_text(encoding="utf-8")
    if "lock_hdr_subrow(" not in settings_cpp:
        errors.append("settings.cpp: missing lock_hdr_subrow() for SDR sub-row locking")
    else:
        lock_fn = block(settings_cpp, "static const char* lock_hdr_subrow()")
        try:
            compile_and_run(args.cxx, LOCK_FIXTURE.replace("/* LOCK_FN */", lock_fn), "lock")
        except AssertionError as e:
            errors.append(str(e))
    for key in ("hdr_paper_white", "hdr_peak_brightness", "hdr_contrast", "hdr_tone_mapper"):
        if f'RENDERER_LOCK(lock_{key}, "{key}")' not in settings_cpp:
            errors.append(f"settings.cpp: missing RENDERER_LOCK for {key}")
    actions_cpp = (ROOT / "gpu/vk/settings/actions.cpp").read_text(encoding="utf-8")
    if 'RENDERER_ACTION(recheck_hdr, "recheck_hdr", false)' not in (settings_cpp + "\n" + actions_cpp):
        errors.append('gpu/vk/settings: missing RENDERER_ACTION(recheck_hdr, "recheck_hdr", false)')
    replay_cpp = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    if "hdr_recheck_pending()" not in replay_cpp:
        errors.append("vk_replay.cpp: present_image_with_trial does not check hdr_recheck_pending()")
    reasons_rs = (ROOT / "game/crates/api/src/services/renderer_reasons.rs").read_text(encoding="utf-8")
    if '"hdr_inactive"' not in reasons_rs:
        errors.append('renderer_reasons.rs: missing "hdr_inactive" lock reason')

    # 4. game/mods/hdr/mod.toml upfront hints, single-line help, and recheck_hdr button
    hdr_toml_text = (ROOT / "game/mods/hdr/mod.toml").read_text(encoding="utf-8")
    hdr_toml = tomllib.loads(hdr_toml_text)
    by_id = {s["id"]: s for s in hdr_toml.get("settings", [])}
    for s in hdr_toml.get("settings", []):
        h = s.get("help", "")
        if any(ord(ch) < 32 for ch in h):
            errors.append(f"hdr/mod.toml: {s['id']} help contains control/newline char")
    hdr_hints = by_id.get("hdr", {}).get("hintWhen", [])
    off_hints = [h for h in hdr_hints if "value == 0" in h.get("when", "")]
    if len(off_hints) < 4:
        errors.append(f"hdr/mod.toml: expected >=4 value == 0 readiness hintWhen rules, found {len(off_hints)}")
    if "recheck_hdr" not in by_id or by_id["recheck_hdr"].get("type") != "button":
        errors.append("hdr/mod.toml: missing recheck_hdr button setting")

    # 5. Unobstructed HDR tune bar ($shade suppression in menu_frame.rs + system/menu)
    menu_frame_rs = (ROOT / "game/crates/longshot-game/src/screens/menu_frame.rs").read_text(encoding="utf-8")
    if "pub unobstructed: bool" not in menu_frame_rs:
        errors.append("menu_frame.rs: missing FrameIn.unobstructed for $shade suppression while tuning HDR")
    ui_rs = (ROOT / "game/crates/longshot-game/src/ui.rs").read_text(encoding="utf-8")
    if "hdr_paper_white" not in ui_rs or "unobstructed" not in ui_rs:
        errors.append("ui.rs: does not activate unobstructed mode when focusing active HDR sliders")
    menu_rows = (ROOT / "game/mods/menu/src/rows.tsx").read_text(encoding="utf-8")
    menu_main = (ROOT / "game/mods/menu/src/main.tsx").read_text(encoding="utf-8")
    if "HDR_TUNE_KEYS" not in (menu_rows + menu_main):
        errors.append("system/menu: missing unobstructed HDR live-tuning bar (HDR_TUNE_KEYS)")

    # 6. Zero ABI / shader churn guardrails
    caps_h = (ROOT / "game/settings_caps.h").read_text(encoding="utf-8")
    if "#define LS_CAPS_LAYOUT 24u" not in caps_h:
        errors.append("game/settings_caps.h: LS_CAPS_LAYOUT must remain 24u (no ABI churn)")
    hdr_comp = (ROOT / "gpu/vk/shaders/hdr_encode.comp").read_text(encoding="utf-8")
    if "split_x" in hdr_comp:
        errors.append("gpu/vk/shaders/hdr_encode.comp: split_x must remain dropped (zero shader edits)")

    if errors:
        for e in errors:
            print("FAIL:", e, file=sys.stderr)
        raise SystemExit(1)
    print("PASS: HDR readiness UX, cached probe, LS_CAP_HDR preservation, SDR locks, and unobstructed tune bar")


if __name__ == "__main__":
    main()
