"""(longshot) The lifter's emit_function, with the points where Longshot adds to it, outside the vendored kit.

a64-kit's Lifter.emit_function writes one function's C. Longshot adds to that in six places:
  - nx2/fastfp.py gathers runs of float instructions inside the per-instruction loop and writes each as a fast float region;
  - nx2/lift_fixes.py makes a function whose code lies below its entry start at its entry: a label there, a goto after the head;
  - nx2/entry_hooks.py puts a host hook's call first in a function, after the head;
  - nx2/poll.py puts an interrupt poll before every goto back to an earlier label, a pass over the function's text;
  - nx2/guest_locals.py gives a function's registers and flags C locals, or keeps them in the context for a function the
    game's patches or the host's spliced C read there; such a function reads its instructions' context-flag texts too.
Each used to replace or wrap the method when nx2/lift.py imported it (fastfp with a full copy of it), so what the lift wrote
depended on the order of those imports. Here there is one copy of the kit's method, emit_function below: the kit's with the run
gathering added, each added line tagged "# (emit)", taken at a64-kit's tree-sha256 KIT_TREE (its PROVENANCE.md).
tests/test_lift_emit.py checks that the copy without its tagged lines is the kit's method, and that the kit's tree is still that
one: an a64-kit refresh fails it until the copy follows.

The modules register into it, and the order their additions go in is written here, not left to the order they are installed in:
  - runs (set_runs): one gatherer, nx2/fastfp.py's. Its begin(lifter, entry) says whether a function's runs are gathered (None:
    not), joins(state, text, dead) whether an instruction joins the run, region(lifter, state, run) the C of a finished run;
  - TEXTS: called with (lifter, entry, texts) before a function is written, in TEXTS_ORDER; it returns the instruction texts
    the function reads (nx2/guest_locals.py's plain: the context-flag ones for a function that keeps the context);
  - START: called with (lifter, entry) before a function is written;
  - HEAD: lines put right after a function's head ("void f_X(Ctx ...) {"), in HEAD_ORDER: entry_hooks' call first, then
    lift_fixes' goto, as the two wrappers left them. A hook returns its line, or None for none. They go in before the
    localize hook declares the register locals after the head, so with local registers the locals are loaded before a
    goto among them (the wrappers put them before the declarations, and the goto jumped over the loads);
  - TEXT: passes over a function's finished text, in TEXT_ORDER;
  - localize (set_localize): one hook, nx2/guest_locals.py's, where the copied method makes the registers and flags locals
    (the kit's localize_regs, which it calls without the function): it is told the function being written.
The copied method reads local_regs and localize_regs through this module's own two functions, asked when it runs, so a module
that sets the kit's defaults after this one is imported (nx2/guest_locals.py) is seen.
install() puts emit in place of the kit's method, once. The lift's new processes (nx2/chunks.py spawn_emit) run nx2/lift.py's
module level again and register the same hooks; fingerprint() is what nx2/chunks.py's _identities compares.
"""
import os

import a64_lift
import a64emit
import hooks
# (the kit's names the copied method reads. nx2/insn.py replaces a64_lift.classify and a64emit.translate, which the method does
# not name, or names through the module)
from a64_lift import COND, SYNC_ALL, SYNC_BACK, SYNC_CALL, SYNC_RELOAD, SYNC_RET, drop_flag_stores, frame_stores, pc_relative

KIT_TREE = "6164061ea8dc7896da53490df9ebc5e43b50faa50c1da61cdf9fc5e207773f7d"   # (a64-kit's tree-sha256 the copy was taken at)

TEXTS_ORDER = ("plain",)                     # (nx2/guest_locals.py)
START_ORDER = ("entry_label",)               # (nx2/lift_fixes.py)
HEAD_ORDER = ("entry_call", "site_entry", "entry_goto")    # (nx2/entry_hooks.py, nx2/hooks.py, nx2/lift_fixes.py)
TEXT_ORDER = ("polls",)                      # (nx2/poll.py)
_ORDERS = {"texts": TEXTS_ORDER, "start": START_ORDER, "head": HEAD_ORDER, "text": TEXT_ORDER}
_hooks = {point: {} for point in _ORDERS}
_lists = {point: [] for point in _ORDERS}
_runs = [None]
_localize = [None]
_current = [None, None]   # (the lifter and the entry of the function emit is writing, for the localize hook)
_frame = {}


