"""Compile and run the GPU clock's rules (gpu/vk/gpu_clock.h; no game/GPU), and check that the renderer still uses them: the
device's render node and power level read, the state asked through an amdgpu context of its own, once the device is made, and
the Steam Deck told apart as the Quality preset Auto (this PC) tells it. The rules are built twice: with the system's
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


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


# The rule's thread as reviewed (sol rounds 1-17), comments aside: its order of read, check, change and log is what the
# rule's tests assume. A change to it changes this text in the same commit, with the rule's tests and their controls run.
ADAPT_START = r'''
void adapt_start(int fd, uint32_t id, const char* path, unsigned start) {
    gpu_clock_adapting.store(true, std::memory_order_relaxed);
    std::array<char, 96> level_path{};
    snprintf(level_path.data(), level_path.size(), "%s", path);
    try {
    std::thread([fd, id, level_path, start] {
        const auto now_ns = [] {
            return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        };
        gpu_clock::Adapt a;
        a.state = start;
        a.change(start, now_ns());
        int changes = 0;
        bool unread = false;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const gpu_clock::Adapt before = a;
            const unsigned held = a.state;
            const unsigned want = a.step(now_ns(), gpu_clock_wait_ns.load(std::memory_order_relaxed));
            if (want == held) continue;
            char level[48] = "";
            if (!read_line(level_path.data(), level, sizeof level)) {

                if (!unread)
                    logf("vk: GPU clock: adaptive: the power level could not be read; the %s state stays until it can be",
                         gpu_clock::name(held));
                unread = true;
                a.not_made(before);
                continue;
            }
            const char* ours = held == gpu_clock::PEAK ? "profile_peak" : "profile_standard";
            if (strcmp(level, ours)) {
                logf("vk: GPU clock: adaptive ends: the power level is %s, not the %s state it held (set by someone else): it "
                     "stays theirs", level, gpu_clock::name(held));
                break;
            }
            Ctx q{};
            q.in.op = kOpSetStablePstate, q.in.ctx_id = id, q.in.flags = want;
            if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {
                logf("vk: GPU clock: adaptive ends: amdgpu refused the %s power state (%s); its level stays %s, the clocks as "
                     "the driver left them", gpu_clock::name(want), strerror(errno), gpu_clock::name(held));
                break;
            }
            a.applied(now_ns());
            ++changes;
            if (want == gpu_clock::PEAK)
                logf("vk: GPU clock: adaptive: peak (the game waited for the GPU %.1f%% of its last look at the standard state; the "
                     "standard tried again in %.0f s), change %d", a.share * 100, a.hold / 1e9, changes);
            else
                logf("vk: GPU clock: adaptive: standard (tried after %.0f s at the peak), change %d", a.hold / 1e9, changes);
        }
        gpu_clock_adapting.store(false, std::memory_order_relaxed);
    }).detach();
    } catch (const std::exception& e) {
        gpu_clock_adapting.store(false, std::memory_order_relaxed);
        logf("vk: GPU clock: adaptive ends: no thread for it (%s); the standard state stays", e.what());
    }
}
'''

# The device's start as reviewed, comments aside, the same way: the facts read, the choice, the request, and the rule's
# thread last.
DEVICE_CREATED = r'''
void gpu_clock_device_created(bool drm) {
    const VkPhysicalDeviceProperties& p = dev.props;
    gpu_clock::Facts f;
    f.amd = p.vendorID == 0x1002;
    f.deck = gpu_clock::steam_deck(p.deviceName, getenv("SteamDeck"), p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    f.auto_adapt = dev.policy.gpu_clock_adapt;


    f.env = setting_word(settings_start().gpu_clock, {nullptr, "0", "peak", "standard", "adaptive"});
    if (!gpu_clock::looked_at(f)) return;
    VkPhysicalDeviceDrmPropertiesEXT node{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
    if (drm) {
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &node;
        vkGetPhysicalDeviceProperties2(dev.physical, &p2);
    }
    if (!node.hasRender) {
        logf("vk: GPU clock: the driver's own (the device's render node is not known: no VK_EXT_physical_device_drm)");
        return;
    }
    char path[96], level[48] = "";
    snprintf(path, sizeof path, "/sys/dev/char/%lld:%lld/device/power_dpm_force_performance_level", (long long)node.renderMajor,
             (long long)node.renderMinor);
    f.level = read_line(path, level, sizeof level) ? level : nullptr;
    f.render_thread = replay_render_thread_on();
    const gpu_clock::Choice c = gpu_clock::choose(f);
    if (c.pstate == gpu_clock::NONE) {
        logf("vk: GPU clock: the driver's own: %s (the power level: %s)", c.why, f.level ? level : "not read");
        return;
    }
    char node_path[48];
    snprintf(node_path, sizeof node_path, "/dev/dri/renderD%lld", (long long)node.renderMinor);
    const int fd = open(node_path, O_RDWR | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) ||
        st.st_rdev != makedev((unsigned)node.renderMajor, (unsigned)node.renderMinor)) {
        logf("vk: GPU clock: the driver's own: %s is not the device's render node (%s)", node_path, fd < 0 ? strerror(errno) : "");
        if (fd >= 0) close(fd);
        return;
    }
    Ctx a{};
    a.in.op = kOpAllocCtx;
    if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {
        logf("vk: GPU clock: the driver's own: no amdgpu context on %s (%s)", node_path, strerror(errno));
        close(fd);
        return;
    }
    const uint32_t id = a.out.alloc.ctx_id;
    a = Ctx{};
    a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = c.pstate;
    if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {
        logf("vk: GPU clock: the driver's own: amdgpu refused the %s power state (%s)", gpu_clock::name(c.pstate), strerror(errno));
        close(fd);
        return;
    }

    char now[48] = "";
    read_line(path, now, sizeof now);
    logf("vk: GPU clock: amdgpu's %s power state held while the game runs%s (%s; the power level %s -> %s). RX_VK_GPU_CLOCK=0 "
         "leaves the clocks to the driver", gpu_clock::name(c.pstate), c.adapt ? ", then the peak where the game waits for the GPU" : "",
         c.why, f.level ? level : "not read", now[0] ? now : "not read");
    if (c.adapt) adapt_start(fd, id, path, c.pstate);
}
'''


def code_only(text):
    """Text without its // comments, its spaces as one."""
    return " ".join(re.sub(r"//[^\n]*", "", text).split())


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    create = body(main, "bool create_device() {")
    call = "gpu_clock_device_created(has_extension(exts, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME));"
    need("create_device", create, [call])
    if not create.index("vkCreateDevice(") < create.index(call):
        raise SystemExit("create_device: the GPU clock is asked for before the device is made")
    # (the Deck as auto_profile tells it: the same names, the same flag)
    profile = body(main, "void auto_profile() {")
    need("auto_profile", profile, ['"Custom GPU 0405"', '"Custom GPU 0932"', 'getenv("SteamDeck")'])
    rules = (ROOT / "gpu/vk/gpu_clock.h").read_text(encoding="utf-8")
    need("gpu_clock.h", rules, ['"Custom GPU 0405"', '"Custom GPU 0932"'])

    clock = (ROOT / "gpu/vk/vk_gpu_clock.cpp").read_text(encoding="utf-8")
    held = body(clock, "void gpu_clock_device_created(bool drm) {")
    need("vk_gpu_clock.cpp", clock, ["static_assert(sizeof(Ctx) == 16", "kOpAllocCtx = 1;", "kOpSetStablePstate = 6;",
                                     "_IOWR('d', 0x40 + 0x02, Ctx)", "O_RDWR | O_CLOEXEC"])
    need("gpu_clock_device_created", held, ["VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT", "power_dpm_force_performance_level",
                                            'settings_start().gpu_clock', 'getenv("SteamDeck")', "makedev("])
    # (the request's fields in the kernel's order, which tests/test_gpu_clock.cpp checks against <drm/amdgpu_drm.h>)
    if "struct CtxIn { uint32_t op, flags, ctx_id; int32_t priority; };" not in " ".join(clock.split()):
        raise SystemExit("vk_gpu_clock.cpp: CtxIn is no longer op, flags, ctx_id, priority, the kernel's order")
    # (the state chosen, asked for on the context just made)
    need("gpu_clock_device_created", held, ["a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = c.pstate;"])
    # (the level read before the choice: a level someone chose stays theirs)
    if not held.index("f.level = read_line(") < held.index("gpu_clock::choose(f)"):
        raise SystemExit("gpu_clock_device_created: the power level must be read before the choice")
    # (held: after the state is set, nothing closes the file; the driver puts the level back at the process's end)
    after = held[held.index("a.in.op = kOpSetStablePstate"):]
    after = after[after.index("!= 0) {"):]
    after = after[after.index("}") + 1:]
    if "close(fd)" in after:
        raise SystemExit("gpu_clock_device_created: the render node's file must stay open once the state is held")
    # (on by default on the Steam Deck only: elsewhere nothing is opened or read unless RX_VK_GPU_CLOCK asks for it)
    if not held.index("gpu_clock::looked_at(f)") < held.index("vkGetPhysicalDeviceProperties2("):
        raise SystemExit("gpu_clock_device_created: off the Deck and unset, it must return before anything is asked or read")
    if not held.index("f.auto_adapt = dev.policy.gpu_clock_adapt;") < held.index("gpu_clock::looked_at(f)"):
        raise SystemExit("gpu_clock_device_created: the device policy's Auto (gpu_clock_adapt) must be read before the default is chosen")
    need("gpu_clock_device_created", held, ["VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU"])
    need("auto_profile", profile, ["hw.integrated"])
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
    need("gpu_clock_device_created", held, ['{nullptr, "0", "peak", "standard", "adaptive"}', "if (c.adapt) adapt_start(fd, id, path, c.pstate);"])
    # (RX_VK_GPU_CLOCK=adaptive: the changes on the rule's own thread, 5-11 ms each, never on a thread of the game; the
    # level read before each, so that a level someone set meanwhile stays theirs)
    if code_only(held) != code_only(DEVICE_CREATED):
        mine, theirs = code_only(held), code_only(DEVICE_CREATED)
        at = next((k for k, (x, y) in enumerate(zip(mine, theirs)) if x != y), min(len(mine), len(theirs)))
        raise SystemExit("gpu_clock_device_created is not the reviewed start (DEVICE_CREATED), from: " + mine[max(0, at - 60):at + 60])
    adapt = body(clock, "void adapt_start(")
    if code_only(adapt) != code_only(ADAPT_START):
        mine, theirs = code_only(adapt), code_only(ADAPT_START)
        at = next((k for k, (x, y) in enumerate(zip(mine, theirs)) if x != y), min(len(mine), len(theirs)))
        raise SystemExit("adapt_start is not the reviewed thread (ADAPT_START), from: " + mine[max(0, at - 60):at + 60])
    # (the waits added in one atomic step, from whichever threads wait at once: a load and a store could lose one)
    header = (ROOT / "gpu/vk/vk_gpu_clock.h").read_text(encoding="utf-8")
    need("vk_gpu_clock.h", header, ["inline void gpu_clock_waited(int64_t ns) { gpu_clock_wait_ns.fetch_add(ns, std::memory_order_relaxed); }"])
    # (the game's waits timed only while adapting: off until adapt_start, so GPU clock Off, Windows and the rest pay nothing)
    need("vk_gpu_clock.cpp", clock, ["std::atomic<bool> gpu_clock_adapting{false};"])
    # (the rule's thread started last, once the state is held: after the start's request, outside its refusal)
    if held.count("adapt_start(") != 1 or not code_only(held).endswith("if (c.adapt) adapt_start(fd, id, path, c.pstate); }"):
        raise SystemExit("gpu_clock_device_created: adaptive's thread is started last, once the start's state is held")
    # (its path as long as the one it is given)
    need("gpu_clock_device_created", held, ['char path[96], level[48] = "";'])
    need("adapt_start", adapt, ["std::thread(", ".detach();", "a.step(now_ns(), gpu_clock_wait_ns.load(", "kOpSetStablePstate",
                                "gpu_clock_adapting.store(false"])
    if not adapt.index("std::thread(") < adapt.index("ioctl(fd, kIoctlAmdgpuCtx"):
        raise SystemExit("adapt_start: the state is changed on the rule's thread")
    if not adapt.index("read_line(level_path.data()") < adapt.index("ioctl(fd, kIoctlAmdgpuCtx"):
        raise SystemExit("adapt_start: the power level must be read before each change")
    # (and the change made only while it is the level held: profile_peak at the peak, profile_standard at the standard)
    need("adapt_start", adapt, ['const char* ours = held == gpu_clock::PEAK ? "profile_peak" : "profile_standard";'])
    # (a level that is not the one held: the end, nothing changed; a level not read now: no change, the state held kept)
    someone = " ".join(body(adapt, "if (strcmp(level, ours)) {").split())
    if someone.count("if (") != 1 or not someone.endswith("break; }"):
        raise SystemExit("adapt_start: a level someone set ends the adapting, whatever came before")
    unread = body(adapt, "if (!read_line(level_path.data(), level, sizeof level)) {")
    need("adapt_start: the level not read", unread, ["a.not_made(before);", "continue;"])
    if not " ".join(unread.split()).endswith("unread = true; a.not_made(before); continue; }") or adapt.count("a.not_made(") != 1:
        raise SystemExit("adapt_start: a change not made is put back before the next tick, every time the level is not read")
    need("adapt_start", adapt, ["const gpu_clock::Adapt before = a;", "a.applied(now_ns());", "q.in.flags = want;"])
    # (in order: the waits timed from the start; the state asked for set before the ioctl; applied after it, within the loop)
    need("adapt_start", adapt, ["gpu_clock_adapting.store(true, std::memory_order_relaxed);"])
    if not adapt.index("gpu_clock_adapting.store(true, std::memory_order_relaxed);") < adapt.index("std::thread("):
        raise SystemExit("adapt_start: the waits must be timed from its start")
    need("gpu_clock_device_created", held, ["f.render_thread = replay_render_thread_on();"])
    if not held.index("f.render_thread = replay_render_thread_on();") < held.index("gpu_clock::choose(f)"):
        raise SystemExit("gpu_clock_device_created: the render thread must be known before the choice")
    loop = body(adapt, "for (;;) {")
    # (the context the start's request made, on the file it was made on: amdgpu knows a context by both)
    need("adapt_start's loop", loop, ["q.in.op = kOpSetStablePstate, q.in.ctx_id = id, q.in.flags = want;",
                                      "if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {"])
    need("gpu_clock_device_created", held, ["if (c.adapt) adapt_start(fd, id, path, c.pstate);"])
    if adapt.count("std::thread([fd, id, level_path, start] {") != 1:
        raise SystemExit("adapt_start: its thread takes the start's file and context as they are")
    # (a tick every half second, as the rule's numbers are counted: Adapt's looks, settle and 6 s try are in its ticks)
    if not " ".join(loop.split()).startswith("for (;;) { std::this_thread::sleep_for(std::chrono::milliseconds(500));"):
        raise SystemExit("adapt_start: the rule's tick is half a second, at the top of its loop")
    # (the rule's state kept from before the tick's step, for a change not made; nothing asked of the driver for no change)
    need("adapt_start's loop", loop, ["const gpu_clock::Adapt before = a;", "const unsigned want = a.step(", "if (want == held) continue;"])
    if not (loop.index("const gpu_clock::Adapt before = a;") < loop.index("const unsigned held = a.state;") < loop.index("const unsigned want = a.step(")
            < loop.index("if (want == held) continue;") < loop.index("read_line(level_path.data()")):
        raise SystemExit("adapt_start: the state before the step kept, and no change no ioctl")
    # (a level someone set: seen before the ioctl, never after it; applied after every change made, whichever)
    if not loop.index("if (strcmp(level, ours)) {") < loop.index("if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {"):
        raise SystemExit("adapt_start: a level someone set must be seen before the change")
    refused_here = body(loop, "if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {")
    after_refused = loop[loop.index(refused_here) + len(refused_here):loop.index("a.applied(now_ns());")]
    if after_refused.strip() or "\n            a.applied(now_ns());" not in loop:
        raise SystemExit("adapt_start: applied right after the ioctl's refused branch, for every change made")
    need("adapt_start's loop", loop, ["q.in.flags = want;", "if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {", "a.applied(now_ns());"])
    if not loop.index("q.in.flags = want;") < loop.index("if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {") < loop.index("a.applied(now_ns());"):
        raise SystemExit("adapt_start: the state asked for set before the ioctl, applied after it, within the loop")
    # (applied on the way of a change made: after the refused ioctl's branch, not in it)
    refused = body(adapt, "if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {")
    need("adapt_start: a change refused ends the adapting", refused, ["break;"])
    if "applied(" in refused or not adapt.index(refused) + len(refused) < adapt.index("a.applied(now_ns());"):
        raise SystemExit("adapt_start: the hold is timed from the change made, after the ioctl that made it")
    # (the waits timed no longer once adapting ends: at the thread's end, and with no thread)
    need("adapt_start: its thread's end", adapt, ["        gpu_clock_adapting.store(false, std::memory_order_relaxed);\n    }).detach();"])
    need("adapt_start: no thread", body(adapt, "} catch (const std::exception& e) {"),
         ["gpu_clock_adapting.store(false, std::memory_order_relaxed);"])
    if "ioctl(" in unread:
        raise SystemExit("adapt_start: no change while the level is not read")
    # (the game's waits counted at the renderer's entries the host calls them through, and only while adapting)
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    table = body(replay, "void fill_replay_table(MkwVkRenderer& t) {")
    need("fill_replay_table", table, ["t.nvn_wait = game_wait;", "t.nvn_skip_tail_wait = game_skip_tail_wait;"])
    for entry, inner in (("int game_wait(uint64_t f, uint64_t timeout_ns) {", "wait(f, timeout_ns)"),
                         ("int game_skip_tail_wait(uint64_t f, uint64_t timeout_ns) {", "skip_tail_wait(f, timeout_ns)")):
        timed = body(replay, entry)
        need(entry, timed, ["if (!timeout_ns || !gpu_clock_adapting.load(std::memory_order_relaxed)) return " + inner + ";",
                            "const int r = " + inner + ";", "    return r;\n}", "const int64_t t0 = gf_now();"])
        if not timed.index("const int64_t t0 = gf_now();") < timed.index("const int r = " + inner + ";") < timed.index("gf_now() - t0"):
            raise SystemExit(entry + ": the wait is timed from before it to after it")
    # (the whole of each: nvnSyncWait's wait counted whole; the frame limiter's as the host's wait_note counts it, only an
    # answer, >= 0)
    for entry, inner, counted in (("int game_wait(uint64_t f, uint64_t timeout_ns) {", "wait(f, timeout_ns)",
                                   "gpu_clock_waited(gf_now() - t0);"),
                                  ("int game_skip_tail_wait(uint64_t f, uint64_t timeout_ns) {", "skip_tail_wait(f, timeout_ns)",
                                   "if (r >= 0) gpu_clock_waited(gf_now() - t0);")):
        whole = (entry + " if (!timeout_ns || !gpu_clock_adapting.load(std::memory_order_relaxed)) return " + inner + "; "
                 "const int64_t t0 = gf_now(); const int r = " + inner + "; " + counted + " return r; }")
        if " ".join(body(replay, entry).split()) != whole:
            raise SystemExit(entry + " is no longer: " + whole)
    need("adapt_start", adapt, ["} catch (const std::exception& e) {"])
    # (the game's two waits through the timed wrappers, each set once, on every platform: the host calls them directly)
    table = body(replay, "void fill_replay_table(MkwVkRenderer& t) {")
    if any(ln.lstrip().startswith("#") for ln in table.splitlines()):
        raise SystemExit("fill_replay_table: every entry set on every platform, no #if in it")
    # (and nothing before the two but entries set: no return or condition can skip them)
    upto = table[table.index("{") + 1:table.index("\n    t.nvn_skip_tail_wait = game_skip_tail_wait;")].splitlines()[1:]
    if not all(re.fullmatch(r"    t\.\w+ = [\w:]+;", ln) for ln in upto):
        raise SystemExit("fill_replay_table: only entries set before t.nvn_wait and t.nvn_skip_tail_wait")
    for slot, fn in (("t.nvn_wait = ", "game_wait;"), ("t.nvn_skip_tail_wait = ", "game_skip_tail_wait;")):
        if replay.count(slot) != 1 or "\n    " + slot + fn + "\n" not in body(replay, "void fill_replay_table(MkwVkRenderer& t) {"):
            raise SystemExit("fill_replay_table: " + slot + fn + " once, nothing else")
    rows = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need("gpu/vk/switches.def", rows, ['SETTING(RX_VK_GPU_CLOCK, "system/renderer-settings:gpu_clock")'])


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
