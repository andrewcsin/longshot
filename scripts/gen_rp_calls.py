"""The renderer process split's marshalling (the render-process plan, phase 3), generated from gpu/vk/rp_calls.def: the
game's proxy MkwVkRenderer (each call written into the transport, its answer read back), the renderer's proxy MkwVkHost
(each callback the same way back), the ops each side serves (a member's arguments copied, then checked, then used; the
same decoder is the transport's per-op check, rp_op.check), the blobs' packing and checking for the structured data the
game side hands over, and RP_CALLS_HASH, which both sides put in the control arena so that two builds whose calls differ
refuse each other. The members whose crossing is not T, and the few whose arguments no shape below says (function
pointers, texels, page lists, files), are written by hand in gpu/proc/rp_custom.c: the generated file declares them.

    python -I scripts/gen_rp_calls.py            write gpu/proc/rp_calls_gen.h and gpu/proc/rp_calls_gen.c
    python -I scripts/gen_rp_calls.py --check    exit 1 when either differs from what this script writes

The outputs are checked in (the builder compiles them with the rest; nothing runs Python at build time);
tests/test_rp_marshal.py fails when they are not current. Python's standard library only.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEF = ROOT / "gpu" / "vk" / "rp_calls.def"
OUT_H = ROOT / "gpu" / "proc" / "rp_calls_gen.h"
OUT_C = ROOT / "gpu" / "proc" / "rp_calls_gen.c"
GEN_VERSION = 2
ROW = re.compile(r'^(RP_CALL|RP_CALLBACK)\((\w+), "([^"]*)", "([^"]*)", (BLOCKS|PROMPT), ([TSLIRA]), "([^"]+)"\)$')

WORDS = {"int", "unsigned", "uint32_t", "int32_t", "uint64_t", "int64_t", "size_t", "float", "uintptr_t"}

# ---- the shapes of the pointer arguments, by member and argument name ----
# word                 a scalar (inferred)
# null                 a pointer that crosses as NULL (the headless start's window)
# str                  const char *, NUL-ended, copied
# shared T [n]         a pointer to n (1) T in memory both sides map (the guest window, the render arena): its address,
#                      checked where it arrives; else a copy
# in T / keep T        a const T *: copied (keep: the receiver keeps one copy per sender's pointer, alive for the run)
# out T                a T *: the caller's contents sent, the callee's sent back (NULL stays NULL)
# fix_in T n / fix_out T n   a T x[n]
# arr_in T count / arr_out T cap   const T * with a count / T * with a capacity, another argument's
# buf_out cap          char * of another argument's capacity
# bytes_in count       const void * of another argument's size
# blob_in T / blob_out T   a struct with pointers inside: packed and checked (BLOBS)
# Returns: word, str (interned: the same text the same pointer for the run), copy T (kept), blob T [key] (kept).
SHAPES = {
    "start": {"hwnd": "null"},
    "nvn_submit": {"handles": "arr_in uint64_t n"},
    "nvn_present": {"t": "shared nvn_tex", "crop": "fix_in int 4"},
    "nvn_register_texture": {"t": "shared nvn_tex", "v": "shared nvn_view"},
    "nvn_register_sampler": {"p": "shared nvn_samp_par"},
    "nvn_texture_released": {"t": "shared nvn_tex"},
    "nvn_program_released": {"p": "shared nvn_prog"},
    "nvn_texture_created": {"t": "shared nvn_tex"},
    "nvn_submit_q": {"handles": "arr_in uint64_t n"},
    "jitter_sample": {"out": "out MkwVkJitter"},
    "frame_info": {"presents": "out int64_t", "draws": "out int64_t", "width": "out int", "height": "out int"},
    "nvn_program_created": {"p": "shared nvn_prog"},
    "output_preview_stage": {"targets": "shared nvn_tex 3"},
    "nvn_present_trial": {"t": "shared nvn_tex", "crop": "fix_in int 4"},
    "control_state": {"out": "buf_out cap"},
    "settings_apply": {"now": "keep LsSettings", "at_start": "keep LsSettings"},
    "capabilities": {"out": "out LsCapabilities"},
    "renderer_status": {"out": "out LsRendererStatus"},
    "renderer_action": {"action": "blob_in LsRendererAction"},
    "renderer_effects": {"mod_id": "str", "out": "arr_out LsEffectStatus cap"},
    "startup_view": {"out": "out LsStartupView"},
    "frame_stats": {"out": "out LsFrameStats"},
    "turf_stats": {"out": "out MkwVkTurfStats"},
    "frame_samples": {"out": "arr_out LsStatsColumn cap"},
    # callbacks
    "log": {"line": "str"},
    "mark_written": {"pages": "arr_in uint32_t n"},
    "gpu_pools": {"out": "arr_out uint64_t[2] max"},
    "pointer": {"out": "out MkwVkPointer"},
    "mic_select": {"name": "str"},
    "wide_sides": {"out": "out MkwVkWideSides"},
    "slept_ns": {"out": "fix_out int64_t 2"},
    "screen_size": {"width": "out int", "height": "out int"},
    "take_text": {"out": "arr_out uint32_t max"},
    "audio_output_info": {"id": "buf_out id_capacity", "name": "buf_out name_capacity"},
    "audio_output_select": {"id": "str"},
    "mic_test": {"levels": "fix_out int 2"},
    "perf_info": {"map": "buf_out cap", "movie": "fix_out int64_t 5", "pose": "fix_out float 5", "has_pose": "out int"},
    "main_thread_times": {"out": "fix_out int64_t 4"},
    "out_of_memory": {"what": "str"},
    "monitor_info": {"out": "out MkwVkMonitor"},
    "monitor_select": {"id": "str"},
    "mod_keys": {"out": "buf_out cap"},
    "mods_state": {"prompt": "out uint32_t", "changed": "out uint64_t"},
    "ab_value": {"name": "str"},
    "input_play": {"path": "str"},
    "input_status": {"out": "out MkwVkInputStatus"},
    "input_recording": {"out": "buf_out cap"},
    "game_setting_get": {"key": "str"},
    "game_setting_set": {"key": "str"},
    "builder_perf_send": {"path": "str"},
    "builder_save_download": {"name": "str", "data": "bytes_in size", "dir": "buf_out cap", "where": "out int"},
    "builder_open": {"what": "str"},
    "game_texture_replacement": {"out": "blob_out GameTextureReplacement i"},
    "game_post_report": {"why": "str"},
    "ui_present": {"in": "blob_in MkwUiInput", "out": "blob_out MkwUiOutput"},
    "ui_font": {"data": "bytes_in len"},
    "text_compose": {"out": "buf_out max", "caret": "out int"},
    "text_area": {"rect": "fix_in float 4"},
    "clipboard_put": {"utf8": "bytes_in len"},
    "game_programs_seen": {"programs": "arr_in uint64_t n", "ago": "arr_in int64_t n"},
    "game_settings_changed": {"out": "buf_out cap"},
    "turf_actor_position": {"position": "fix_out float 3"},
    "builder_bug_report": {"version": "str", "gpu": "str", "options": "str", "picture": "bytes_in size",
                           "dir": "buf_out cap"},
    "builder_message_box": {"title": "str", "text": "str"},
}
RETURNS = {
    "describe": "str", "mic_name": "str", "options_path": "str", "perf_info": "str", "nfc_name": "str",
    "nfc_scan_name": "str", "game_language": "str", "game_path": "str",
    "game_setting_row": "blob GameSettingRow i",
    "game_post_passes": "blob GamePassList", "game_world_draws": "blob GameWorldList",
    "game_world_models": "blob GameWorldModelList", "game_program_hooks": "blob GameProgramHookList",
    "ui_present": "blob MkwUiFrame",
    "game_settings": "copy LsSettings", "game_settings_at_start": "copy LsSettings",
    "game_reshade_presets": "blob GameReshadeList",
}
# A blob returned by a member whose list the caller gives back: the serving side gives it back to its own host once
# packed (the proxy's copy is kept until the next call, and the give-back member is answered in the caller, L)
RELEASED = {"game_reshade_presets": "game_reshade_release"}
# Written by hand in gpu/proc/rp_custom.c, both halves (the proxy's function and the served op's decoder): function
# pointers kept as tickets, texels whose size is the texture's, page lists, files, translations returned by identity.
CUSTOM = {"shot", "shot_full", "output_trial_publish", "nvn_read_texels", "nvn_write_texels", "nvn_wait",
          "collect_written", "collect_written_in", "romfs_read", "game_texture_replacement_image", "engine_text",
          "ab_value", "mark_written", "nvn_submit", "nvn_submit_q"}
# Crossing T, but the table's member is a hand-written wrapper (rpw_<name>, gpu/proc/rp_custom.c) over the generated proxy:
# a value kept for a short time, answered locally when it can be, or taken from the state page (the plan's phase 5)
WRAPPED = {"screen_size", "scene_rgba16f", "keyboard_counts", "binding", "mic_name", "take_key_press", "ab_frame",
           "prompts_live",
           # (calls: the game's own copy of the textures' storage, and invalidate_quick answered from it and the marks)
           "nvn_texture_created", "nvn_texture_released", "nvn_invalidate_quick", "nvn_invalidate",
           # (read in place: the renderer publishes these two, the game the present's values and its lists' generations)
           "capabilities", "renderer_status", "nvn_present", "slept_ns", "main_thread_times", "game_post_passes",
           "game_world_draws", "game_program_hooks",
           # (the renderer's per-present asks: kept, skipped while nothing changed, or published)
           "take_text", "mic_test", "mods_state", "startup_view", "jitter_sample", "pad_raw", "aspect_ratio",
           "nvn_fence_q", "nvn_event_signal"}

# ---- the blobs: each struct's pointer fields, in the canonical order (the rest of a struct is copied as it is) ----
# (str, field) a NUL-ended string; (strarr, field, count) an array of strings; (arr, field, type, count) count elements
# (type a blob struct: each element's own fields follow, element by element). count: C over `s`, the struct
BLOBS = {
    "GameSettingRow": [("str", "key"), ("str", "label"), ("str", "help"), ("str", "tab"), ("str", "heading"),
                       ("str", "after"), ("str", "before"), ("strarr", "choices", "rpb_count(s->nchoices)"),
                       ("str", "mod_id"), ("str", "unit")],
    "GamePass": [("arr", "code", "char", "s->code_len"), ("arr", "spirv", "uint32_t", "s->spirv_words"),
                 ("arr", "block", "uint8_t", "s->block_len"), ("str", "owner"), ("arr", "out", "GameOutStep", "1")],
    "GamePassList": [("arr", "passes", "GamePass", "s->count")],
    "GameProgramHook": [("arr", "curve_find", "float", "s->curve_find_count"),
                        ("arr", "curve_ops", "uint32_t", "s->curve_op_count"), ("str", "owner")],
    "GameProgramHookList": [("arr", "hooks", "GameProgramHook", "s->count")],
    "GameWorldDraw": [("str", "text"), ("arr", "image", "uint8_t", "rpb_mul(rpb_mul(s->image_w, s->image_h), 4)")],
    "GameWorldList": [("arr", "draws", "GameWorldDraw", "s->count")],
    "GameModelTexture": [("arr", "rgba", "uint8_t", "rpb_mul(rpb_mul(s->width, s->height), 4)")],
    "GameModelMesh": [("arr", "vertices", "float", "rpb_mul(s->vertex_count, 8)"),
                      ("arr", "indices", "uint32_t", "s->index_count"), ("arr", "parts", "GameModelPart", "s->part_count"),
                      ("arr", "textures", "GameModelTexture", "s->texture_count")],
    "GameWorldModel": [("arr", "mesh", "GameModelMesh", "1")],
    "GameWorldModelList": [("arr", "models", "GameWorldModel", "s->count")],
    "GameTextureReplacement": [("str", "name"), ("str", "mod_id")],
    "MkwUiPage": [("arr", "pixels", "uint8_t", "rp_ui_page_bytes(s)")],
    "MkwUiImage": [("arr", "rgba", "uint8_t", "rpb_mul(rpb_mul(s->width, s->height), 4)")],
    "MkwUiFrame": [("arr", "quads", "MkwUiQuad", "s->nquads"), ("arr", "vertices", "MkwUiVertex", "s->nvertices"),
                   ("arr", "indices", "uint32_t", "s->nindices"), ("arr", "clips", "MkwUiClip", "s->nclips"),
                   ("arr", "batches", "MkwUiBatch", "s->nbatches"), ("arr", "pages", "MkwUiPage", "s->npages"),
                   ("arr", "dropped_pages", "uint32_t", "s->ndropped_pages"),
                   ("arr", "images", "MkwUiImage", "s->nimages"),
                   ("arr", "dropped_images", "uint32_t", "s->ndropped_images"), ("arr", "roots", "MkwUiRoot", "s->nroots")],
    "MkwUiInput": [("arr", "keys", "uint16_t", "s->nkeys"), ("arr", "text", "uint8_t", "s->ntext"),
                   ("arr", "compose", "uint8_t", "s->ncompose"), ("arr", "host_mod", "uint8_t", "s->nhost_mod")],
    "MkwUiOutput": [("arr", "copy", "uint8_t", "s->ncopy"), ("arr", "label", "uint8_t", "s->nlabel"),
                    ("arr", "help", "uint8_t", "s->nhelp"), ("arr", "focus", "uint8_t", "s->nfocus")],
    "LsRendererAction": [("str", "key")],
    "GameReshadeFile": [("str", "path"), ("arr", "data", "uint8_t", "s->size")],
    "GameReshadePack": [("arr", "files", "GameReshadeFile", "s->count")],
    "GameReshadePreset": [("str", "name"), ("str", "file"), ("str", "id")],
    "GameReshadeList": [("arr", "packs", "GameReshadePack", "s->pack_count"),
                        ("arr", "presets", "GameReshadePreset", "s->preset_count")],
}
# the types blobs name that are structs of their own in C (`struct X` where the header has no typedef needed)
STRUCT_TAG = {"MkwUiFrame", "MkwUiInput", "MkwUiOutput", "GameSettingRow", "GameTextureReplacement"}



# Every call but PUT and GET carries the game's queued one-way calls in its payload (rp_marshal.c call_at), so an op
# table entry with no room for a payload (max length 0) would refuse any call made while one is queued (close_asked did).
# GET is sent bare by rp_marshal.c's own answer loop, never with a batch, and PUT is the staging of a call's own bytes.
_ENTRY = re.compile(r"^\s*\[(RP_\w+)\] = \{\w+, \w+, (\w+)\},$")


def check_max_lens(lines):
    for line in lines:
        m = _ENTRY.match(line)
        if m and m.group(2) == "0" and m.group(1) != "RP_OP_GET":
            raise SystemExit("gen_rp_calls: %s has no room for a payload, but carries the one-way calls queued before it"
                             % m.group(1))

def split_args(text):
    """the arguments of a C parameter list, split at the commas outside parentheses"""
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip() and cur.strip() != "void":
        out.append(cur.strip())
    return out


def arg_name(decl):
    """an argument's name: the last identifier outside a function pointer's parameter list"""
    m = re.match(r".*\(\*(\w+)\)", decl)
    if m:
        return m.group(1)
    m = re.match(r".*?(\w+)\s*(\[\d+\])?$", decl)
    return m.group(1)


def arg_type(decl):
    """the C type of an argument without its name (an array parameter: a pointer)"""
    name = arg_name(decl)
    if "(*" in decl:
        return decl.replace("(*%s)" % name, "(*)")
    m = re.match(r"(.*?)\b%s\s*(\[\d+\])?$" % name, decl)
    t = m.group(1).strip()
    return t + " *" if m.group(2) else t


def base_word(t):
    t = t.replace("const", "").strip()
    return t if t in WORDS else None


class Member:
    def __init__(self, kind, name, ret, args, blocking, crossing, thread, index):
        self.kind, self.name, self.ret, self.blocking, self.crossing, self.thread = kind, name, ret, blocking, crossing, thread
        self.index = index
        self.args = [(arg_name(a), arg_type(a), a) for a in split_args(args)]
        self.arglist = args
        self.custom = name in CUSTOM
        self.shapes = {}
        self.ret_shape = None
        if self.crossing in ("T", "A") and not self.custom:
            self.resolve()
        if self.crossing == "A" and (self.ret != "void" or self.kind != "RP_CALL"):
            raise SystemExit("rp_calls.def: %s crosses as A (no answer) but returns %s or is no call" % (name, self.ret))

    @property
    def table(self):
        return "MkwVkRenderer" if self.kind == "RP_CALL" else "MkwVkHost"

    @property
    def op(self):
        return ("RP_OP_" if self.kind == "RP_CALL" else "RP_CB_") + self.name.upper()

    def resolve(self):
        given = SHAPES.get(self.name, {})
        for name, t, _ in self.args:
            if name in given:
                self.shapes[name] = given[name].split()
            elif base_word(t):
                self.shapes[name] = ["word", base_word(t)]
            else:
                raise SystemExit("rp_calls.def: %s's argument %s (%s) has no shape: add it to SHAPES" % (self.name, name, t))
        for name in given:
            if name not in self.shapes:
                raise SystemExit("SHAPES: %s has no argument %s" % (self.name, name))
        r = RETURNS.get(self.name)
        if r:
            self.ret_shape = r.split()
        elif self.ret == "void":
            self.ret_shape = ["void"]
        elif base_word(self.ret):
            self.ret_shape = ["word", base_word(self.ret)]
        else:
            raise SystemExit("rp_calls.def: %s returns %s, which has no shape: add it to RETURNS" % (self.name, self.ret))


def parse(text):
    members, n = [], {"RP_CALL": 0, "RP_CALLBACK": 0}
    for line in text.splitlines():
        line = line.strip()
        m = ROW.match(line)
        if m:
            members.append(Member(*m.groups(), index=n[m.group(1)]))
            n[m.group(1)] += 1
    return members


def calls_hash(members):
    h = 0xcbf29ce484222325
    text = repr((GEN_VERSION, [(m.kind, m.name, m.ret, m.arglist, m.crossing) for m in members], sorted(SHAPES.items()),
                 sorted(RETURNS.items()), sorted(CUSTOM), sorted(WRAPPED), sorted(RELEASED.items()),
                 sorted((k, tuple(v)) for k, v in BLOBS.items())))
    for b in text.encode("utf-8"):
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h or 1


def ctype(t):
    return ("struct " + t) if t in STRUCT_TAG else t


def to_word(kind, expr):
    if kind == "float":
        return "rp_f2u(%s)" % expr
    return "(uint64_t)(%s)" % expr


def from_word(kind, expr):
    if kind == "float":
        return "rp_u2f(%s)" % expr
    return "(%s)(%s)" % (kind, expr)


def count_c(m, argname, prefix=""):
    """an argument used as a count, as C: bounded to 0 when negative"""
    t = next(t for n, t, _ in m.args if n == argname)
    return "rpb_count((int64_t)%s%s)" % (prefix, argname) if "int" == t.replace("const", "").strip() or t.strip() in ("int64_t", "int32_t") else "(uint64_t)%s%s" % (prefix, argname)


def elem_size(t):
    return "sizeof(%s)" % ctype(t)


# ---- the writers of the payload, for each shape ----

def emit_write_arg(m, name, shape, w="&w"):
    k = shape[0]
    if k == "shared" and m.crossing == "A":   # (read later than the call: its bytes as they are now, never its address)
        n = shape[2] if len(shape) > 2 else "1"
        return ["rp_wr_shared_copy(%s, %s, (uint64_t)%s * %s);" % (w, name, n, elem_size(shape[1]))]
    if k == "word":
        return ["rp_wr_u64(%s, %s);" % (w, to_word(shape[1], name))]
    if k == "null":
        return ["(void)%s;" % name]
    if k == "str":
        return ["rp_wr_str(%s, %s);" % (w, name)]
    if k == "shared":
        n = shape[2] if len(shape) > 2 else "1"
        return ["rp_wr_shared(%s, %s, (uint64_t)%s * %s);" % (w, name, n, elem_size(shape[1]))]
    if k in ("in", "keep", "out"):
        return ["rp_wr_bytes(%s, %s, sizeof *%s);" % (w, name, name)]
    if k in ("fix_in", "fix_out"):
        return ["rp_wr_bytes(%s, %s, (uint64_t)%s * %s);" % (w, name, shape[2], elem_size(shape[1]))]
    if k in ("arr_in", "arr_out"):
        return ["rp_wr_bytes(%s, %s, rpb_mul(%s, %s));" % (w, name, count_c(m, shape[2]), elem_size(shape[1]))]
    if k == "buf_out":
        return ["rp_wr_bytes(%s, %s, %s);" % (w, name, count_c(m, shape[1]))]
    if k == "bytes_in":
        return ["rp_wr_bytes(%s, %s, %s);" % (w, name, count_c(m, shape[1]))]
    if k == "blob_in":
        return ["rpb_write_%s(%s, %s);" % (shape[1], w, name)]
    if k == "blob_out":
        return ["rp_wr_bytes(%s, %s ? \"\" : NULL, %s ? 1 : 0);" % (w, name, name)]
    raise SystemExit("no writer for %s" % shape)


def emit_read_arg(m, name, shape, r="in"):
    """lines that read an argument into a local `a_<name>` on the serving side; the outputs' regions come later"""
    k, v = shape[0], "a_" + name
    if k == "word":
        return ["const %s %s = %s;" % (shape[1], v, from_word(shape[1], "rp_rd_u64(%s)" % r))]
    if k == "null":
        return ["void *%s = NULL;" % v]
    if k == "str":
        return ["const char *%s = rp_rd_str(%s, RP_STR_MAX);" % (v, r)]
    if k == "shared":
        n = shape[2] if len(shape) > 2 else "1"
        return ["const %s *%s = (const %s *)rp_rd_shared(%s, (uint64_t)%s * %s);" % (ctype(shape[1]), v, ctype(shape[1]),
                                                                                        r, n, elem_size(shape[1]))]
    if k in ("in", "keep"):
        return ["const %s *%s = (const %s *)rp_rd_exact(%s, sizeof *%s);" % (ctype(shape[1]), v, ctype(shape[1]), r, v)]
    if k == "fix_in":
        return ["const %s *%s = (const %s *)rp_rd_exact(%s, (uint64_t)%s * %s);" % (ctype(shape[1]), v, ctype(shape[1]), r,
                                                                                      shape[2], elem_size(shape[1]))]
    if k == "arr_in":
        return ["const %s *%s = (const %s *)rp_rd_exact(%s, rpb_mul(%s, %s));" % (
            ctype(shape[1]), v, ctype(shape[1]), r, count_c(m, shape[2], "a_"), elem_size(shape[1]))]
    if k == "bytes_in":
        return ["const void *%s = rp_rd_exact(%s, %s);" % (v, r, count_c(m, shape[1], "a_"))]
    if k in ("out", "fix_out", "arr_out", "buf_out"):
        n = out_size(m, name, shape, "a_")
        return ["const void *i_%s = rp_rd_exact(%s, %s);" % (name, r, n), "const uint64_t n_%s = %s;" % (name, n)]
    if k == "blob_in":
        return ["%s *%s = rpb_read_%s(%s, run);" % (ctype(shape[1]), v, shape[1], r)]
    if k == "blob_out":
        return ["const void *i_%s = rp_rd_exact(%s, 1);" % (name, r)]
    raise SystemExit("no reader for %s" % shape)


