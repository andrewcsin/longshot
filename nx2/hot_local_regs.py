"""(longshot) A64_LOCAL_FUNCS=hot: guest registers as C locals only in the hot list's structurally simple functions.

nx2/guest_locals.py gives locals (registers and flags) to every function nx2/ran_funcs.txt names. This experiment
gives them instead to a function of the lift's hot list (A64_HOT_FUNCS, the one make_game.py hands the
lift), registers only (the flags stay in the context: guest_locals.local_flags answers off with A64_LOCAL_FUNCS=hot
and A64_LOCAL_FLAGS unset), and only where its control flow is plain enough that nothing outside the function can see
the context while its registers are locals:

  - configure(), after discovery and before chunks.write: every function joins Lifter.no_local (and is written as
    without locals) unless it is on the hot list, starts a function of the image's unwind metadata (no metadata: no
    function qualifies), is no setjmp owner, return or jump function, no PLT stub, starts at its lowest address, has no
    C spliced after an instruction (Lifter.after) and no other entry inside it, holds only plain kinds of instruction
    (no indirect branch or call), calls only lifted functions with unwind metadata that are neither hooked nor setjmp's,
    and branches only inside itself or to such a function. Only the standalone lift (the game's) reads the list;
    another lift gets no locals.
  - emit_function, as each function is written: one whose instructions call anything but the kit's plain value and
    memory helpers (a64_lift.MG_PLAIN), set flags, or touch the context as a whole joins no_local too.

The game's patches are asked as in every lift with locals: guest_locals.install(touched) keeps a function the patches
would change in the context. Unset, nothing here is installed and the lift is as without it. A lift-time switch: the
lift key holds A64_LOCAL_FUNCS and the hot list's contents (nx2/make_game.py lift_key).
"""
import re

import a64_lift
import guest_locals

_installed = False
JUMP_NAMES = frozenset(a64_lift.Lifter.SETJMP_NAMES + ("longjmp", "_longjmp", "sigsetjmp", "siglongjmp"))
KINDS = frozenset(("op", "b", "bcond", "cbz", "tbz", "bl", "ret", "svc", "trap", "isb", "ic"))
# (the plain helpers that take the context as their first argument: guest loads and stores, the float helpers)
CONTEXT_ARG = re.compile(r"\b(?:recomp_(?:load|ldp|store|stp)(?:8|16|32|64)(?:_sp)?|"
                         r"a64_(?:v?fpx_\w+|fcmp32|fcmp64|vfcmp))\(\s*c\s*,")
OPAQUE_CONTEXT = re.compile(r"(?<![\w>.])c\b(?!\s*->)")


def configure(lifter, *, native):
    """Every function but the hot, structurally plain ones into lifter.no_local; returns how many may have locals.
    native: the standalone lift (the game's), the only one whose hot list is read"""
    if a64_lift.local_flags():
        raise SystemExit("A64_LOCAL_FUNCS=hot needs the flags in the context: leave A64_LOCAL_FLAGS unset or set it to 0")
    if not a64_lift.local_regs():
        return 0
    hot = a64_lift.hot_functions() if native else set()
    owners = getattr(lifter, "setjmp_owner", {})
    sensitive = set(owners) | {pc for rets in owners.values() for pc in rets}
    sensitive |= {e for e, name in lifter.names.items() if name in JUMP_NAMES}
    canonical = set(getattr(lifter.img, "eh_starts", ()) or ())
    eligible = 0
    for e, (body, _) in lifter.funcs.items():
        # (nx2/lift_fixes.py's goto to an entry above the first block passes over the locals' loads; a setjmp return is
        # an entry walked inside its owner's body, without the dirty-register flow of a function of its own)
        unsafe = (lifter.fname(e) not in hot or e not in canonical or e in sensitive or e in lifter.plt
                  or not body or min(body) != e
                  or any(pc in lifter.after or (pc != e and pc in lifter.entries) for pc in body))
        if not unsafe:
            for k, _ in body.values():
                if k[0] not in KINDS:
                    unsafe = True
                    break
                if k[0] == "bl":
                    target = lifter.callee(k[1])
                    if (target in sensitive or target in lifter.hooks or target not in lifter.funcs
                            or target not in canonical):
                        unsafe = True
                        break
                elif k[0] in ("b", "bcond", "cbz", "tbz") and k[1] not in body and k[1] not in canonical:
                    unsafe = True
                    break
        if unsafe:
            lifter.no_local.add(e)
        elif e not in lifter.no_local:
            eligible += 1
    return eligible


def plain_ops(body, texts):
    """whether every instruction's C uses only the kit's plain helpers, sets no flag and names the context only
    through a register (c->x[n]) or as a plain helper's first argument"""
    for pc, (k, word) in body.items():
        if k[0] != "op":
            continue
        text, flags = texts[(word, pc) if a64_lift.pc_relative(word) else word]
        if flags or "c->x" in a64_lift.REG_REF.sub("", text):
            return False
        if any(not a64_lift.MG_PLAIN.fullmatch(name) for name in a64_lift.MG_CALL.findall(text)):
            return False
        if OPAQUE_CONTEXT.search(CONTEXT_ARG.sub("", text)):
            return False
    return True


def install():
    """emit_function wrapped (once; nx2/lift.py, with A64_LOCAL_FUNCS=hot, after guest_locals' wrappers): a function
    whose instructions are not plain (plain_ops) keeps its registers in the context"""
    global _installed
    if _installed:
        return
    _installed = True
    base = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        if not guest_locals.hot_only() or not a64_lift.local_regs() or e in self.no_local:
            return base(self, e, texts)
        if not plain_ops(self.funcs[e][0], texts):
            self.no_local.add(e)
            return base(self, e, texts)
        kept = self.stats["locals_kept_for_patches"]   # (guest_locals' count of the functions a patch kept in the context)
        out = base(self, e, texts)
        if self.stats["locals_kept_for_patches"] == kept:
            self.stats["hot_local_functions"] += 1
        return out

    a64_lift.Lifter.emit_function = emit_function
