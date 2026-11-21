"""Game-free coverage of nx2/oot_patches.py's patch_vfx (HOS_NATIVE_VFX: host/oot_vfx.c), on lifted text made up here in
the lift's shape (nothing from the game):
- the hooks first in f_81281850, f_81260600, f_812eed00, f_812ef8c0 and f_8127a980, with their declarations, once each;
- the block in main's form, inside a fast-float region (nx2/fastfp.py: the registers saved, the fast path's goto to the
  region's own label, the undo, the exact statements): accepted, its saves and undo not counted as reads; a goto out of
  the cut or unbalanced braces refused;
- f_8128b800 likewise with vfx_lifted_block_8128ba20 (the lines between the statements calling f_8003c3e0 and
  f_812618c0), and both cuts refused when they read a register the host does not set before it runs them;
- f_8125f0e0: its hook first in it, handed vfx_lifted_rows_8125f840, a function declared above and put after it (so
  nx2/guest_locals.py's check_patched counts it as the patched function's, not the one before) that holds the lines
  between the statement calling f_81260460 and the following "goto L_8125ff28;" (the matrix block), word for word;
  nothing done to f_8125f0e0 when those lines are not straight-line code (a label, a branch, a return, a call of a
  guest function, a poll, x29 / x30 / SP) or the call is not there exactly once;
- a second run changes nothing (a lift patched again), and touches() says the functions are patched (so
  nx2/guest_locals.py keeps their registers in the context, which the hooks read);
- text without the functions is left alone;
- host/oot_vfx.c's switch read (vfx_mode, cut from the file as it is and built with gpu/vk/compat/longshot_env.h):
  unset or 1 on, 0 or off off (every call lifted, as on main), check the check mode.

python -I -B tests/test_oot_vfx_patch.py
"""
import ast
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

RUN_ALL_ARGS = []

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches as P
import exefs_patches
import image

HEADER = '#include "a64.h"\n'


def fn(addr, body):
    return P.VFX_HEAD % addr + body + "}\n"


GRAVITY = fn("81281850", "    c->x[19] = c->x[0];\n    return;\n")
DRAW = fn("81260600", "    c->x[20] = c->x[0];\n    return;\n")
CREATE = fn("812eed00", "    c->x[19] = c->x[1];\n    return;\n")
ENTRIES = fn("812ef8c0", "    c->x[19] = c->x[0];\n    return;\n")
VELOCITY = fn("8127a980", "    c->x[20] = c->x[2];\n    return;\n")
BLOCK = ("    { uint64_t _b=c->x[24]; int64_t _o=32; c->x[8]=recomp_load64(c,_b+_o); }\n"
         "    {uint64_t _a=1,_b=2,_v=0;_v=a64_fpx_hot_fma32_fma32(c,_a,_b,_a);a64_vset64(c->vreg[0],_v);}\n"
         "    { recomp_stp64_sp(c,(c->x[20]+2720ULL),c->vreg[0][0],c->vreg[0][1]); }\n")
# (the same block in main's form: a fast-float region around it)
FFBLOCK = ("{ if (A64_FF_ON(c)) { const uint64_t _ffx8 = c->x[8]; const uint64_t _ffv00 = c->vreg[0][0], _ffv01 = c->vreg[0][1]; "
           "const uint64_t _ffsr = c->fpsr; const unsigned _ffm = a64_ff_begin(c);\n"
           "    { uint64_t _b=c->x[24]; int64_t _o=32; c->x[8]=recomp_load64(c,_b+_o); }\n"
           "    { { uint64_t _v=recomp_load32(c,(c->x[20]+1352ULL)); a64_vset64(c->vreg[0],_v); } }\n"
           "    a64_ff_vsub32(c,c->vreg[0],c->vreg[0],c->vreg[0],4);\n"
           "    { recomp_stp64_sp(c,(c->x[20]+2720ULL),c->vreg[0][0],c->vreg[0][1]); }\n"
           "if (RECOMP_LIKELY(a64_ff_end(c, _ffm))) goto L_ff_8125f88c;\n"
           "c->x[8] = _ffx8; c->vreg[0][0] = _ffv00; c->vreg[0][1] = _ffv01; c->fpsr = _ffsr; }\n" + BLOCK +
           "L_ff_8125f88c:; }\n")
