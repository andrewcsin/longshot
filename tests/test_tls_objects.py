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
tasks handle). KEEP names one at namespace scope by its name, one in a function as function::name (the function whose body
holds it, whatever block or lambda of it declares it). With no option, both checks run: vk_draw.cpp's, and --translator
over every file KEEP lists.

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
# (preprocessor lines and their continuations: blanked too, so a #define's parentheses are not a function's)
PREPROCESSOR = re.compile(r"(?m)^[ \t]*#(?:[^\n]*\\\n)*[^\n]*")
# (what comes before a parenthesis in a function's head and is not its name: a macro such as TLS_OBJECT, or an attribute)
NOT_NAME = re.compile(r"[A-Z][A-Z0-9_]*|alignas|decltype|noexcept|__attribute__|__declspec")

# The thread_locals each translator file keeps, by name (function::name in a function), once for each declaration (the M1
# state audit's classes)
KEEP = {
    "gpu/vk/vk_draw.cpp": [
        # T: scoped to one pipeline build or cache call on this thread
        "pcache_save_outcome", "pcache_fetch_depth", "ask_start_first", "fault_jmp", "fault_armed", "driver_cache_only",
        "quick_build", "gate_busy", "slow_full_build", "driver_ask_cache", "journal_module_program", "pcache_save_between",
        # T: the quick-pipeline frame budget, one per recording thread (quick_pipe.h)
        "quick_pipeline::budget", "draw::budget_frame", "draw::budget_left", "draw::wait_budget",
        # T: per-thread memos keyed on every input
        "sampler_for::table", "sampler_make::seen", "sampler_make::mine", "sampler_make::mine_gen", "sampler_make::mine_frame",
        "depth_compare_features::cache",
        # T: per-thread modes read once from their switch, and per-thread statistics summed where logged
        "ubo_ssbo_fast_mode", "draw_overhead_lean_mode", "tex_desc_memo_mode", "desc_span_fast_mode", "tex_desc_exact_stale",
        "g_cmd_fast", "last_view_format", "tl_gp_log_div", "draw_lean_stats", "ubo_ssbo_fast_checks", "ubo_ssbo_fast_hits",
        "ubo_ssbo_fast_misses", "ubo_ssbo_fast_ub_bypasses", "ubo_ssbo_fast_mismatches", "tex_desc_checks", "tex_desc_hits",
        "tex_desc_misses", "tex_desc_mismatches",
        # T: per-call scratch, and flags scoped to one draw call
        "ub_snap_check::now", "uniform_range::tmp", "build_descriptors::table", "bind_descriptors::changed",
        "bind_descriptors_ubo_delta::changed", "probe_draw::b", "probe_draw::sb", "mesh_indirect_convert::regions",
        "mesh_conv_batch::regions", "mesh_conv_batch::copies", "draw::copies", "pipe_note_at::scratch", "mesh_fallback_forced",
        "rt_capture_only",
        # K-stat (Task 3g): ub_snap_count's counters
        "ub_snap_count::asked", "ub_snap_count::given", "ub_snap_count::saved",
        # N (Task 4): reactive_scene_draw's runs
        "reactive_scene_draw::seen", "reactive_scene_draw::run",
        # R: outside the per-op translator in M1 (RT, the upscalers, the preparation's warm and notes)
        "rt_xfb_vertex", "ub_reads_flush::again", "stub_picture", "stub_input", "prepare_run::warm_credited",
        "prepare_run::warm_seen", "precompile_warm::off", "precompile_warm::in", "precompile_warm::note", "precompile_warm::off",
    ],
    "gpu/vk/vk_memory.cpp": [
        # T: scoped to one call on this thread (an import's outcome, a write-back's reason, a binding's span out)
        "import_cooling", "import_result", "wr_what", "wr_key", "ec_kind", "tl_span_out",
        # T: per-call scratch, emptied or overwritten each call
        "memory_sync::list", "memory_collect_written::stamped", "memory_table_cover::runs", "capture_make::ok",
        "late_fix_build::copied", "late_fix_build::pages", "late_read_same::now", "late_fix_cpu_read::same_bytes",
        "take_capture::deferred", "take_capture::deferred_pv", "take_capture::late_index", "take_capture::pairs",
        "sparse_gaps_outside_pools::live", "gpu_buffer_bind::keep",
        # T: per-thread memos by a generation (the page table's, cap_ranges_ver)
        "memory_table_cover::seen", "capture_make::mirrored", "capture_make::texr", "capture_make::ver",
        "capture_ranges_merged::merged", "capture_ranges_merged::ver", "late_fix_build::merged",
        # T-memo (Task 3c checks their invalidation): per-thread memos over the import table, dropped by its generations
        "tl_pools", "guest_span", "bind_memo", "span_memo_tbl",
        # R: outside the per-op translator in M1 (shadow syncs, write-backs' cut words, the submission's end, the capture peek)
        "shadow_synced_known::want", "shadow_synced_known::late", "cut_cpu_words::cw_scratch", "cut_cpu_words::orig",
        "cut_cpu_words::fast_out", "shadows_forget_written::game", "shadows_forget_written::collected",
        "shadows_forget_written::replay", "memory_end_submission::runs_tls", "memory_end_submission::chunks",
        "memory_end_submission::chunk_src", "memory_end_submission::chunk_stamps", "memory_end_submission::fills",
        "memory_end_submission::odd", "memory_end_submission::in_tls", "memory_capture_peek::pg", "memory_capture_peek::seen",
    ],
    "gpu/vk/vk_texture.cpp": [
        # T: scoped to one call on this thread (an ASTC upload's failure, the preparation ahead running)
        "astc_fail", "ahead_running",
        # T: per-call scratch, emptied or overwritten each call
        "pack_lookup::scratch", "pack_log_hash::scratch", "blocks_hash_memoized::scratch", "storage_hash::scratch",
        "range_kinds::scratch", "upload_inner::zs", "texture_dirty::in_run", "texture_touch::cpu", "texture_touch::inner",
        "texture_touch::dirty", "texture_touch::first", "texture_written::mapped",
        # T-memo (Task 5's interleaved round checks it): texture_touch's last texture
        "texture_touch::last",
        # R: outside the per-op translator in M1 (compaction, the dead targets' sweep, retirement, the frame's work)
        "compact_step::moves", "compact_step::regions", "dead_targets_sweep::spans", "dead_targets_sweep::by_start",
        "dead_targets_sweep::gone_vec", "dead_targets_sweep::gone_legacy", "finalized_obsolete::written", "texture_frame::d",
        # T: per thread by nature (M1 3d): whether this thread holds the texture table's lock, so that it takes it no more
        "tex_mu_held",
    ],
    # (the barrier bookkeeping's and the upload deferral's declarations: none kept, the context's now, vk_texture.cpp)
    "gpu/vk/vk_work.h": [],
    "gpu/vk/vk_texture.h": [],
    "gpu/vk/vk_bank.cpp": [
        # T: scoped to one compute translation (the seed's control words)
        "seed_cs_control",
        # T-memo: pointer_table's memo, keyed by the state's address and its bind_gen. Every state takes a bind_gen base no
        # other state has had (use_queue_state, a Direct stream's own state), so a state at a freed one's address never hits
        # its entry. Kept per thread: vk_bank.cpp is stamped (shader_stamp.rs), and moving it would re-translate every shader
        "pointer_table::e", "pointer_table::for_gen", "pointer_table::for_state", "pointer_table::for_stage",
    ],
    "gpu/vk/vk_programs.cpp": [
        # T: per-thread census counters, summed by the census; per-thread file handles
        "use_counters", "own_handle::f", "own_handle::tried",
        # R: outside the per-op translator in M1 (the load workers' pipeline notes)
        "load_work::note",
    ],
    "gpu/vk/vk_replay.cpp": [
        # T: a wait's outcome and a frame wait's time on this thread; the updates a thread's reads see (ub_thread_off); scratch
        "wait_rec_result", "gf_waited_ns", "ub_limit", "mesh_conv_at_barrier::items",
        # R: outside the per-op translator in M1 (the replay's pinning, read-backs, presents, the render thread)
        "replay_pin_depth", "replay_pin_prev", "rb_snap", "rb_tid::id", "inv_count::k", "inv_count::g", "present_shown_at",
        "present_shown_wait", "present_defer_into", "rt_woke", "rt_woke_max", "rt_home_on",
    ],
    # (the envelope of the stream's pending uniform updates: the stream block's now, vk_replay.cpp)
    "gpu/vk/ubo_ssbo_fast.h": [],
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


def function_name(head):
    """The function a block opened at namespace or class scope is the body of, from the code before its brace since the last
    ; { or }: its name, the first before a parenthesis that is not a macro's or an attribute's; for an initializer (= {, a
    lambda's body) the variable's name; None for a namespace's or a type's block"""
    if re.search(r"\bnamespace\b", head) or re.fullmatch(r"\s*extern\s*", head):   # (extern "C" {, its string blanked)
        return None
    depth = 0
    for m in re.finditer(r"[()]", head):
        if m.group() == ")":
            depth -= 1
            continue
        if depth == 0:
            name = re.search(r"(~?\w+)\s*$", head[:m.start()])
            if name and not NOT_NAME.fullmatch(name.group(1)):
                return name.group(1)
        depth += 1
    if re.match(r"\s*(?:template\s*<[^{]*>\s*)?(?:typedef\s+)?(?:struct|class|union|enum)\b", head):
        return None
    name = re.search(r"(\w+)\s*(?:\[[^\]]*\]\s*)*=", head)
    return name.group(1) if name else ""


def function_bodies(code):
    """(start, end, name) of each block that is a function's body and not inside another (its blocks and lambdas are its)"""
    out, stack, head = [], [], 0
    for m in re.finditer(r"[{};]", code):
        at, inside = m.start(), any(s[0] is not None for s in stack)
        if m.group() == "{":
            stack.append((None, at) if inside else (function_name(code[head:at]), at))
        elif m.group() == "}" and stack:
            name, start = stack.pop()
            if name is not None and not any(s[0] is not None for s in stack):
                out.append((start, at, name))
        if not inside or m.group() != ";":
            head = at + 1
    return out


def thread_locals(text):
    """(line, key) of every variable a thread_local declaration of text declares, at any scope: its name, or function::name"""
    code = NOT_CODE.sub(lambda m: re.sub(r"[^\n]", " ", m.group()), text)
    code = PREPROCESSOR.sub(lambda m: re.sub(r"[^\n]", " ", m.group()), code)
    bodies = function_bodies(code)
    out = []
    for m in re.finditer(r"\bthread_local\b", code):
        i, depth = m.end(), 0
        while i < len(code) and (depth or code[i] != ";"):
            depth += (code[i] in "({[") - (code[i] in ")}]")
            i += 1
        line = code.count("\n", 0, m.start()) + 1
        function = next((name for start, end, name in bodies if start < m.start() < end), "")
        for part in split_top(re.sub(r"\balignas\s*\([^)]*\)", "", code[m.end():i])):
            depth, end = 0, len(part)
            for j, ch in enumerate(part):   # (the declarator ends at its initializer)
                if depth == 0 and ch in "={(":
                    end = j
                    break
                depth += (ch == "<") - (ch == ">")
            name = re.search(r"(\w+)\s*(?:\[[^\]]*\]\s*)*$", part[:end])
            if name:
                out.append((line, "%s::%s" % (function, name.group(1)) if function else name.group(1)))
    return out


def translator_check(files):
    """file:line:key of each thread_local of files that KEEP does not name, one more than KEEP names it"""
    bad = []
    for rel in files:
        rel = Path(rel).as_posix()
        left = Counter(KEEP.get(rel, []))
        for line, key in thread_locals((ROOT / rel).read_text(encoding="utf-8")):
            if left[key]:
                left[key] -= 1
            else:
                bad.append("%s:%d:%s" % (rel, line, key))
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