def add(point, name, fn):
    """fn at a hook point ("texts", "start", "head" or "text") under name, which that point's order must list; again under
    the same name, it replaces the one before"""
    order = _ORDERS[point]
    if name not in order:
        raise ValueError("emit: %r is not in the %s order %s (nx2/emit.py)" % (name, point, order))
    _hooks[point][name] = fn
    _lists[point][:] = [_hooks[point][n] for n in order if n in _hooks[point]]


def set_runs(gatherer):
    """The run gatherer (nx2/fastfp.py's), or None for none"""
    _runs[0] = gatherer


def set_localize(fn):
    """The localize hook (nx2/guest_locals.py's), or None for the kit's localize_regs: fn(lifter, e, text, local, dirty)
    gives a function's text with its registers and flags made locals, as a64_lift.localize_regs(text, local, dirty) does,
    told which function it is"""
    _localize[0] = fn


def fingerprint():
    """Where the hooks and the gatherer come from, as (module, qualified name), in the order they run"""
    fns = [f for point in ("texts", "start", "head", "text") for f in _lists[point]]
    if _localize[0] is not None:
        fns.append(_localize[0])
    runs = _runs[0]
    if runs is not None:
        fns += [runs.begin, runs.joins, runs.region]
    return [(f.__module__, f.__qualname__) for f in fns]


def local_regs():
    """(a name the copied method reads) a64_lift.local_regs, asked when the method runs: nx2/guest_locals.py sets the lift's
    default there, after this module is imported"""
    return a64_lift.local_regs()


def localize_regs(text, local, dirty):
    """(a name the copied method reads) the localize hook, given the function being written, or the kit's localize_regs"""
    f = _localize[0]
    if f is None:
        return a64_lift.localize_regs(text, local, dirty)
    return f(_current[0], _current[1], text, local, dirty)


def fp_is_frame(text):
    """a64_lift.fp_is_frame, kept by the text: emit_function asks it of every instruction (14 million in a lift of OoT, two
    regex searches each), of far fewer distinct texts"""
    f = _frame.get(text)
    if f is None:
        f = _frame[text] = a64_lift.fp_is_frame(text)
    return f


def emit(self, e, texts):
    """C text of one function, and the set of C names it calls: emit_function's, with the TEXTS, START, LOCALIZE, HEAD and
    TEXT hooks. The head lines go in before the localize hook (or the kit's localize_regs) declares the register locals
    after the head (emit_function puts them in its lines): a goto among them, lift_fixes' to the entry, then comes after
    the locals' loads and does not jump over them. A PLT stub, which emit_function writes and returns before that, gets
    them in its finished text"""
    for f in _lists["texts"]:
        texts = f(self, e, texts)
    for f in _lists["start"]:
        f(self, e)
    self.head_lines = [line for line in (f(self, e) for f in _lists["head"]) if line is not None] or None
    _current[:] = [self, e]
    try:
        text, refs = emit_function(self, e, texts)
    finally:
        _current[:] = [None, None]
    if self.head_lines:   # (not taken: a PLT stub)
        head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % e
        at = text.index(head) + len(head)
        text = text[:at] + "".join(line + "\n" for line in self.head_lines) + text[at:]
        self.head_lines = None
    for f in _lists["text"]:
        text = f(self, e, text)
    return text, refs