EBLOCK = ("    { uint64_t _b=c->x[31]; int64_t _o=0; c->x[8]=recomp_load64(c,_b+_o); }\n"
          "    { uint64_t _r = c->x[19] + c->x[23]; c->x[9] = _r; }\n"
          "    { uint32_t _n[4]; memcpy(_n,c->vreg[0],16); memcpy(_n,c->vreg[1],4); memcpy(_n,c->vreg[2],4); "
          "memcpy(_n,c->vreg[9],4); memcpy(_n,c->vreg[10],4); memcpy(_n,c->vreg[11],4); a64_vst16(c->vreg[4],_n); }\n"
          "    { recomp_stp64_sp(c,(c->x[31]+112ULL),c->vreg[4][0],c->vreg[4][1]); }\n"
          "    { uint64_t _r = ((uint64_t)0 | ((c->x[19]) << 0)); c->x[1] = _r; }\n")
EMISSION = (P.VFX_EMISSION +
            "c->x[30] = 0x8128ba20ULL; f_8003c3e0(c);\n" + EBLOCK +
            "c->x[30] = 0x8128bc5cULL; f_812618c0(c);\n"
            "    return;\n"
            "}\n")
EMITTER = (P.VFX_EMITTER +
           "    c->x[19] = c->x[1];\n"
           "c->x[30] = 0x8125f840ULL; f_81260460(c);\n" + BLOCK +
           "goto L_8125ff28;\n"
           "L_8125fc7c:;\n"
           "    c->x[8] = c->x[24];\n"
           "L_8125ff28:;\n"
           "c->x[30] = 0x8125ff2cULL; f_85106370(c);\n"
           "    return;\n"
           "}\n")