def wire_order(m):
    """the arguments in the payload's order: the words first (so a count is known before the array it counts)"""
    names = [n for n, _, _ in m.args]
    return [n for n in names if m.shapes[n][0] == "word"] + [n for n in names if m.shapes[n][0] != "word"]


def out_size(m, name, shape, prefix):
    """an output's bytes, as C, from the arguments (prefix: the serving side's a_)"""
    k = shape[0]
    if k == "out":
        return "sizeof(%s)" % ctype(shape[1])
    if k == "fix_out":
        return "(uint64_t)%s * %s" % (shape[2], elem_size(shape[1]))
    if k == "arr_out":
        return "rpb_mul(%s, %s)" % (count_c(m, shape[2], prefix), elem_size(shape[1]))
    return count_c(m, shape[1], prefix)


def out_shapes(m):
    return [(n, s) for n, _, _ in m.args for s in [m.shapes[n]] if s[0] in ("out", "fix_out", "arr_out", "buf_out")]


def proto(m, fname, static=True):
    args = m.arglist if m.arglist.strip() else "void"
    return "%s%s %s(%s)" % ("static " if static else "", m.ret, fname, args)


def ret_default(m):
    if m.ret == "void":
        return ""
    return "0" if base_word(m.ret) else "NULL"


def emit_post(m):
    """an A member's function on the game's side: its payload put in the one-way queue, sent before the next call"""
    L = [proto(m, "rpx_%s" % m.name) + " {", "    rp_wr w;", "    rp_wr_init(&w);"]
    for name in wire_order(m):
        L += ["    " + x for x in emit_write_arg(m, name, m.shapes[name])]
    L.append("    rpx_post(%s, &w);" % m.op)
    L.append("    rp_wr_free(&w);")
    L.append("}")
    return L