# ---- the kit's Lifter.emit_function, with the run gathering (copied at KIT_TREE: see the module's note) ----
def emit_function(self, e, texts):
    """C text of one function, and the set of C names it calls."""
    body, labels = self.funcs[e]
    self.cur = e
    self.refs = set()
    out = ["void f_%08x(Ctx *__restrict A64_NOESC c) {" % e]
    if e in self.names and self.comments:
        out[0] = "/* %s */\n" % self.names[e] + out[0]
    if e in self.plt:   # a PLT stub reached indirectly: x16 = GOT slot, x17 = target, as the stub leaves them
        t, slot = self.plt[e]
        name = self.fname(self.callee(t))
        self.refs.add(name)
        out.append("c->x[16] = 0x%xULL; c->x[17] = 0x%xULL; TAILCALL(%s);\n}" % (slot, t, name))
        return "\n".join(out) + "\n", self.refs
    pcs = sorted(body)
    dead = {} if os.environ.get("A64_KEEP_FLAGS") else self.dead_flags(body, pcs, texts)
    frame = not os.environ.get("A64_MARK_FRAME")
    local = local_regs() and e not in self.no_local
    dirty = self.dirty_regs(body, pcs, texts) if local else None
    # (the run of joinable instructions so far, [(pc, text)], and the gatherer's state for this function: None, no runs)  # (emit)
    runs = _runs[0]  # (emit)
    state = runs.begin(self, e) if runs is not None else None  # (emit)
    joins_run = runs.joins if state is not None else None  # (emit)
    run = []  # (emit)
    sites = getattr(self, "site_after", None) or {}   # (nx2/hooks.py's after sites: C that keeps the locals)  # (emit)
    def flush():  # (emit)
        if run:  # (emit)
            out.append(runs.region(self, state, run))  # (emit)
            del run[:]  # (emit)
    for i, pc in enumerate(pcs):
        self.cur_i = i
        (k, w) = body[pc]
        kind = k[0]
        # (an instruction joins the run when nothing can enter or leave between it and the next: no label, no patch after  # (emit)
        # it, an op a64emit handled, whose text the gatherer takes; what it appends below goes to the run instead)  # (emit)
        joins = False  # (emit)
        if joins_run is not None and kind == "op" and pc not in self.after and pc not in sites and not (pc in labels or (pc == e and e in labels)):  # (emit)
            t, f = texts[(w, pc) if pc_relative(w) else w]  # (emit)
            if not f & (a64emit.UNHANDLED | a64emit.TERMINATOR):  # (emit)
                joins = joins_run(state, t, dead.get(pc, 0))  # (emit)
        if not joins:  # (emit)
            flush()  # (emit)
        mark = len(out)  # (emit)
        if pc in labels or (pc == e and e in labels):
            out.append("L_%08x:;" % pc)
        if self.comments:
            out.append("/* %08x: %08x */" % (pc, w))
        nxt = pc + 4
        falls = True
        if kind == "op":
            text, flags = texts[(w, pc) if pc_relative(w) else w]
            if flags & a64emit.UNHANDLED:
                self.unhandled[w] += 1
                out.append(SYNC_ALL % i + "a64_trap(c, 0x%xULL, 0x%08xu); return;" % (pc, w))
                falls = False
            elif flags & a64emit.TERMINATOR:
                raise SystemExit("a64emit closed a block at %#x (%08x): classify() must handle it" % (pc, w))
            else:
                if frame and not fp_is_frame(text):
                    frame = False
                if pc in dead:
                    text = drop_flag_stores(text, dead[pc])
                    self.stats["dead_flag_stores"] += bin(dead[pc]).count("1")
                out.append(text.rstrip("\n"))
                if pc in self.after:
                    out.append(self.after[pc])
                    self.stats["after_patches"] = self.stats.get("after_patches", 0) + 1
                if pc in sites:  # (emit)
                    out.append(hooks.after_text(self, sites[pc], i))  # (emit)
        elif kind == "b":
            out.append(self.transfer(pc, k[1], labels, body))
            falls = False
        elif kind == "bcond":
            out.append("if %s { %s }" % (COND[k[2]], self.transfer(pc, k[1], labels, body)))
        elif kind == "cbz":
            _, t, rt, sf, nz = k
            v = "0" if rt == 31 else ("c->x[%d]" % rt if sf else "(uint32_t)c->x[%d]" % rt)
            out.append("if (%s %s 0) { %s }" % (v, "!=" if nz else "==", self.transfer(pc, t, labels, body)))
        elif kind == "tbz":
            _, t, rt, bit, nz = k
            v = "0" if rt == 31 else "((c->x[%d] >> %d) & 1)" % (rt, bit)
            out.append("if (%s%s) { %s }" % ("" if nz else "!", v, self.transfer(pc, t, labels, body)))
        elif kind == "bl":
            t = self.callee(k[1])
            if t in self.entries and t in getattr(self, "setjmp_owner", {}):
                # (hookshot) a call of a function that calls __setjmp: this frame takes a host setjmp. A guest
                # longjmp's BR to one of the owner's setjmp return addresses comes back here (host/hos_setjmp.c),
                # with the registers it restored, and runs the owner's code from there, as the owner would.
                # (recomp_sj_setjmp, not __builtin_setjmp: on Win64 clang's frame pointer sits above the frame
                # address the builtin saves, and its longjmp restored rbp to that, so the frame's spill slots
                # were read 128 bytes off: c and _sj came back as garbage)
                rets = (self.setjmp_owner[t] + [0, 0, 0, 0])[:4]
                out.append("c->x[30] = 0x%xULL; %s{ void **_sj = recomp_sj_push(c, 0x%xULL, 0x%xULL, 0x%xULL, 0x%xULL); "
                           "if (recomp_sj_setjmp(_sj) == 0) %s(c); else a64_icall(c, recomp_sj_target(_sj)); "
                           "recomp_sj_pop(_sj); }%s"
                           % (nxt, SYNC_CALL % i, rets[0], rets[1], rets[2], rets[3], self.fname(t), SYNC_BACK % i))
                self.refs.add(self.fname(t))
                self.stats["setjmp_call_sites"] = self.stats.get("setjmp_call_sites", 0) + 1
            elif t in self.entries:
                out.append("c->x[30] = 0x%xULL; %s%s(c);%s" % (nxt, SYNC_CALL % i, self.fname(t), SYNC_BACK % i))
                self.refs.add(self.fname(t))
            else:
                self.stats["bad_target"] += 1
                out.append(SYNC_ALL % i + "a64_trap(c, 0x%xULL, 0x%08xu); return;" % (pc, w))
        elif kind == "blr":
            usual = self.devirt.get(pc)
            if usual in self.entries:
                name = self.fname(self.callee(usual))
                self.refs.add(name)
                self.stats["devirt_sites"] += 1
                out.append("{ uint64_t _t = c->x[%d]; c->x[30] = 0x%xULL; %sif (RECOMP_LIKELY(_t == 0x%xULL)) %s(c); "
                           "else A64_ICALL(c, _t); %s}" % (k[1], nxt, SYNC_CALL % i, usual, name, SYNC_BACK % i))
            else:
                out.append("{ uint64_t _t = c->x[%d]; c->x[30] = 0x%xULL; %sA64_ICALL(c, _t); %s}"
                           % (k[1], nxt, SYNC_CALL % i, SYNC_BACK % i))
        elif kind == "ret":
            out.append(SYNC_RET % i + "return;")
            falls = False
        elif kind == "br":
            targets = self.jt.get(pc)
            if targets:
                cases = " ".join("case 0x%xULL: %s" % (t, self.transfer(pc, t, labels, body))
                                 for t in sorted(set(targets)))
                out.append("switch (c->x[%d]) { %s default: %sA64_IJUMP(c, c->x[%d]); return; }"
                           % (k[1], cases, SYNC_ALL % i, k[1]))
            else:
                self.ijump[pc] += 1
                out.append(SYNC_ALL % i + "A64_IJUMP(c, c->x[%d]); return;" % k[1])
            falls = False
        elif kind == "svc":
            out.append(SYNC_ALL % i + "a64_svc(c, %du);" % k[1] + SYNC_RELOAD % i)
        elif kind == "trap":
            out.append(SYNC_ALL % i + "a64_trap(c, 0x%xULL, 0x%08xu); return;" % (pc, w))
            falls = False
        elif kind == "isb":
            out.append("recomp_barrier();")
        elif kind == "ic":
            out.append("/* ic ivau: no self-modifying code */")
        # (C spliced after an instruction that is not an op, Lifter.after: a conditional branch, a call or an SVC runs it  # (emit)
        # where the instruction falls through to the next; the kit splices only after ops. nx2/hooks.py's "after" sites)  # (emit)
        if kind != "op" and falls and pc in self.after:  # (emit)
            out.append(self.after[pc])  # (emit)
            self.stats["after_patches"] = self.stats.get("after_patches", 0) + 1  # (emit)
        # (a hook site after it, nx2/hooks.py: its marks are this instruction's, so the locals are written back and read  # (emit)
        # again only where its byte is set; after a spliced patch's C, as above for an op)  # (emit)
        if kind != "op" and falls and pc in sites:  # (emit)
            out.append(hooks.after_text(self, sites[pc], i))  # (emit)
        if joins:  # (emit)
            run.extend((pc, t) for t in out[mark:])  # (emit)
            del out[mark:]  # (emit)
        if falls and (i + 1 == len(pcs) or pcs[i + 1] != nxt):  # (emit)
            flush()  # (emit)
        if falls and (i + 1 == len(pcs) or pcs[i + 1] != nxt):
            out.append(self.transfer(pc, nxt, labels, body))
    flush()  # (emit)
    # (emit's head lines right after the head, before localize_regs below declares the register locals there)  # (emit)
    if getattr(self, "head_lines", None):  # (emit)
        out[1:1] = self.head_lines  # (emit)
        self.head_lines = None  # (emit)
    out.append("}")
    text = "\n".join(out)
    if frame:
        text = frame_stores(text)
    return localize_regs(text, local, dirty) + "\n", self.refs


_installed = False


def install():
    """emit in place of the kit's emit_function. Once; each module that registers a hook calls it"""
    global _installed
    if _installed:
        return
    _installed = True
    a64_lift.Lifter.emit_function = emit