class PatchVfxTests(unittest.TestCase):
    def test_all_places(self):
        src = HEADER + GRAVITY + DRAW + CREATE + ENTRIES + VELOCITY + EMISSION + EMITTER
        out, n = P.patch_vfx(src)
        self.assertEqual(n, len(P.VFX_FUNCS) + len(P.VFX_CUTS))
        for a in P.VFX_FUNCS:
            self.assertEqual(out.count(P.VFX_CALL % (a, a)), 1)
            self.assertIn(P.VFX_HEAD % a + P.VFX_CALL % (a, a), out)   # (first in the function)
        self.assertEqual(out.count(P.VFX_EMITTER_CALL), 1)
        self.assertIn(P.VFX_EMITTER + P.VFX_EMITTER_CALL, out)
        self.assertIn("\n}\n\n" + P.VFX_ROWS_HEAD + BLOCK + "}", out)   # (the block's lines, after the function)
        self.assertLess(out.index(P.VFX_EMITTER), out.index(P.VFX_ROWS_HEAD))
        self.assertLess(out.index("static void vfx_lifted_rows_8125f840(Ctx *__restrict A64_NOESC c);"), out.index(P.VFX_EMITTER))
        self.assertIn("f_81260460(c);\n" + BLOCK + "goto L_8125ff28;\n", out)     # (and still in it)
        self.assertIn(P.VFX_EMISSION + P.VFX_EMISSION_CALL, out)
        self.assertIn("\n}\n\n" + P.VFX_EMISSION_HEAD + EBLOCK + "}", out)
        self.assertLess(out.index(P.VFX_EMISSION), out.index(P.VFX_EMISSION_HEAD))
        for decl in ("extern int hos_vfx_81281850(Ctx *A64_NOESC c, A64Fn lifted);",
                     "extern int hos_vfx_81260600(Ctx *A64_NOESC c, A64Fn lifted);",
                     "extern int hos_vfx_812eed00(Ctx *A64_NOESC c, A64Fn lifted);",
                     "extern int hos_vfx_812ef8c0(Ctx *A64_NOESC c, A64Fn lifted);",
                     "extern int hos_vfx_8127a980(Ctx *A64_NOESC c, A64Fn lifted);",
                     "extern int hos_vfx_8125f0e0(Ctx *A64_NOESC c, A64Fn lifted, A64Fn rows);",
                     "extern int hos_vfx_8128b800(Ctx *A64_NOESC c, A64Fn lifted, A64Fn block);"):
            self.assertEqual(out.count(decl), 1, decl)
        self.assertNotIn("(Ctx *c, A64Fn", out)   # (every hook declared noescape)
        for a in P.VFX_FUNCS + ("8125f0e0", "8128b800"):   # (each hooked function declared before the hooks that pass it)
            decl = "void f_%s(Ctx *__restrict A64_NOESC c);" % a
            self.assertEqual(out.count(decl), 1, decl)
            self.assertLess(out.index(decl), out.index(P.VFX_HEAD % a))
        self.assertLess(out.index("extern int hos_vfx_8125f0e0"), out.index(P.VFX_ROWS_HEAD))
        again, n2 = P.patch_vfx(out)
        self.assertEqual(again, out)
        self.assertEqual(n2, n)

    def test_cut_rules(self):
        self.assertEqual(P.vfx_cut_rows(EMITTER), BLOCK)
        bad = {"a label": "L_8125f900:;\n", "a branch": "if (c->z) { goto L_8125f900; }\n", "a return": "    return;\n",
               "a call": "c->x[30] = 0x8125f900ULL; f_81200000(c);\n", "a table call": "{ A64_ICALL(c, c->x[8]); }\n",
               "a poll": "A64_POLL(c);\n", "x30": "    c->x[30] = 1;\n", "SP": "    c->x[31] -= 16;\n", "x29": "    c->x[29] = 0;\n"}
        for what, line in bad.items():
            text = EMITTER.replace(BLOCK, BLOCK + line)
            self.assertIsNone(P.vfx_cut_rows(text), what)
            self.assertIsNone(P.patch_vfx(HEADER + text), what)   # (the emitter alone: nothing done)
        twice = EMITTER.replace("    c->x[19] = c->x[1];\n", "c->x[30] = 0x8125f000ULL; f_81260460(c);\n")
        self.assertIsNone(P.vfx_cut_rows(twice))
        for missing in ("f_81260460(c);", "goto L_8125ff28;\n"):
            self.assertIsNone(P.patch_vfx(HEADER + EMITTER.replace(missing, "")), missing)
        self.assertIsNone(P.vfx_cut_rows(EMITTER.replace(BLOCK, "")))   # (no block: nothing to hand over)
        # main's form: the fast-float region around the block
        ff = EMITTER.replace(BLOCK, FFBLOCK)
        self.assertEqual(P.vfx_cut_rows(ff), FFBLOCK)
        self.assertEqual(P.vfx_cut_reads(FFBLOCK), {"x20", "x24"})
        fast_only = FFBLOCK.replace("if (RECOMP_LIKELY", "    c->x[9] = 1;\nif (RECOMP_LIKELY")
        fast_only = fast_only.replace("L_ff_8125f88c:; }", "    c->x[8] = c->x[9];\nL_ff_8125f88c:; }")
        self.assertIsNone(P.vfx_cut_rows(EMITTER.replace(BLOCK, fast_only)))
        self.assertIsNone(P.vfx_cut_rows(ff.replace("goto L_ff_8125f88c;", "goto L_ff_8125f000;")))   # (a label not in it)
        self.assertIsNone(P.vfx_cut_rows(ff.replace("L_ff_8125f88c:; }", "L_ff_8125f88c:;")))         # (braces)
        self.assertIsNone(P.vfx_cut_rows(ff.replace("a64_ff_vsub32(c,c->vreg[0],c->vreg[0],c->vreg[0],4);",
                                                    "a64_ff_vsub32(c,c->vreg[0],c->vreg[5],c->vreg[0],4);")))   # (v5 read)
        out, n = P.patch_vfx(HEADER + ff)
        self.assertIn(P.VFX_EMITTER + P.VFX_EMITTER_CALL, out)
        self.assertIn("\n}\n\n" + P.VFX_ROWS_HEAD + FFBLOCK + "}", out)
        # the registers read: one the host does not set refuses the cut (both routines)
        self.assertIsNone(P.vfx_cut_rows(EMITTER.replace(BLOCK, BLOCK + "    { c->x[9] = c->x[21]; }\n")))
        self.assertIsNone(P.vfx_cut_rows(EMITTER.replace(BLOCK, BLOCK + "    { c->x[9] = c->vreg[3][0]; }\n")))
        self.assertEqual(P.vfx_cut_emission(EMISSION), EBLOCK)
        self.assertEqual(P.vfx_cut_reads(EBLOCK), P.VFX_CUT_READS["8128b800"])
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, EBLOCK + "    { c->x[9] = c->x[20]; }\n")))
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, EBLOCK + "    c->x[31] -= 16;\n")))   # (SP written)
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, EBLOCK + "c->x[30] = 1ULL; f_81200000(c);\n")))
        # main's regions since they span guest stores save and put back SP: the undo from SP's own save is no write of
        # the block's; a write of SP in the region, or a register put back from another's save, still refuses the cut
        effb = ("{ if (A64_FF_ON(c)) { const uint64_t _ffx8 = c->x[8]; const uint64_t _ffx31 = c->x[31]; "
                "const uint64_t _ffsr = c->fpsr; const unsigned _ffm = a64_ff_begin(c);\n" + EBLOCK +
                "if (RECOMP_LIKELY(a64_ff_end(c, _ffm))) goto L_ff_8128ba20;\n"
                "c->x[8] = _ffx8; c->x[31] = _ffx31; c->fpsr = _ffsr; }\n" + EBLOCK + "L_ff_8128ba20:; }\n")
        self.assertEqual(P.vfx_cut_emission(EMISSION.replace(EBLOCK, effb)), effb)
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, effb.replace(
            "if (RECOMP_LIKELY", "    c->x[31] -= 16;\nif (RECOMP_LIKELY"))))
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, effb.replace("c->x[31] = _ffx31;", "c->x[31] = _ffx8;"))))
        # neither block may use the flags (the host does not set them before it runs one)
        self.assertIsNone(P.vfx_cut_emission(EMISSION.replace(EBLOCK, EBLOCK + "    { c->x[9] = c->z ? c->x[19] : 0; }\n")))
        self.assertIsNone(P.vfx_cut_rows(EMITTER.replace(BLOCK, BLOCK + "    { c->n = 0; }\n")))

    def test_touches(self):
        for text in (GRAVITY, DRAW, CREATE, ENTRIES, VELOCITY, EMISSION, EMITTER):
            self.assertTrue(P.touches(text))
        self.assertFalse(P.touches(fn("81281854", "    return;\n")))

    def test_other_text(self):
        self.assertIsNone(P.patch_vfx(HEADER + fn("80000000", "    return;\n")))

    def test_patch_file_reports(self):
        out, counts, lines = P.patch_file(HEADER + GRAVITY + DRAW + CREATE + ENTRIES + VELOCITY + EMISSION + EMITTER, "code_x.c", True)
        self.assertIn(P.VFX_EMITTER_CALL, out)
        self.assertEqual(counts["particle hooks"], len(P.VFX_FUNCS) + len(P.VFX_CUTS))
        self.assertTrue(any("particle routines" in l for l in lines))

    def test_exefs_patched_input_has_no_vfx_hooks(self):
        src = HEADER + GRAVITY + DRAW + CREATE + ENTRIES + VELOCITY + EMISSION + EMITTER
        def module():
            return SimpleNamespace(name="main", image=bytearray(16),
                                   segments=[(0, 8, "text"), (8, 8, "rodata"), (16, 0, "data")],
                                   bss_size=0, symbols=[], code_range=lambda: (0, 8))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "patches.json"
            path.write_text(json.dumps([{"kind": "code", "mod": "synthetic", "file": "test", "writes": [[0, 1]]}]), encoding="utf-8")
            mod = module()
            with (mock.patch.object(image.nso, "load_exefs", return_value=[mod]),
                  mock.patch.dict("os.environ", {exefs_patches.ENV: str(path)}),
                  mock.patch.object(image.EdenImage, "_relocate"),
                  mock.patch.object(image.EdenImage, "_entries"),
                  mock.patch.object(image.EdenImage, "symbol_names", return_value={})):
                img = image.EdenImage("synthetic")
            self.assertEqual(mod.image[0], 1)
            self.assertEqual(img.exefs_patch_bytes, 1)
            with (mock.patch.object(image.nso, "load_exefs", return_value=[module()]),
                  mock.patch.dict("os.environ", {exefs_patches.ENV: ""}),
                  mock.patch.object(image.EdenImage, "_relocate"),
                  mock.patch.object(image.EdenImage, "_entries"),
                  mock.patch.object(image.EdenImage, "symbol_names", return_value={})):
                clean_img = image.EdenImage("synthetic")
            self.assertEqual(clean_img.exefs_patch_bytes, 0)
        tree = ast.parse((ROOT / "nx2" / "lift.py").read_text(encoding="utf-8"))
        edit = next(n for n in ast.walk(tree) if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute)
                    and isinstance(n.func.value, ast.Name) and n.func.value.id == "chunks" and n.func.attr == "edit_c")
        gate = next(k.value for k in edit.keywords if k.arg == "vfx_allowed")
        gate = compile(ast.Expression(gate), "lift gate", "eval")
        def allowed():
            return eval(gate, {"img": img, "oot_patches": P})
        out, counts, _ = P.patch_file(src, "code_x.c", True, vfx_allowed=allowed())
        self.assertNotIn("hos_vfx_", out)
        self.assertEqual(counts["particle hooks"], 0)
        img = clean_img
        out, counts, _ = P.patch_file(src, "code_x.c", True, vfx_allowed=allowed())
        self.assertIn("hos_vfx_", out)
        self.assertEqual(counts["particle hooks"], len(P.VFX_FUNCS) + len(P.VFX_CUTS))