def emit_proxy(m, side):
    """the calling side's function: write, call, read the answer back"""
    ep = "rp_g_ep" if side == "game" else "rp_r_ep"
    L = [proto(m, "rpx_%s" % m.name) + " {"]
    if side == "game":
        L.append("    rp_game_before_call();")
    L.append("    rp_wr w;")
    L.append("    rp_wr_init(&w);")
    for name in wire_order(m):
        L += ["    " + x for x in emit_write_arg(m, name, m.shapes[name])]
    L.append("    rp_rd a;")
    L.append("    const int st = rpx_call(%s, %s, NULL, &w, &a);" % (ep, m.op))
    L.append("    rp_wr_free(&w);")
    rs = m.ret_shape
    L.append("    if (st) {")
    L.append("        rpx_failed(\"%s\", st);" % m.name)
    L.append("        return%s;" % ((" " + ret_default(m)) if m.ret != "void" else ""))
    L.append("    }")
    if rs[0] == "word":
        L.append("    const %s r = %s;" % (m.ret, from_word(rs[1], "rp_rd_u64(&a)")))
    for name, sh in out_shapes(m):
        L.append("    {")
        L.append("        const void *o = rp_rd_exact(&a, %s ? %s : 0);" % (name, out_size(m, name, sh, "")))
        L.append("        if (o && %s) memcpy(%s, o, %s);" % (name, name, out_size(m, name, sh, "")))
        L.append("    }")
    if rs[0] == "str":
        L.append("    const char *r = rpx_intern(rp_rd_str(&a, RP_STR_MAX));")
    elif rs[0] == "copy":
        L.append("    const void *rb = rp_rd_exact(&a, sizeof(%s));" % ctype(rs[1]))
        L.append("    %s r = rb ? (%s)rpx_keep_in(%s, 99, rb, sizeof(%s)) : NULL;" % (m.ret, m.ret, m.op, ctype(rs[1])))
    elif rs[0] == "blob":
        key = ("(uint64_t)(int64_t)" + rs[2]) if len(rs) > 2 else "0"
        L.append("    uint64_t rn = 0;")
        L.append("    const void *rb = rp_rd_bytes(&a, &rn, RP_BIG_MAX);")
        L.append("    %s r = rb ? (%s)rpx_keep(%s, %s, rb, rn, rpb_unpack_%s) : NULL;" % (m.ret, m.ret, m.op, key, rs[1]))
    for name, _, _ in m.args:
        sh = m.shapes[name]
        if sh[0] == "blob_out":
            key = ("(uint64_t)(int64_t)" + sh[2]) if len(sh) > 2 else "1"
            L.append("    {")
            L.append("        uint64_t n = 0;")
            L.append("        const void *o = rp_rd_bytes(&a, &n, RP_BIG_MAX);")
            L.append("        const %s *k = o ? (const %s *)rpx_keep(%s, %s | 1ull << 62, o, n, rpb_unpack_%s) : NULL;" % (
                ctype(sh[1]), ctype(sh[1]), m.op, key, sh[1]))
            L.append("        if (%s) {" % name)
            L.append("            if (k) *%s = *k;" % name)
            L.append("            else memset(%s, 0, sizeof *%s);" % (name, name))
            L.append("        }")
            L.append("    }")
    L.append("    if (rp_rd_done(&a)) rpx_failed(\"%s\", RP_E_PROTO);" % m.name)
    if rs[0] != "void":
        L.append("    return r;")
    L.append("}")
    return L


