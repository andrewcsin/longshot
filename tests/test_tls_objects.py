"""vk_draw.cpp's namespace-scope thread_locals need no constructor or destructor: those are TLS_OBJECTs. And the translator's
files keep no per-stream state in a thread_local (--translator).

A TLS_OBJECT is a slot of the context the calling thread works in (gpu/vk/vk_direct_ctx.h): its own, made on first use and
deleted when the thread ends, or the one it bound; tests/test_direct_ctx.py checks those. With llvm-mingw every use of a
thread_local whose type has a constructor or destructor calls the file's TLS init function (~2.4% of the replay thread before
the file's per-thread objects went behind TLS_OBJECT pointers, now context slots). This fails when a namespace-scope
thread_local's type is a standard container or holds one (directly or through a struct of this file), so a new one goes
through TLS_OBJECT instead. Function-local static thread_locals are guarded at their own use, not by the file's init
function, and are not checked.

--translator FILE...: the state of the stream being translated lives in the context (a TLS_OBJECT, or the file's context
block) or the stream block (STREAM_OBJECT), so a thread may translate for another context than its own. Every thread_local
of those files, at any scope, fails unless KEEP names it: the ones the M1 state audit keeps per thread (T: per-call scratch,
a flag scoped to one call, a per-thread mode, statistic or memo; and the thread_locals of its other classes, which later
tasks handle). With no option, both checks run: vk_draw.cpp's, and --translator over every file KEEP lists.

python -I -B tests/test_tls_objects.py [--source gpu/vk/vk_draw.cpp] [--translator FILE...]
"""
import argparse
from collections import Counter
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
# (a member of one of these types gives a struct a destructor)
HEAVY = re.compile(r"std::(vector|unordered_map|map|unordered_set|set|string|deque|list|unique_ptr|shared_ptr|function|array)\b")
DECL = re.compile(r"^(?:static\s+)?thread_local\s+(?:const\s+)?([\w:<>,\s*]+?)\s*\b(\w+)\s*(?:\[[^\]]*\]\s*)*(?:=|;|\{)")
# (comments, string and character literals: blanked before the translator's thread_locals are looked for)
NOT_CODE = re.compile(r"//[^\n]*|/\*.*?\*/|(?<!\w)R\"([^(\s]*)\(.*?\)\1\"|\"(?:\\.|[^\"\\\n])*\"|(?<!\w)'(?:\\.|[^'\\\n])*'", re.S)

# The thread_locals each translator file keeps, by name, once for each declaration (the M1 state audit's classes)
KEEP = {
    "gpu/vk/vk_draw.cpp": [
        # T: scoped to one pipeline build or cache call on this thread
        "pcache_save_outcome", "pcache_fetch_depth", "ask_start_first", "fault_jmp", "fault_armed", "driver_cache_only",
        "quick_build", "gate_busy", "slow_full_build", "driver_ask_cache", "journal_module_program", "pcache_save_between",
        # T: the quick-pipeline frame budget, one per recording thread (quick_pipe.h)
        "budget", "budget_frame", "budget_left", "wait_budget",
        # T: per-thread memos keyed on every input (sampler_for, sampler_make, depth_compare_features)
        "table", "seen", "mine", "mine_gen", "mine_frame", "cache",
        # T: per-thread modes read once from their switch, and per-thread statistics summed where logged
        "ubo_ssbo_fast_mode", "draw_overhead_lean_mode", "tex_desc_memo_mode", "desc_span_fast_mode", "tex_desc_exact_stale",
        "g_cmd_fast", "last_view_format", "tl_gp_log_div", "draw_lean_stats", "ubo_ssbo_fast_checks", "ubo_ssbo_fast_hits",
        "ubo_ssbo_fast_misses", "ubo_ssbo_fast_ub_bypasses", "ubo_ssbo_fast_mismatches", "tex_desc_checks", "tex_desc_hits",
        "tex_desc_misses", "tex_desc_mismatches",
        # T: per-call scratch, and flags scoped to one draw call
        "now", "tmp", "table", "changed", "changed", "b", "sb", "regions", "regions", "copies", "copies", "scratch",
        "mesh_fallback_forced", "rt_capture_only",
        # K-stat (Task 3g): ub_snap_count's counters
        "asked", "given", "saved",
        # N (Task 4): reactive_scene_draw's runs
        "seen", "run",
        # R: outside the per-op translator in M1 (RT, the upscalers, the preparation's warm and notes)
        "rt_xfb_vertex", "again", "stub_picture", "stub_input", "warm_credited", "warm_seen", "off", "in", "note", "off",
    ],
}