MODE_FIXTURE = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
static void hos_log(const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); fputc('\n', stderr); }
@CUT@
int main(void) { printf("%d\n", vfx_mode()); return 0; }
'''


class SwitchRead(unittest.TestCase):
    """HOS_NATIVE_VFX as host/oot_vfx.c reads it: on by default (docs/dev/standards.md, "Switches")."""

    def test_mode(self):
        text = (ROOT / "host" / "oot_vfx.c").read_text(encoding="utf-8")
        start = text.index("enum { VFX_MODE_OFF, VFX_MODE_ON, VFX_MODE_CHECK };")
        end = text.index("}\n", text.index("static inline int vfx_mode(void) {")) + 2
        cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
        if not cc:
            self.skipTest("no C compiler")
        with tempfile.TemporaryDirectory() as d:
            src, exe = os.path.join(d, "mode.c"), os.path.join(d, "mode.exe" if os.name == "nt" else "mode")
            with open(src, "w", encoding="utf-8") as f:
                f.write(MODE_FIXTURE.replace("@CUT@", text[start:end]))
            subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-include",
                            str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), src, "-o", exe], check=True)
            env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_VFX"}
            # (0 off: every call lifted, as on main; 1 on; 2 check)
            for value, mode in ((None, 1), ("0", 0), ("off", 0), ("1", 1), ("check", 2)):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_VFX=value)
                r = subprocess.run([exe], env=run_env, capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout.strip()), (0, str(mode)), "HOS_NATIVE_VFX=%s" % value)
                if value is None:
                    self.assertIn("on by default", r.stderr)


if __name__ == "__main__":
    unittest.main()