def emit_serve(m, side):
    """the serving side's decoder: every argument read and checked; with run, the member called and its outputs written"""
    target = "rp_r_vk" if side == "render" else "rp_g_host"
    L = ["static int rpd_%s(void *user, rp_rd *in, rp_wr *out, int run) {" % m.name, "    (void)user;"]
    for name in wire_order(m):
        L += ["    " + x for x in emit_read_arg(m, name, m.shapes[name])]
    L.append("    if (rp_rd_done(in)) return RP_E_CHECK;")
    L.append("    if (!run) return 0;")
    L.append("    if (!%s || !%s->%s) return RP_E_OP;" % (target, target, m.name))
    # the answer: its return word or field first, then the outputs' regions, filled by the call itself
    rs = m.ret_shape
    if rs[0] == "word":
        L.append("    const size_t at_r = rp_wr_alloc(out, 8, 8);")
    outs = out_shapes(m)
    for name, s in outs:
        L.append("    const size_t at_%s = i_%s ? rp_wr_bytes_at(out, i_%s, n_%s) : (rp_wr_u64(out, 0), (size_t)-1);" % (
            name, name, name, name))
    L.append("    if (out->bad) return RP_E_TOO_BIG;")
    call_args = []
    for name, t, _ in m.args:
        s = m.shapes[name]
        if s[0] in ("out", "fix_out", "arr_out", "buf_out"):
            call_args.append("at_%s == (size_t)-1 ? NULL : (%s)(void *)(out->p + at_%s)" % (name, t, name))
        elif s[0] == "keep":
            call_args.append("(const %s *)rpx_keep_in(%s, %d, a_%s, sizeof *a_%s)" % (ctype(s[1]), m.op, [n for n, _, _ in m.args].index(name), name, name))
        elif s[0] == "blob_out":
            call_args.append("i_%s ? &o_%s : NULL" % (name, name))
        else:
            call_args.append("a_" + name)
    for name, _, _ in m.args:
        s = m.shapes[name]
        if s[0] == "blob_out":
            L.append("    %s o_%s;" % (ctype(s[1]), name))
            L.append("    memset(&o_%s, 0, sizeof o_%s);" % (name, name))
    call = "%s->%s(%s)" % (target, m.name, ", ".join(call_args))
    if rs[0] == "void":
        L.append("    %s;" % call)
    elif rs[0] == "word":
        L.append("    const %s r = %s;" % (m.ret, call))
        L.append("    const uint64_t rw = %s;" % to_word(rs[1], "r"))
        L.append("    memcpy(out->p + at_r, &rw, 8);")
    elif rs[0] == "str":
        L.append("    rp_wr_str(out, %s);" % call)
    elif rs[0] == "copy":
        L.append("    const %s *r = %s;" % (ctype(rs[1]), call))
        L.append("    rp_wr_bytes(out, r, r ? sizeof *r : 0);")
    elif rs[0] == "blob":
        L.append("    const %s *r = %s;" % (ctype(rs[1]), call))
        L.append("    rpb_write_%s(out, r);" % rs[1])
        if m.name in RELEASED:
            L.append("    if (r && %s->%s) %s->%s(r);" % (target, RELEASED[m.name], target, RELEASED[m.name]))
    for name, _, _ in m.args:
        s = m.shapes[name]
        if s[0] == "blob_out":
            L.append("    rpb_write_%s(out, i_%s ? &o_%s : NULL);" % (s[1], name, name))
    L.append("    return out->bad ? RP_E_TOO_BIG : RP_OK;")
    L.append("}")
    return L


