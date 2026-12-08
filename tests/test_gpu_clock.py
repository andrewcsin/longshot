"""Compile and run the GPU clock's rules and its thread's ticks (gpu/vk/gpu_clock.h choose, Adapt, Worker, no_worker, with a
made-up device; no game/GPU), and check the renderer's wiring to them: the device policy's Auto read, the device's render
node and power level read, the state asked through an amdgpu context of its own once the device is made, the rule's thread
started last, and the game's waits timed at the renderer's entries. The rules are built twice: with the system's
<drm/amdgpu_drm.h>, and with a copy of it that has no stable power states, as before Linux 5.18.

python -I -B tests/test_gpu_clock.py [--cxx g++]
"""
import argparse
import re
from collections import Counter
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
            while end > 0 and text[:end].rstrip(" \t\r\f\v").endswith("\\"):   # (a line splice, spaces after its backslash
                # as compilers take them: the comment goes on)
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


def flat(text):
    """Code as squash gives it, a block of one statement read as that statement (`{return false;}` as `return false;`)"""
    code, done = squash(text), None
    while code != done:
        done, code = code, re.sub(r"\{((?:[^{};\"']|" + LITERAL.pattern + r")*;)\}", r"\1", code)
    return code


def need(where, text, needles):
    """Each needle in text: as written, or as code (flat; a needle that is part of a literal is matched as written)"""
    for needle in needles:
        if needle not in text and flat(needle) not in flat(text):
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


def then_only(where, text, cond, stmt):
    """cond in text, its statement stmt alone, with or without braces"""
    flat, c = squash(text), squash(cond)
    at = flat.find(c)
    rest = flat[at + len(c):] if at >= 0 else ""
    if at < 0 or not (rest.startswith(squash(stmt)) or rest.startswith("{" + squash(stmt) + "}")):
        raise SystemExit(where + ": no longer " + cond + " " + stmt + " alone")


def log_then(where, text, cond, stmt):
    """cond in text, its block log lines and then stmt, nothing else (no other statement, no condition inside it)"""
    block = body(text, cond + " {")
    code = block[block.index("{"):]
    if not (squash(code).startswith("{logf(") and squash(drop_log_lines(LITERAL.sub('""', code))) == "{" + squash(stmt) + "}"):
        raise SystemExit(where + ": " + cond + " no longer a log line and " + stmt + ", alone: " + block)


def drop_log_lines(code):
    """Code without its logf(...) statements (literals already blank)"""
    out, i = [], 0
    while m := re.search(r"\blogf\s*\(", code[i:]):
        out.append(code[i:i + m.start()])
        j, depth = i + m.end(), 1
        while depth:
            depth += (code[j] == "(") - (code[j] == ")")
            j += 1
        i = code.index(";", j) + 1
    return "".join(out) + code[i:]


def shape(text):
    """A unit's shape as its effects read: its statements but log lines and named conditions (`const bool x = ...;`), its
    assignments, and its words and operators of control, counted (comments out, literals blank)"""
    code = drop_log_lines(LITERAL.sub('""', text))
    conds = re.findall(r"\bconst\s+bool\b[^;]*;", code)
    one = r"(?<![=!<>+\-*/%&|^])=(?!=)"   # (an assignment: not ==, !=, <=, >= nor a compound one)
    # (a named condition's own `name =`s aside; an assignment inside its value counts as any other)
    named = 0
    for c in conds:   # (its declarators: `bool name =` and `, name =` outside any parentheses or braces)
        depth, top = 0, []
        for ch in c:
            depth += (ch in "([{") - (ch in ")]}")
            top.append(ch if depth == 0 or ch in "([{" and depth == 1 else " ")
        named += len(re.findall(r"(?:\bbool\s+|,\s*)\w+\s*=(?!=)", "".join(top)))
    words = re.findall(r"\b(?:if|else|switch|case|default|for|while|do|goto|return|and|or|not|not_eq|bitand|bitor|xor|and_eq|"
                       r"or_eq|xor_eq|try|catch|throw|break|continue|close|true|false|nullptr)\b", code)
    ops = re.findall(r"&&|\|\||\|=|&=|\^=|\+=|-=|\*=|/=|<<=|>>=|\+\+|--|==|!=|<=|>=|!|\?", code)
    return (code.count(";") - sum(c.count(";") for c in conds), len(re.findall(one, code)) - named,
            dict(sorted(Counter(words).items())), dict(sorted(Counter(ops).items())))