def struct_bodies(text):
    """struct name -> its body, for the structs defined at the start of a line"""
    out = {}
    for m in re.finditer(r"(?m)^struct (\w+)\s*\{", text):
        i, depth = m.end(), 1
        while depth and i < len(text):
            depth += (text[i] == "{") - (text[i] == "}")
            i += 1
        out[m.group(1)] = text[m.end():i]
    return out


def heavy_structs(bodies):
    """the structs that hold a heavy member, directly or through another such struct"""
    heavy = {name for name, body in bodies.items() if HEAVY.search(body)}
    while True:
        more = {name for name, body in bodies.items() if name not in heavy and any(re.search(r"\b%s\b" % h, body) for h in heavy)}
        if not more:
            return heavy
        heavy |= more


def split_top(text):
    """text split at its commas outside brackets"""
    parts, depth, start = [], 0, 0
    for i, ch in enumerate(text):
        depth += (ch in "([{<") - (ch in ")]}>")
        if ch == "," and depth == 0:
            parts.append(text[start:i])
            start = i + 1
    return parts + [text[start:]]


def thread_locals(text):
    """(line, name) of every variable a thread_local declaration of text declares, at any scope"""
    code = NOT_CODE.sub(lambda m: re.sub(r"[^\n]", " ", m.group()), text)
    out = []
    for m in re.finditer(r"\bthread_local\b", code):
        i, depth = m.end(), 0
        while i < len(code) and (depth or code[i] != ";"):
            depth += (code[i] in "({[") - (code[i] in ")}]")
            i += 1
        line = code.count("\n", 0, m.start()) + 1
        for part in split_top(re.sub(r"\balignas\s*\([^)]*\)", "", code[m.end():i])):
            depth, end = 0, len(part)
            for j, ch in enumerate(part):   # (the declarator ends at its initializer)
                if depth == 0 and ch in "={(":
                    end = j
                    break
                depth += (ch == "<") - (ch == ">")
            name = re.search(r"(\w+)\s*(?:\[[^\]]*\]\s*)*$", part[:end])
            if name:
                out.append((line, name.group(1)))
    return out


def translator_check(files):
    """file:line:name of each thread_local of files that KEEP does not name, one more than KEEP names it"""
    bad = []
    for rel in files:
        rel = Path(rel).as_posix()
        left = Counter(KEEP.get(rel, []))
        for line, name in thread_locals((ROOT / rel).read_text(encoding="utf-8")):
            if left[name]:
                left[name] -= 1
            else:
                bad.append("%s:%d:%s" % (rel, line, name))
    return bad


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "gpu/vk/vk_draw.cpp")
    parser.add_argument("--translator", nargs="+", metavar="FILE", help="only the translator check, of these files")
    args = parser.parse_args()
    bad = translator_check(args.translator or sorted(KEEP))
    if bad:
        raise SystemExit("thread_locals the translator keeps per thread, not in its context or stream block:\n  "
                         + "\n  ".join(bad))
    if args.translator:
        print("PASS: %s keep no per-stream state in a thread_local" % ", ".join(args.translator))
        return
    text = args.source.read_text(encoding="utf-8")
    heavy = heavy_structs(struct_bodies(text))
    bad, light = [], 0
    for n, line in enumerate(text.split("\n"), 1):
        m = DECL.match(line)
        if not m:
            continue
        typ, name = m.group(1).strip(), m.group(2)
        if typ.endswith("*"):
            light += 1
            continue
        base = re.sub(r"<.*", "", typ).strip()
        if HEAVY.search(typ) or base in heavy:
            bad.append("%d: %s (%s)" % (n, name, typ))
        else:
            light += 1
    objects = len(re.findall(r"(?m)^TLS_OBJECT\(", text))
    if objects < 10:
        raise SystemExit("only %d TLS_OBJECTs: the file's per-thread objects are not where this test looks" % objects)
    if bad:
        raise SystemExit("thread_locals with a constructor or destructor (use TLS_OBJECT):\n  " + "\n  ".join(bad))
    print("PASS: %d TLS_OBJECTs; %d other namespace-scope thread_locals, none with a constructor or destructor; %s keep no "
          "per-stream state in a thread_local" % (objects, light, ", ".join(sorted(KEEP))))


if __name__ == "__main__":
    main()