def emit_blobs():
    L = []
    for t in BLOBS:
        L.append("static void rpb_pack_%s(rp_wr *w, size_t at);" % t)
        L.append("static void rpb_walk_%s(rp_bu *u, size_t at);" % t)
    for t, fields in BLOBS.items():
        c = ctype(t)
        # pack: the struct is at `at` already (its pointers still the sender's); each field's region appended
        L.append("static void rpb_pack_%s(rp_wr *w, size_t at) {" % t)
        for f in fields:
            L.append("    {")
            L.append("        const %s *s = (const %s *)(const void *)(w->p + at);" % (c, c))
            if f[0] == "str":
                L.append("        rpb_put_str(w, at + offsetof(%s, %s), s->%s);" % (c, f[1], f[1]))
            elif f[0] == "strarr":
                L.append("        const uint64_t n = %s;" % f[2])
                L.append("        const char *const *src = s->%s;" % f[1])
                L.append("        const size_t r = rpb_put(w, at + offsetof(%s, %s), src, n, sizeof(char *));" % (c, f[1]))
                L.append("        for (uint64_t k = 0; r != (size_t)-1 && !w->bad && k < n; k++)")
                L.append("            rpb_put_str(w, r + k * sizeof(char *), src[k]);")
            else:
                _, name, et, cnt = f
                L.append("        const uint64_t n = %s;" % cnt)
                L.append("        const size_t r = rpb_put(w, at + offsetof(%s, %s), s->%s, n, sizeof(%s));" % (c, name, name, ctype(et)))
                if et in BLOBS:
                    L.append("        for (uint64_t k = 0; r != (size_t)-1 && !w->bad && k < n; k++) rpb_pack_%s(w, r + k * sizeof(%s));" % (et, ctype(et)))
                else:
                    L.append("        (void)r;")
            L.append("    }")
            L.append("    if (w->bad) return;")
        L.append("}")
        # walk (unpack): each field's region checked to be the next, its count bounded, the field made a pointer
        L.append("static void rpb_walk_%s(rp_bu *u, size_t at) {" % t)
        L.append("    %s *s = (%s *)(void *)(u->base + at);" % (c, c))
        if not fields:
            L.append("    (void)s;")
        for f in fields:
            if f[0] == "str":
                L.append("    rpb_take_str(u, &s->%s);" % f[1])
            elif f[0] == "strarr":
                L.append("    {")
                L.append("        const uint64_t n = %s;" % f[2])
                L.append("        const size_t r = rpb_take(u, (void *)&s->%s, n, sizeof(char *));" % f[1])
                L.append("        for (uint64_t k = 0; r != (size_t)-1 && !u->bad && k < n; k++) rpb_take_str(u, u->base + r + k * sizeof(char *));")
                L.append("    }")
            else:
                _, name, et, cnt = f
                L.append("    {")
                L.append("        const uint64_t n = %s;" % cnt)
                L.append("        const size_t r = rpb_take(u, (void *)&s->%s, n, sizeof(%s));" % (name, ctype(et)))
                if et in BLOBS:
                    L.append("        for (uint64_t k = 0; r != (size_t)-1 && !u->bad && k < n; k++) rpb_walk_%s(u, r + k * sizeof(%s));" % (et, ctype(et)))
                else:
                    L.append("        (void)r;")
                L.append("    }")
            L.append("    if (u->bad) return;")
        L.append("}")
        L.append("int rpb_unpack_%s(uint8_t *base, size_t n) {" % t)
        L.append("    rp_bu u = {base, n, sizeof(%s), n < sizeof(%s)};" % (c, c))
        L.append("    if (!u.bad) rpb_walk_%s(&u, 0);" % t)
        L.append("    return u.bad || u.cursor != n;")
        L.append("}")
        # the payload's form: the blob as bytes (none for NULL)
        L.append("void rpb_write_%s(rp_wr *out, const %s *s) {" % (t, c))
        L.append("    if (!s) {")
        L.append("        rp_wr_u64(out, 0);")
        L.append("        return;")
        L.append("    }")
        L.append("    rp_wr b;")
        L.append("    rp_wr_init(&b);")
        L.append("    const size_t at = rp_wr_alloc(&b, sizeof *s, 16);")
        L.append("    if (!b.bad) memcpy(b.p + at, s, sizeof *s);")
        L.append("    if (!b.bad) rpb_pack_%s(&b, at);" % t)
        L.append("    if (b.bad) out->bad = 1;")
        L.append("    else rp_wr_bytes(out, b.p, b.len);")
        L.append("    rp_wr_free(&b);")
        L.append("}")
        L.append("%s *rpb_read_%s(rp_rd *in, int run) {" % (c, t))
        L.append("    uint64_t n = 0;")
        L.append("    uint8_t *p = (uint8_t *)(uintptr_t)rp_rd_bytes(in, &n, RP_BIG_MAX);")
        L.append("    if (!p) return NULL;")
        L.append("    /* (made pointers in place, in this side's own copy; a check alone works on a scratch copy) */")
        L.append("    uint8_t *q = run ? p : (uint8_t *)malloc((size_t)n + 1);")
        L.append("    if (!q || (q != p && (memcpy(q, p, (size_t)n), 0)) || rpb_unpack_%s(q, (size_t)n)) in->bad = 1;" % t)
        L.append("    if (q != p) free(q);")
        L.append("    return in->bad ? NULL : (%s *)(void *)p;" % c)
        L.append("}")
    return L