def in_order(where, text, *needles):
    """Each needle in text, each after the one before it"""
    need(where, text, needles)
    at, code = 0, flat(text)
    for n in needles:
        at = code.find(flat(n), at)
        if at < 0:
            raise SystemExit(where + ": not in this order: " + " < ".join(needles) + " (from: " + n + ")")
        at += len(flat(n))


def check_source():
    """The wiring only: what the rules decide, and what the rule's thread does with what the device answers, are run in
    tests/test_gpu_clock.cpp (gpu_clock.h choose, Adapt, start, Worker, no_worker, with a made-up device)"""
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
    # (the waits' clock, whole: ns from the process's start; the rule's thread settles, spans and compares in ns, so a
    # clock in any other unit stretches or shrinks each of its times by as much)
    need("vk_gpu_clock.h", source("gpu/vk/vk_gpu_clock.h"), [
        "inline const std::chrono::steady_clock::time_point gpu_clock_origin = std::chrono::steady_clock::now();",
        "inline int64_t gpu_clock_now() { const auto since = std::chrono::steady_clock::now() - gpu_clock_origin;"
        " return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(since).count(); }"])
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
                                     "const unsigned long kIoctlAmdgpuCtx = _IOWR('d', 0x40 + 0x02, Ctx);", "O_RDWR | O_CLOEXEC",
                                     "std::atomic<bool> gpu_clock_adapting{false};"])
    # (the request's fields in the kernel's order, which tests/test_gpu_clock.cpp checks against <drm/amdgpu_drm.h>)
    if squash("struct CtxIn { uint32_t op, flags, ctx_id; int32_t priority; };") not in squash(clock):
        raise SystemExit("vk_gpu_clock.cpp: CtxIn is no longer op, flags, ctx_id, priority, the kernel's order")
    if squash("struct { uint32_t ctx_id, pad; } alloc;") not in squash(clock):   # (the context's number first, as the kernel's)
        raise SystemExit("vk_gpu_clock.cpp: CtxOut's alloc is no longer ctx_id, pad, the kernel's order")
    # (the level's file read as it is: read-only, the caller's room, closed; a line's end cut)
    in_order("read_line", body(clock, "bool read_line(const char* path, char* out, size_t n) {"),
             'FILE* f = fopen(path, "r");', "if (!f) return false;", "const bool ok = fgets(out, (int)n, f) != nullptr;",
             "fclose(f);", 'if (ok) out[strcspn(out, "\\r\\n")] = 0;', "return ok;")
    # (the files closed where it is said, nowhere else: the node's file once where it is not the node, and DrmStart::close
    # for the start's refusals; the file the thread asks on stays open with the process)
    closes = re.findall(r"(?<![\w.>])(?:::)?close\s*\(", clock)
    if len(closes) != 3 or len(re.findall(r"\bfclose\s*\(", clock)) != 1:
        raise SystemExit("vk_gpu_clock.cpp: a file closed other than in DrmStart::open's refusal, DrmStart::close and read_line")

    # (the start: gpu_clock::start, which tests/test_gpu_clock.cpp runs with a made-up device, decides and orders what is
    # asked of the device. What no made-up device can check is checked here, call by call with its arguments: the device's
    # facts handed to it, and the system's calls DrmStart, adapt_start and DrmIo make; their logic is the made-up device's
    # to test, or a reviewer's. f.auto_adapt's line is tests/test_device_policy.py's, with the policy's other sites)
    created = body(clock, "void gpu_clock_device_created(bool drm) {")
    need("gpu_clock_device_created", created, [
        "const VkPhysicalDeviceProperties& p = dev.props;", "f.amd = p.vendorID == 0x1002;",
        'f.deck = gpu_clock::steam_deck(p.deviceName, getenv("SteamDeck"), p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);',
        'f.env = setting_word(settings_start().gpu_clock, {nullptr, "0", "peak", "standard", "adaptive"});'])
    # (every fact set before the start is given them, the setting among them: unset, Auto's rule)
    start_at = squash(created).find(squash("gpu_clock::start(io, f);"))
    for fact in ("f.amd =", "f.deck =", "f.auto_adapt =", "f.env =", "DrmStart io{drm};"):
        if not 0 <= squash(created).find(squash(fact)) < start_at:
            raise SystemExit("gpu_clock_device_created: " + fact + " not before gpu_clock::start(io, f);")
    # (DrmStart: the render node from VK_EXT_physical_device_drm and both paths made from it, the level read, the node's file
    # opened and checked to be that node, amdgpu's context made and the state asked on it, the file closed)
    drm = body(clock, "struct DrmStart {")
    need("DrmStart", drm, ["VkPhysicalDeviceDrmPropertiesEXT props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};",
                           "char path[kLevelPath]", "node_path[kNodePath]"])
    in_order("DrmStart::node", body(drm, "bool node() {"), "if (drm) {",
             "VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};", "p2.pNext = &props;",
             "vkGetPhysicalDeviceProperties2(dev.physical, &p2);", "if (!props.hasRender)",
             'snprintf(path, sizeof path, "/sys/dev/char/%lld:%lld/device/power_dpm_force_performance_level", '
             "(long long)props.renderMajor, (long long)props.renderMinor);",
             'snprintf(node_path, sizeof node_path, "/dev/dri/renderD%lld", (long long)props.renderMinor);', "return true;")
    need("DrmStart::level", body(drm, "bool level(char* out, size_t n) const {"), ["return read_line(path, out, n);"])
    need("DrmStart::render_thread", body(drm, "static bool render_thread() {"), ["return replay_render_thread_on();"])
    # (each call's result read as written, however the checks are put together: a file not opened, not stated, not a
    # character device, or another device's is not the node; closed if opened; -1 then, the file otherwise)
    opened = body(drm, "int open() const {")
    in_order("DrmStart::open", opened, "const int fd = ::open(node_path, O_RDWR | O_CLOEXEC);", "fd < 0", "fstat(fd, &st) != 0",
             "!S_ISCHR(st.st_mode)", "st.st_rdev != makedev((unsigned)props.renderMajor, (unsigned)props.renderMinor)",
             "fd >= 0", "::close(fd);", "return -1;", "return fd;")
    if squash(opened).count("close(") != 1:   # (the node's file closed only where it is not the node: the start asks on it)
        raise SystemExit("DrmStart::open: closes the file other than when it is not the node")
    # (and the close and the -1 under the first if, the node's check: not under another condition after it)
    need("DrmStart::open's check", body(opened, "if ("), ["if (fd >= 0) ::close(fd);", "return -1;"])
    if re.search(r"&&|\band\b", LITERAL.sub('""', opened)):   # (any one of the four makes it not the node: none joined to another)
        raise SystemExit("DrmStart::open: a check of the node joined to another by &&")
    # (each request's answer heeded: a refusal answers false, before the answer that it was made)
    context = body(drm, "bool context(int fd, uint32_t& id) const {")
    in_order("DrmStart::context", context, "Ctx a{};", "a.in.op = kOpAllocCtx;",
             "if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0)", "return false;", "id = a.out.alloc.ctx_id;", "return true;")
    state = body(drm, "static bool state(int fd, uint32_t id, unsigned pstate) {")
    in_order("DrmStart::state", state, "Ctx a{};", "a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = pstate;",
             "if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0)", "return false;", "return true;")
    for where, code in (("DrmStart::context", context), ("DrmStart::state", state)):
        if "close(" in squash(code):   # (a refusal answers false and the start closes the file, once)
            raise SystemExit(where + ": closes the file the start goes on asking on")
        log_then(where, code, "if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0)", "return false;")   # (whatever the errno)
    log_then("DrmStart::node", body(drm, "bool node() {"), "if (!props.hasRender)", "return false;")
    # (the level read again after the start's request, from the level's path: the log says what the driver took)
    in_order("DrmStart::held", body(drm, "void held(const gpu_clock::Choice& c, const char* level) const {"),
             "read_line(path, now, sizeof now);", "logf(", 'level ? level : "not read", now[0] ? now : "not read");')
    need("DrmStart::close", body(drm, "static void close(int fd) {"), ["::close(fd);"])
    need("DrmStart::adapt", body(drm, "void adapt(int fd, uint32_t id, unsigned pstate) const {"),
         ["adapt_start(fd, id, path, pstate);"])
    # (the rule's thread: gpu_clock::Worker ticked every half second until it ends, the waits timed from before it starts
    # until it ends; the level's path handed to the thread's Io by value (an empty one would read no level, ever); no
    # thread: gpu_clock::no_worker, the waits no longer timed)
    adapt = body(clock, "void adapt_start(int fd, uint32_t id, const char* path, unsigned start) {")
    if "close(" in squash(adapt):   # (the file and the context stay open for the thread: closed, the clock goes back)
        raise SystemExit("adapt_start: closes the file the thread asks on")
    in_order("adapt_start", adapt,
             "gpu_clock_adapting.store(true, std::memory_order_relaxed);", "DrmIo io{fd, id, {}};",
             'snprintf(io.path.data(), io.path.size(), "%s", path);', "std::thread([io, start]() mutable {",
             "gpu_clock::Worker<DrmIo> w(io, start);",
             "do std::this_thread::sleep_for(std::chrono::milliseconds(500)); while (w.tick());", "gpu_clock_adapting.store(false, std::memory_order_relaxed);", "}).detach();",
             "} catch (const std::exception& e) {",   # (std::system_error among them: no thread, the peak)
             "gpu_clock_adapting.store(false, std::memory_order_relaxed);", "gpu_clock::no_worker(io, start)")
    # (the paths' room, for any render node's numbers: a level's path cut short in the thread's copy reads no level, ever)
    need("vk_gpu_clock.cpp", clock, ["constexpr size_t kLevelPath = 96, kNodePath = 48;",
                                     'static_assert(kLevelPath >= sizeof "/sys/dev/char/4294967295:4294967295/device/'
                                     'power_dpm_force_performance_level" && kNodePath >= sizeof "/dev/dri/renderD4294967295",'])
    # (DrmIo, the thread's: its clock and the waits' total in ns, 64 bits; the level read from its own copy of the path; the
    # state asked on the file and context start left open, its errno kept)
    io = body(clock, "struct DrmIo {")
    need("DrmIo", io, ["int fd;", "uint32_t id;", "Ctx q{};", "std::array<char, kLevelPath> path;", "static int64_t now() { return gpu_clock_now(); }",
                       "static int64_t waited() { return gpu_clock_waits.total.load(std::memory_order_relaxed); }",
                       "return read_line(path.data(), out, n);"])
    asks = body(io, "bool set(unsigned state) {")
    in_order("DrmIo::set", asks, "q.in.op = kOpSetStablePstate, q.in.ctx_id = id, q.in.flags = state;",
             "if (ioctl(fd, kIoctlAmdgpuCtx, &q) == 0)", "return true;", "err = errno;", "return false;")
    then_only("DrmIo::set", asks, "if (ioctl(fd, kIoctlAmdgpuCtx, &q) == 0)", "return true;")   # (made: true, whatever errno says)
    # (the descriptor as the ioctl's argument alone: start's, 0 among them, is valid; nothing in set() decides on it)
    if len(re.findall(r"\bfd\b", asks)) != 1:
        raise SystemExit("DrmIo::set: the descriptor used other than as the ioctl's: " + asks)
    # (and nothing more in the units that talk to the system than the calls checked above, each as reviewed: their shape,
    # the statements, assignments and words of control they have. A statement, a guard, a close or an assignment added to
    # one changes it; reformatting, braces, comments, a log line or a condition given a name does not. A reviewed change
    # of these units updates its numbers here)
    for marker, want in (
            ("bool read_line(const char* path, char* out, size_t n) {",
             (5, 2, {"false": 1, "if": 2, "nullptr": 1, "return": 2}, {"!": 1, "!=": 1})),
            ("struct DrmIo {", (12, 5, {"else": 1, "false": 1, "if": 2, "return": 5, "true": 1}, {"==": 2})),
            ("void adapt_start(int fd, uint32_t id, const char* path, unsigned start) {",
             (13, 0, {"break": 4, "case": 4, "catch": 1, "do": 1, "false": 2, "switch": 1, "true": 1, "try": 1, "while": 1}, {})),
            ("struct DrmStart {", (30, 10, {"close": 3, "false": 3, "if": 6, "return": 10, "true": 3},
                                   {"!": 2, "!=": 4, ">=": 1, "||": 3})),
            ("void gpu_clock_device_created(bool drm) {", (8, 5, {"nullptr": 1}, {"==": 2}))):
        got = shape(body(clock, marker))
        if got != want:
            raise SystemExit(f"vk_gpu_clock.cpp: {marker} has another shape than reviewed (statements, assignments, words, "
                             f"operators): {got}, not {want}")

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
