"""Compile and run the GPU clock's rules and its thread's ticks (gpu/vk/gpu_clock.h choose, Adapt, Worker, no_worker, with a
made-up device; no game/GPU), and check the renderer's wiring to them: the device policy's Auto read, the device's render
node and power level read, the state asked through an amdgpu context of its own once the device is made, the rule's thread
started last, and the game's waits timed at the renderer's entries. The rules are built twice: with the system's
<drm/amdgpu_drm.h>, and with a copy of it that has no stable power states, as before Linux 5.18.

python -I -B tests/test_gpu_clock.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tomllib
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


LITERAL = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'')   # (a string or character literal, escapes kept)


def strip_comments(text):
    """C or C++ source without its comments (// and /* */, each a space), its string and character literals as written"""
    out, i = [], 0
    while i < len(text):
        m = LITERAL.match(text, i) if text[i] in "\"'" else None
        if m:
            out.append(m.group())
            i = m.end()
        elif text.startswith("//", i):
            end = text.find("\n", i)
            while end > 0 and text[end - 1 - (text[end - 1] == "\r")] == "\\":   # (a line splice: the comment goes on)
                end = text.find("\n", end + 1)
            out.append(" ")
            i = len(text) if end < 0 else end
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            out.append(" ")
            i = len(text) if end < 0 else end + 2
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def source(path):
    """A source file as the checks read it: its code, without its comments"""
    return strip_comments((ROOT / path).read_text(encoding="utf-8"))


def squash(text):
    """Code with no spaces outside its literals (inside them, kept): a pin and the source compared so, a correct reformatting
    keeps the pin and a changed literal does not"""
    out, at = [], 0
    for m in LITERAL.finditer(text):
        out += ["".join(text[at:m.start()].split()), m.group()]
        at = m.end()
    return "".join(out) + "".join(text[at:].split())


def need(where, text, needles):
    """Each needle in text: as written, or as code (squash; a needle that is part of a literal is matched as written)"""
    for needle in needles:
        if needle not in text and squash(needle) not in squash(text):
            raise SystemExit(where + " no longer has: " + needle)


def body(text, marker):
    """The definition that marker begins in text (comments out: source), to its brace's match, braces in literals skipped;
    the marker found whatever the spaces between its characters (a brace on the next line)"""
    found = re.search(r"\s*".join(re.escape(c) for c in squash(marker)), text)
    if not found:
        raise SystemExit("not found: " + marker)
    start = found.start()
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        m = LITERAL.match(text, end) if text[end] in "\"'" else None
        if m:
            end = m.end()
            continue
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def in_order(where, text, *needles):
    """Each needle in text, each after the one before it"""
    need(where, text, needles)
    at, flat = 0, squash(text)
    for n in needles:
        at = flat.find(squash(n), at)
        if at < 0:
            raise SystemExit(where + ": not in this order: " + " < ".join(needles) + " (from: " + n + ")")
        at += len(squash(n))


def check_source():
    """The wiring only: what the rules decide, and what the rule's thread does with what the device answers, are run in
    tests/test_gpu_clock.cpp (gpu_clock.h choose, Adapt, Worker, no_worker, with a made-up device)"""
    main = source("gpu/vk/vk_main.cpp")
    create = body(main, "bool create_device() {")
    in_order("create_device", create, "vkCreateDevice(",
             "gpu_clock_device_created(has_extension(exts, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME));")
    # (the Deck as auto_profile tells it: the same names, the same flag)
    profile = body(main, "void auto_profile() {")
    need("auto_profile", profile, ['"Custom GPU 0405"', '"Custom GPU 0932"', 'getenv("SteamDeck")', "hw.integrated"])
    rules = source("gpu/vk/gpu_clock.h")
    need("gpu_clock.h", rules, ['"Custom GPU 0405"', '"Custom GPU 0932"'])
    # (WaitSpan: one swap of the word, then the total written by one atomic add and nothing else, comments aside; a load and
    # a store in its place loses another thread's add, which tests/test_gpu_clock.cpp's threads find only where the
    # scheduler interleaves them)
    span = body(rules, "struct WaitSpan {")
    need("WaitSpan", span, ["} while (!word.compare_exchange_weak(old, next, std::memory_order_relaxed, std::memory_order_relaxed));",
                            "if (counted) total.fetch_add(counted, std::memory_order_relaxed);"])
    if squash(span).count("total") != 2 or "#" in span:   # (its declaration and its add; nothing hidden from the compiler)
        raise SystemExit("WaitSpan: its total is named other than in its declaration and its one atomic add")
    # (gpu_clock_timed, whole: the span's begin, the wait, its end, and nothing else; a count of each wait's own time beside
    # them, by any name, counts nested waits twice, which the timed checks find only where no thread pauses inside the outer
    # call)
    timed = body(source("gpu/vk/vk_gpu_clock.h"), "int gpu_clock_timed(uint64_t timeout_ns,")
    whole = """{ if (!timeout_ns || !gpu_clock_adapting.load(std::memory_order_relaxed)) return wait();
                  if (gpu_clock_waits.begin(gpu_clock_now()) < 0) return wait();
                  const int r = wait();
                  gpu_clock_waits.end(gpu_clock_now());
                  return r; }"""
    if squash(timed[timed.index("{"):]) != squash(whole):
        raise SystemExit("gpu_clock_timed: no longer the span's begin, the wait and its end alone: " + timed)

    clock = source("gpu/vk/vk_gpu_clock.cpp")
    need("vk_gpu_clock.cpp", clock, ["static_assert(sizeof(Ctx) == 16", "kOpAllocCtx = 1;", "kOpSetStablePstate = 6;",
                                     "_IOWR('d', 0x40 + 0x02, Ctx)", "O_RDWR | O_CLOEXEC", "std::atomic<bool> gpu_clock_adapting{false};"])
    # (the request's fields in the kernel's order, which tests/test_gpu_clock.cpp checks against <drm/amdgpu_drm.h>)
    if squash("struct CtxIn { uint32_t op, flags, ctx_id; int32_t priority; };") not in squash(clock):
        raise SystemExit("vk_gpu_clock.cpp: CtxIn is no longer op, flags, ctx_id, priority, the kernel's order")

    # (the start: the device policy's Auto read before anything is looked at; nothing asked or read off the Deck unset; the
    # level and the render thread known before the choice; the state asked on the context just made; the file kept open
    # once it is held; the rule's thread started last)
    held = body(clock, "void gpu_clock_device_created(bool drm) {")
    need("gpu_clock_device_created", held, ['getenv("SteamDeck")', "VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU", "makedev(",
                                            '{nullptr, "0", "peak", "standard", "adaptive"}', 'char path[96], level[48] = "";'])
    in_order("gpu_clock_device_created", held, "f.auto_adapt = dev.policy.gpu_clock_adapt;",
             "f.env = setting_word(settings_start().gpu_clock,", "if (!gpu_clock::looked_at(f)) return;",
             "VkPhysicalDeviceDrmPropertiesEXT node{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};", "if (drm) {",
             "VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};", "p2.pNext = &node;",
             "vkGetPhysicalDeviceProperties2(dev.physical, &p2);", "if (!node.hasRender) {",
             'snprintf(path, sizeof path, "/sys/dev/char/%lld:%lld/device/power_dpm_force_performance_level",'
             " (long long)node.renderMajor, (long long)node.renderMinor);",
             "f.level = read_line(path, level, sizeof level) ? level : nullptr;",
             "f.render_thread = replay_render_thread_on();", "const gpu_clock::Choice c = gpu_clock::choose(f);",
             'snprintf(node_path, sizeof node_path, "/dev/dri/renderD%lld", (long long)node.renderMinor);',
             "const int fd = open(node_path, O_RDWR | O_CLOEXEC);",
             "if (fd < 0 || fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) ||"
             " st.st_rdev != makedev((unsigned)node.renderMajor, (unsigned)node.renderMinor)) {",
             "a.in.op = kOpAllocCtx;", "if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {",
             "a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = c.pstate;", "if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {")
    flat = squash(held)
    after = flat[flat.index(squash("a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = c.pstate;")):]
    after = after[after.index("return;}") + len("return;}"):]
    if "close(fd)" in after:
        raise SystemExit("gpu_clock_device_created: the render node's file must stay open once the state is held")
    if flat.count("adapt_start(") != 1 or not flat.endswith(squash("if (c.adapt) adapt_start(fd, id, path, c.pstate); }")):
        raise SystemExit("gpu_clock_device_created: the rule's thread is started last, once the start's state is held")

    # (the rule's thread: gpu_clock::Worker ticked every half second until it ends, the waits timed from before it starts
    # until it ends; no thread: gpu_clock::no_worker, the waits no longer timed)
    adapt = body(clock, "void adapt_start(")
    # (the level's path handed to the thread's Io by value, before the thread: an empty one would read no level, ever)
    in_order("adapt_start", adapt, "DrmIo io{fd, id, {}};", 'snprintf(io.path.data(), io.path.size(), "%s", path);', "try {")
    in_order("adapt_start", adapt, "gpu_clock_adapting.store(true, std::memory_order_relaxed);", "std::thread([io, start]() mutable {",
             "gpu_clock::Worker<DrmIo> w(io, start);",
             "do std::this_thread::sleep_for(std::chrono::milliseconds(500)); while (w.tick());",
             "gpu_clock_adapting.store(false, std::memory_order_relaxed); }).detach();",
             "} catch (const std::exception& e) {", "gpu_clock_adapting.store(false, std::memory_order_relaxed);",
             "switch (gpu_clock::no_worker(io, start)) {")
    io = body(clock, "struct DrmIo {")
    need("DrmIo", io, ["return gpu_clock_waits.total.load(std::memory_order_relaxed);", "return read_line(path.data(), out, n);",
                       "q.in.op = kOpSetStablePstate, q.in.ctx_id = id, q.in.flags = state;",
                       "if (ioctl(fd, kIoctlAmdgpuCtx, &q) == 0) return true; err = errno; return false;"])

    # (its documentation is the gpu_clock setting's help (system/renderer-settings, RX_VK_GPU_CLOCK's SETTING row in
    # gpu/vk/switches.def), which names the values that hold a clock, and its switch values map to them)
    toml = (ROOT / "game/mods/renderer-settings/mod.toml").read_text(encoding="utf-8")
    setting = next((b for b in toml.split("[[settings]]") if 'id = "gpu_clock"' in b), "")
    need("renderer-settings: the gpu_clock setting", setting,
         ['switch = "RX_VK_GPU_CLOCK"', 'options = ["Auto", "Off", "Peak", "Standard", "Adaptive"]',
          'switchValues = ["", "0", "peak", "standard", "adaptive"]', "Peak or Standard",
          "Adaptive: Standard, and Peak while the game waits for the GPU", "Peak throughout with the render thread",
          "Auto: Adaptive on the Steam Deck's APU"])
    # (and as the game reads it, not only as text: each option's switch value, Adaptive's "adaptive")
    parsed = next(s for s in tomllib.loads(toml)["settings"] if s["id"] == "gpu_clock")
    if (parsed.get("switch") != "RX_VK_GPU_CLOCK" or parsed.get("options") != ["Auto", "Off", "Peak", "Standard", "Adaptive"]
            or parsed.get("switchValues") != ["", "0", "peak", "standard", "adaptive"]):
        raise SystemExit("renderer-settings: gpu_clock's options and switch values, as parsed, are not Auto Off Peak Standard Adaptive")
    # (and nothing else that changes how a choice becomes its value, an offset or a default: the setting as reviewed)
    rest = {k: v for k, v in parsed.items() if k not in ("label", "help")}
    if rest != {"id": "gpu_clock", "switch": "RX_VK_GPU_CLOCK", "switchValues": ["", "0", "peak", "standard", "adaptive"],
                "type": "choice", "options": ["Auto", "Off", "Peak", "Standard", "Adaptive"], "store": "options", "restart": True,
                "presetExempt": True, "hidden": True, "abi": ["renderer"]}:
        raise SystemExit("renderer-settings: gpu_clock's keys are not the reviewed ones: " + repr(rest))
    if any(type(parsed[k]) is not bool for k in ("restart", "presetExempt", "hidden")):   # (1 == True in Python; not to the game)
        raise SystemExit("renderer-settings: gpu_clock's restart, presetExempt and hidden are booleans")
    rows = source("gpu/vk/switches.def")
    need("gpu/vk/switches.def", rows, ['SETTING(RX_VK_GPU_CLOCK, "system/renderer-settings:gpu_clock")'])

    # (the game's waits timed at the renderer's entries the host calls them through, each set once with no #if, on every
    # platform; the timing itself is vk_gpu_clock.h's, run in tests/test_gpu_clock.cpp)
    replay = source("gpu/vk/vk_replay.cpp")
    table = body(replay, "void fill_replay_table(MkwVkRenderer& t) {")
    if any(ln.lstrip().startswith("#") for ln in table.splitlines()):
        raise SystemExit("fill_replay_table: every entry set on every platform, no #if in it")
    lines = [squash(ln) for ln in table[table.index("{") + 1:].splitlines() if ln.strip()]
    for slot, fn in (("t.nvn_wait = ", "game_wait;"), ("t.nvn_skip_tail_wait = ", "game_skip_tail_wait;")):
        if squash(replay).count(squash(slot)) != 1 or squash(slot + fn) not in lines:
            raise SystemExit("fill_replay_table: " + slot + fn + " once, nothing else")
    # (and nothing before the two but entries set, a line each: no return or condition can skip them)
    upto = lines[:lines.index(squash("t.nvn_skip_tail_wait = game_skip_tail_wait;"))]
    if not all(re.fullmatch(r"t\.\w+=[\w:]+;", ln) for ln in upto):
        raise SystemExit("fill_replay_table: only entries set before t.nvn_wait and t.nvn_skip_tail_wait")
    for entry, inner in (("int game_wait(uint64_t f, uint64_t timeout_ns) {", "wait(f, timeout_ns)"),
                         ("int game_skip_tail_wait(uint64_t f, uint64_t timeout_ns) {", "skip_tail_wait(f, timeout_ns)")):
        if squash(body(replay, entry)) != squash(entry + " return gpu_clock_timed(timeout_ns, [&] { return " + inner + "; }); }"):
            raise SystemExit(entry + " is no longer its wait through gpu_clock_timed alone")


STABLE_PSTATE_DEFINE = re.compile(r"^#define\s+AMDGPU_CTX_(?:OP_(?:GET|SET)_STABLE_PSTATE|STABLE_PSTATE_\w+)\b.*$",
                                  re.MULTILINE)


def system_drm_dir(cxx):
    """The folder of the <drm/amdgpu_drm.h> the compiler finds, or None"""
    found = subprocess.run([cxx, "-std=c++20", "-x", "c++", "-M", "-"], input="#include <drm/amdgpu_drm.h>\n",
                           capture_output=True, text=True)
    if found.returncode:
        return None
    for path in found.stdout.replace("\\\n", " ").split():
        if path.endswith("/drm/amdgpu_drm.h"):
            return Path(path).parent
    return None


def old_header(drm_dir, into):
    """A copy of the system's drm headers without the stable power states, as an amdgpu_drm.h from before Linux 5.18
    (Ubuntu 22.04's linux-libc-dev 5.15) has them: the folder to put first on the include path"""
    old = into / "old-drm-headers"
    (old / "drm").mkdir(parents=True)
    for header in drm_dir.glob("*.h"):
        text = header.read_text(encoding="utf-8")
        if header.name == "amdgpu_drm.h":
            text = STABLE_PSTATE_DEFINE.sub("", text)
            if "STABLE_PSTATE_PEAK" in text or "OP_SET_STABLE_PSTATE" in text:
                raise SystemExit("test_gpu_clock.py: the stable power states were not taken out of the old header's copy")
        (old / "drm" / header.name).write_text(text, encoding="utf-8")
    return old


def build_and_run(cxx, exe, extra=()):
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", *extra,
                    str(ROOT / "tests/test_gpu_clock.cpp"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="gpu-clock-") as tmp:
        build_and_run(args.cxx, Path(tmp) / "gpu-clock")
        # (the same with an amdgpu_drm.h from before the stable power states: the check must still build there)
        drm_dir = system_drm_dir(args.cxx)
        if drm_dir is None:
            print("gpu clock: no <drm/amdgpu_drm.h> here, so no older one to make from it")
            return
        old = old_header(drm_dir, Path(tmp))
        build_and_run(args.cxx, Path(tmp) / "gpu-clock-old-header", ["-isystem", str(old)])


if __name__ == "__main__":
    main()