def generate(text):
    members = parse(text)
    calls = [m for m in members if m.kind == "RP_CALL"]
    cbs = [m for m in members if m.kind == "RP_CALLBACK"]
    h = calls_hash(members)
    head = "/* Generated by scripts/gen_rp_calls.py from gpu/vk/rp_calls.def: do not edit (python -I scripts/gen_rp_calls.py). */"
    H = [head, "#ifndef RP_CALLS_GEN_H", "#define RP_CALLS_GEN_H", "",
         "#include \"rp_marshal.h\"", "#include \"../vk/vk_api.h\"", "#include \"../vk/ui_draw.h\"", "",
         "#ifdef __cplusplus", "extern \"C\" {", "#endif", "",
         "/* both sides put it in the control arena: two builds whose calls differ refuse each other */",
         "#define RP_CALLS_HASH 0x%016xull" % h, "",
         "/* the ops the renderer serves: the game's calls (RP_OP_INIT: mkwvk_init with the start information; then the"
         " members of MkwVkRenderer, in its order) */",
         "enum {", "    RP_OP_INIT_ = RP_OP_GET,", "    RP_OP_INIT,", "    RP_OP_CLOSE_ASKED,",
         "    RP_OP_TEXTURE_DECODE,   /* mkwvk_texture_decode, the game side's upscale recipes' CPU decoder */",
         "    RP_OP_BATCH,            /* the game's one-way calls (crossing A), in their order */",
         "    RP_OP_PAGES,            /* (one-way) the pages the game took in the captured ranges before a submit */",
         "    RP_OP_EVENT_SIGNAL_A,   /* (one-way) nvn_event_signal, when nothing is stopped and no render thread */"]
    H += ["    %s," % m.op for m in calls]
    H += ["    RP_OPS", "};", "",
          "/* the ops the game serves: the renderer's callbacks (and the completions of the calls that took a function)"
          " */",
          "enum {", "    RP_CB_FIRST_ = RP_OP_GET,", "    RP_CB_SHOT_DONE,", "    RP_CB_TRIAL_APPLY,"]
    H += ["    %s," % m.op for m in cbs]
    H += ["    RP_CBS", "};", ""]
    H += ["/* the blobs: packed into a payload, and read back checked (NULL, and the reader bad, when it is refused) */"]
    for t in BLOBS:
        H.append("void rpb_write_%s(rp_wr *out, const %s *s);" % (t, ctype(t)))
        H.append("%s *rpb_read_%s(rp_rd *in, int run);" % (ctype(t), t))
        H.append("int rpb_unpack_%s(uint8_t *base, size_t n);" % t)
    H += ["", "/* (rp_custom.c) a UI page's dirty texels in bytes */",
          "static inline uint64_t rp_ui_page_bytes(const MkwUiPage *s) {",
          "    return rpb_mul(rpb_mul(s->dirty[2], s->dirty[3]), s->format == MKW_UI_FORMAT_R8 ? 1 : 4);", "}", ""]
    H += ["/* the ops' names, for the log (rpx_counts) */",
          "extern const char *const rp_op_names[RP_OPS];", "extern const char *const rp_cb_names[RP_CBS];", ""]
    H += ["#ifdef __cplusplus", "}", "#endif", "", "#endif", ""]

    C = [head, "/* Included by host/rp_game.c (RP_GEN_GAME: the game's side) and gpu/proc/rp_stub.c (RP_GEN_RENDER: the",
         "   renderer's side); the checks build both into one program. What each member's shape means:",
         "   scripts/gen_rp_calls.py. */",
         "#include <stddef.h>", "#include <stdlib.h>", "#include <string.h>", "", "#include \"rp_calls_gen.h\"", "#include \"rp_custom.h\"", "",
         "#ifndef RP_GEN_BLOBS_DONE", "#define RP_GEN_BLOBS_DONE"]
    C += emit_blobs()
    C += ["#endif", ""]
    C += ["#ifndef RP_GEN_NAMES_DONE", "#define RP_GEN_NAMES_DONE",
          # (each name at its op's own index: an op added to the enum, and not here, leaves a hole, not a shift)
          "const char *const rp_op_names[RP_OPS] = {[RP_OP_PUT] = \"put\", [RP_OP_GET] = \"get\", [RP_OP_INIT] = \"init\", "
          "[RP_OP_CLOSE_ASKED] = \"close_asked\", [RP_OP_TEXTURE_DECODE] = \"texture_decode\", [RP_OP_BATCH] = \"batch\", "
          "[RP_OP_PAGES] = \"pages\", [RP_OP_EVENT_SIGNAL_A] = \"event_signal_one_way\", "
          + ", ".join('[%s] = "%s"' % (m.op, m.name) for m in calls) + "};",
          "const char *const rp_cb_names[RP_CBS] = {[RP_OP_PUT] = \"put\", [RP_OP_GET] = \"get\", "
          "[RP_CB_SHOT_DONE] = \"shot_done\", [RP_CB_TRIAL_APPLY] = \"trial_apply\", "
          + ", ".join('[%s] = "%s"' % (m.op, m.name) for m in cbs) + "};", "#endif", ""]

    # the game's side: the proxy renderer, and the callbacks it serves
    C += ["#ifdef RP_GEN_GAME", "", "/* ---- the game: MkwVkRenderer over the transport ---- */"]
    for m in calls:
        if m.crossing == "T" and not m.custom:
            C += emit_proxy(m, "game") + [""]
        elif m.crossing == "A":
            C += emit_post(m) + [""]
    C.append("void rp_gen_game_renderer(MkwVkRenderer *t) {")
    C.append("    t->version = MKWVK_API_VERSION;")
    for m in calls:
        fn = ("rpw_" if m.name in WRAPPED else "rpx_" if m.crossing in ("T", "A") and not m.custom else "rpg_") + m.name
        C.append("    t->%s = %s;" % (m.name, fn))
    C.append("}")
    C += ["", "/* ---- the game: the callbacks it serves ---- */"]
    for m in cbs:
        if m.crossing == "T" and not m.custom:
            C += emit_serve(m, "game") + [""]
    for m in cbs:
        if m.crossing == "T":
            C.append("static int rps_%s(void *u, const rp_msg *in, rp_msg *out) { return rpx_serve(u, in, out, rpd_%s); }" % (m.name, m.name))
            C.append("static int rpk_%s(const rp_msg *in) { return rpx_check(in, rpd_%s); }" % (m.name, m.name))
    C.append("const rp_op rp_gen_game_ops[RP_CBS] = {")
    C.append("    [RP_OP_PUT] = {rpx_op_put, NULL, RP_SLOT_PAYLOAD},")
    C.append("    [RP_OP_GET] = {rpx_op_get, NULL, 0},")
    C.append("    [RP_CB_SHOT_DONE] = {rpc_shot_done, rpc_shot_done_check, RP_SLOT_PAYLOAD},")
    C.append("    [RP_CB_TRIAL_APPLY] = {rpc_trial_apply, rpc_trial_apply_check, RP_SLOT_PAYLOAD},")
    for m in cbs:
        if m.crossing == "T":
            C.append("    [%s] = {rps_%s, rpk_%s, RP_SLOT_PAYLOAD}," % (m.op, m.name, m.name))
    C += ["};", "", "#endif /* RP_GEN_GAME */", ""]

    # the renderer's side: the proxy host, and the calls it serves
    C += ["#ifdef RP_GEN_RENDER", "", "/* ---- the renderer: MkwVkHost over the transport ---- */"]
    for m in cbs:
        if m.crossing == "T" and not m.custom:
            C += emit_proxy(m, "render") + [""]
    C.append("void rp_gen_render_host(MkwVkHost *t) {")
    C.append("    t->version = MKWVK_API_VERSION;")
    for m in cbs:
        fn = ("rpw_" if m.name in WRAPPED else "rpx_" if m.crossing == "T" and not m.custom else "rpr_") + m.name
        C.append("    t->%s = %s;" % (m.name, fn))
    C.append("}")
    C += ["", "/* ---- the renderer: the calls it serves ---- */"]
    for m in calls:
        if m.crossing in ("T", "A") and not m.custom:
            C += emit_serve(m, "render") + [""]
    for m in calls:
        if m.crossing in ("T", "A"):
            C.append("static int rps_%s(void *u, const rp_msg *in, rp_msg *out) { return rpx_serve(u, in, out, rpd_%s); }" % (m.name, m.name))
            C.append("static int rpk_%s(const rp_msg *in) { return rpx_check(in, rpd_%s); }" % (m.name, m.name))
    C.append("/* the one-way calls a batch may hold (RP_OP_BATCH): their decoders */")
    C.append("const rpx_fn rp_gen_async[RP_OPS] = {")
    C.append("    [RP_OP_PAGES] = rpd_pages,")
    C.append("    [RP_OP_EVENT_SIGNAL_A] = rpd_event_signal_a,")
    for m in calls:
        if m.crossing == "A":
            C.append("    [%s] = rpd_%s," % (m.op, m.name))
    C.append("};")
    C.append("const rp_op rp_gen_render_ops[RP_OPS] = {")
    C.append("    [RP_OP_PUT] = {rpx_op_put, NULL, RP_SLOT_PAYLOAD},")
    C.append("    [RP_OP_GET] = {rpx_op_get, NULL, 0},")
    C.append("    [RP_OP_INIT] = {rps_init, rpk_init, RP_SLOT_PAYLOAD},")
    C.append("    [RP_OP_CLOSE_ASKED] = {rps_close_asked, rpk_close_asked, RP_SLOT_PAYLOAD},")
    C.append("    [RP_OP_TEXTURE_DECODE] = {rps_texture_decode, rpk_texture_decode, RP_SLOT_PAYLOAD},")
    C.append("    [RP_OP_BATCH] = {rps_batch, rpk_batch, RP_SLOT_PAYLOAD},")
    for m in calls:
        if m.crossing in ("T", "A"):
            C.append("    [%s] = {rps_%s, rpk_%s, RP_SLOT_PAYLOAD}," % (m.op, m.name, m.name))
    C += ["};", "", "#endif /* RP_GEN_RENDER */", ""]
    check_max_lens(C)

    # the declarations the hand-written halves fill (rp_custom.h includes this part)
    D = ["/* (generated) what gpu/proc/rp_custom.c and the sides' own files write by hand */"]
    for m in calls:
        if m.name in WRAPPED:
            D.append(proto(m, "rpw_" + m.name, static=False) + ";")
        if m.crossing not in ("T", "A") or m.custom:
            D.append(proto(m, "rpg_" + m.name, static=False) + ";")
        if m.crossing == "T" and m.custom:
            D.append("int rpd_%s(void *user, rp_rd *in, rp_wr *out, int run);" % m.name)
    for m in cbs:
        if m.name in WRAPPED:
            D.append(proto(m, "rpw_" + m.name, static=False) + ";")
        if m.crossing != "T" or m.custom:
            D.append(proto(m, "rpr_" + m.name, static=False) + ";")
        if m.crossing == "T" and m.custom:
            D.append("int rpd_%s(void *user, rp_rd *in, rp_wr *out, int run);" % m.name)
    H = H[:-6] + ["#if defined(RP_GEN_GAME) || defined(RP_GEN_RENDER) || defined(RP_GEN_DECLS)"] + D + ["#endif", ""] + H[-6:]
    return "\n".join(H), "\n".join(C)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    h, c = generate(DEF.read_text(encoding="utf-8"))
    if a.check:
        stale = [p for p, text in ((OUT_H, h), (OUT_C, c)) if not p.exists() or p.read_text(encoding="utf-8") != text]
        if stale:
            print("not current (python -I scripts/gen_rp_calls.py): " + ", ".join(str(p.relative_to(ROOT)) for p in stale))
            return 1
        print("current: %s, %s" % (OUT_H.relative_to(ROOT), OUT_C.relative_to(ROOT)))
        return 0
    OUT_H.write_text(h, encoding="utf-8", newline="\n")
    OUT_C.write_text(c, encoding="utf-8", newline="\n")
    print("wrote %s, %s" % (OUT_H.relative_to(ROOT), OUT_C.relative_to(ROOT)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
