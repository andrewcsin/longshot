"""(longshot) A64_FLAG_FUSE=1: a compare fused with the branch or select that reads it, and ADDS/CMN's V from the overflow
builtin (lift time; off by default).

a64-kit keeps N, Z, C and V as four bytes of the context (rt/a64.h), and suyu's SetFlags (lift/suyu/arm64_to_c.h) writes
them for ADDS/SUBS/CMP/CMN/ANDS/TST/CCMP/CCMN. A B.cond, CSEL or CCMP reads them back as formulas of those bytes. Main has
two answers of its own, which this module leaves to them and builds on:
  - A64_LOCAL_FLAGS (nx2/guest_locals.py): the flags as C locals, so a flag no one reads is never stored, and FCMP's fast
    compare writes its flags in the text (a64_fcmp32k);
  - #1871 (A64_SUB_V, nx2/cmpflags.py, open as this is written): a subtraction's V as N xor (a < b), so a signed condition
    after a SUBS/CMP/CCMP folds to one host compare.
What neither does, and this does:
  - Fused reads. A flag read whose flags come from a SetFlags block earlier in the same straight-line run (no label
    between, nothing else that writes or reads the flags) reads the compare's operands instead: the setter copies them
    to block locals _ffa/_ffb (and _ffk, whether a CCMP compared), the reader tests them, e.g. ((int64_t)_ffa <
    (int64_t)_ffb) for B.LT after a CMP, (_ffa + _ffb == 0) for B.EQ after a CMN. A CCMP's read of a CCMP before it is
    `(_ffk ? <compare> : <the immediate NZCV's answer>)`, a select of a compare and a constant where the flags' formulas
    went through two paths. The dead-flag pass sees no read there (the branch is a cond index whose COND_READS is 0; the
    reader a text with no c->n/z/c/v), so the bytes are stored only where other code reads them.
  - ADDS/CMN (and CCMN) write V with __builtin_add_overflow, one SETO after the ADD, instead of the sign-bit formula
    ((~(a^b)&(a^r))>>63, four instructions), which neither main nor #1871 (subtractions only) changes.
A subtraction's V text is left as it is: suyu's formula, or #1871's form where that is merged; the fused runs recognise
both.

The run from the first setter to the last fused reader is one block, `{ uint64_t _ffa, _ffb; ... }` (it holds no label: the
top level keeps every label, as nx2/split_giants.py needs). The text a b.cond gets is COND[FUSED] (a marker) until this
module's emit_function puts in its condition and closes the block.
No fused site joins one of nx2/fastfp.py's fast float regions (install() wraps its ff_eligible): a region is a straight
run emitted twice in a block of its own, which a fused run's block, closed at a b.cond outside it, would cross. So a run
is fused only where that costs no fast float op: one whose sites would cut a region the switch off makes (ff_regions_off)
into a part with fewer than A64_FASTFP_MIN ops is left as it is (four float ops, a CMP, four more and a B.cond stay one
region of eight; eight, a CMP and eight are two regions of eight, the CMP fused between them).

Exact: the fused conditions and the builtin are AArch64's flag definitions over the same operands (C is NOT borrow for SUB,
carry out for ADD; the W forms on uint32_t). tests/test_flag_fuse.py checks both against the old formulas for every
condition, op and width, and lifted functions with the switch on and off against each other, with and without #1871's
subtraction V.

Not fused: functions that keep their context (Lifter.no_local: with nx2/ran_funcs.txt the ones no play session ran, and
the ones nx2/oot_patches.py names, whose patches anchor on the lift's plain text: they get the kit's text, as without this
module); ADCS/SBCS/ADC/SBC (their own carry text), FCMP/FCCMP (their flags are A64_LOCAL_FLAGS' already) and MRS NZCV (they
read the bytes, which stay stored for them).

From exp/x86-asm-sync (b2c4c7eb, 94e68f79), where it was on by default before main's local flags and #1871 existed; this
port keeps only the parts those lack.
"""
import os
import re

import a64_lift

# (suyu's SetFlags, as arm64_to_c.h writes it, V in any form without a ';' (suyu's formula, #1871's, the builtin): \3 says
# which: C as NOT borrow for a subtraction, carry out for an addition)
SF = re.compile(r"\{ (uint64_t|uint32_t) _fa=[^,;]+,_fb=[^,;]+,_fr=[^,;]+; (?:int(?:64|32)_t _fo; )?c->z=\(_fr==0\); "
                r"c->n=\(int\)\(\(_fr>>(63|31)\)&1\); c->c=\((_fa>=_fb|_fr<_fa)\); c->v=[^;]*; \}")
# (an addition's block as suyu writes it: V from the sign bits, \5 the top bit)
OLD_ADD = re.compile(r"\{ (uint64_t|uint32_t) _fa=([^,;]+),_fb=([^,;]+),_fr=([^,;]+); c->z=\(_fr==0\); "
                     r"c->n=\(int\)\(\(_fr>>(63|31)\)&1\); c->c=\(_fr<_fa\); "
                     r"c->v=\(int\)\(\(\(\(\1\)~\(_fa\^_fb\)&\(_fa\^_fr\)\)>>\5\)&1\); \}")
# CCMP/CCMN: the compare under a condition, else the immediate NZCV
CCMP = re.compile(r"\A(\s*\{ if )(\(.*?\))( \{ [^{}]*)(\{ [^{}]*\})( \} else \{ )c->n=([01]); c->z=([01]); c->c=([01]); "
                  r"c->v=([01]);( \} \}\s*)\Z")
FUSED = len(a64_lift.COND)   # (the cond index of a fused b.cond, set up by install())
MARK = "\x02"
# (the block locals a fused site's text names: every text fuse() rewrites names one. nx2/fastfp.py's own are _ffx3, _ffv20...)
FUSED_LOCAL = re.compile(r"\b_ff[abk]\b")


def enabled():
    return os.environ.get("A64_FLAG_FUSE", "").strip().lower() not in ("", "0", "false", "off", "no")


def add_v(m):
    """an OLD_ADD match with V from __builtin_add_overflow (no ';' inside a store: drop_flag_stores cuts there)"""
    ty, a, b, r, top = m.groups()
    s = "int64_t" if ty == "uint64_t" else "int32_t"
    return ("{ %s _fa=%s,_fb=%s,_fr=%s; %s _fo; c->z=(_fr==0); c->n=(int)((_fr>>%s)&1); c->c=(_fr<_fa); "
            "c->v=__builtin_add_overflow((%s)_fa,(%s)_fb,&_fo); }" % (ty, a, b, r, s, top, s, s))


def native_text(text):
    return OLD_ADD.sub(add_v, text) if "(_fr<_fa)" in text else text


def cond_of(kind, ty, cond):
    """C for AArch64 condition `cond` (0-13) after SetFlags(kind == "sub", _ffa, _ffb) at width ty"""
    w = 64 if ty == "uint64_t" else 32
    s = "int64_t" if w == 64 else "int32_t"
    a, b = ("_ffa", "_ffb") if w == 64 else ("(uint32_t)_ffa", "(uint32_t)_ffb")
    if kind == "sub":
        r = "(%s)(%s - %s)" % (ty, a, b)
        n = "((%s)%s < 0)" % (s, r)
        v = "(((%s)((%s ^ %s) & (%s ^ %s)) >> %d) != 0)" % (ty, a, b, a, r, w - 1)
        z, cs, hi = "(%s == %s)" % (a, b), "(%s >= %s)" % (a, b), "(%s > %s)" % (a, b)
        ge, gt = "((%s)%s >= (%s)%s)" % (s, a, s, b), "((%s)%s > (%s)%s)" % (s, a, s, b)
    else:
        r = "(%s)(%s + %s)" % (ty, a, b)
        n = "((%s)%s < 0)" % (s, r)
        v = "(((%s)(~(%s ^ %s) & (%s ^ %s)) >> %d) != 0)" % (ty, a, b, a, r, w - 1)
        z, cs = "(%s == 0)" % r, "(%s < %s)" % (r, a)
        hi = "(%s && %s != 0)" % (cs, r)
        ge = "(%s == %s)" % (n, v)
        gt = "(%s && %s != 0)" % (ge, r)
    pos = (z, cs, n, v, hi, ge, gt)[cond >> 1]
    return pos if cond % 2 == 0 else "(!%s)" % pos


def cond_const(cond, n, z, c, v):
    """AArch64 condition `cond` on a known NZCV, 0 or 1"""
    return int((z, c, n, v, c and not z, n == v, n == v and not z)[cond >> 1]) ^ (cond & 1)


def reader_cond(text, reads):
    """the COND index an op's text reads its flags through (CSEL, CSINC, CSINV, CSNEG, FCSEL, CCMP...): the one COND string
    in it that reads exactly the flags the text reads, else None"""
    best = None
    for i in range(14):
        if a64_lift.COND_READS[i] == reads and text.count(a64_lift.COND[i]) == 1:
            if best is None or len(a64_lift.COND[i]) > len(a64_lift.COND[best]):
                best = i
    return best


class Texts:
    """the lifter's texts, with the fused sites' own under keys of their own (the word plus n << 32)"""
    __slots__ = ("base", "extra")

    def __init__(self, base, extra):
        self.base, self.extra = base, extra

    def __getitem__(self, k):
        e = self.extra.get(k)
        return e if e is not None else self.base[k]

    def get(self, k, default=None):
        e = self.extra.get(k)
        return e if e is not None else self.base.get(k, default)

    def __contains__(self, k):
        return k in self.extra or k in self.base


def plan(L, e, texts):
    """The fused runs of function e: a list of runs, each [(index, role, data)], roles "set" (data: SF match), "ccmp"
    (CCMP match), "op" (reader: cond index) and "bcond"; anything else in a run is left as it is"""
    body, labels = L.funcs[e]
    pcs = sorted(body)
    runs = []
    i = 0
    while i < len(pcs):
        role = classify(L, body, pcs[i], texts)
        if not role or role[0] not in ("set", "ccmp"):
            i += 1
            continue
        run, last, j = [(i,) + role], 0, i + 1
        while j < len(pcs):
            pc = pcs[j]
            if pc != pcs[j - 1] + 4 or pc in labels or (pc in L.entries and pc != e) or pcs[j - 1] in L.after:
                break
            k = body[pc][0]
            if k[0] == "bcond":
                if k[2] >= 14:
                    break
                run.append((j, "bcond", k[2]))
                last = len(run)
            elif k[0] in ("cbz", "tbz"):
                pass
            elif k[0] == "op":
                role = classify(L, body, pc, texts)
                if role is None:
                    break
                if role[0] != "mid":
                    run.append((j,) + role)
                    if role[0] in ("op", "ccmp"):
                        last = len(run)
            else:
                break
            j += 1
        if last:
            runs.append(run[:last])
        # (no reader up to j: a run from any setter before j stops at j too, so those are not scanned again)
        i = run[last - 1][0] + 1 if last else max(j, i + 1)
    return runs


def classify(L, body, pc, texts):
    """(role, data) of the op at pc: "set", "ccmp", "op" (a reader) or "mid" (no flag access); None: it ends a run"""
    k, w = body[pc]
    if k[0] != "op":
        return None
    text, fl = texts[(w, pc) if a64_lift.pc_relative(w) else w]
    if fl:
        return None
    reads, writes = a64_lift.flag_masks(text)
    if not reads and not writes:
        return ("mid", None)
    if writes == 15 and not reads:
        m = SF.search(text)
        if m and text.count("{") == 2 and text.count("}") == 2 and "?" not in text and not re.search(r"\bif\b", text):
            return ("set", m)
    if writes == 15:
        m = CCMP.match(text)
        if m and SF.fullmatch(m.group(4)) and m.group(2) in a64_lift.COND[:14] and \
                a64_lift.flag_masks(m.group(2))[0] == reads:
            return ("ccmp", m)
    if not writes:
        c = reader_cond(text, reads)
        if c is not None and not a64_lift.flag_masks(text.replace(a64_lift.COND[c], "(0)", 1))[0]:
            return ("op", c)
    return None


def kind_of(m):
    """("sub" or "add", the width's type) of an SF match"""
    return ("sub" if m.group(3) == "_fa>=_fb" else "add"), m.group(1)


def ff_regions_off(L, e, texts):
    """The fast float regions nx2/fastfp.py's emit_function makes in function e with this switch off: [[(pc, float ops)]],
    each a part of a straight run of instructions that join one (ff_joins, with the dead flags of the unfused text) as
    the emitter cuts it (ff_split: a new part at a guest load after a store, when stores join) holding at least ff_min()
    float ops"""
    import fastfp
    if not fastfp.fastfp_mode() or (fastfp.ff_only() is not None and L.fname(e) not in fastfp.ff_only()):
        return []
    body, labels = L.funcs[e]
    pcs = sorted(body)
    L.cur = e   # (dead_flags reads it, for the branches back to this entry; the emitter sets it only once it runs)
    dead = {} if os.environ.get("A64_KEEP_FLAGS") else L.dead_flags(body, pcs, texts)
    stores = fastfp.ff_stores() and not fastfp.ff_patched(e, body, pcs)
    least, regions, run = fastfp.ff_min(), [], []

    def flush():
        for part in fastfp.ff_split(run) if stores else [run]:
            ops = [(pc, fastfp.ff_convs(t)) for pc, t in part]
            if sum(n for _, n in ops) >= least:
                regions.append(ops)
        del run[:]
    for pc in pcs:
        k, w = body[pc]
        joins = False
        if k[0] == "op" and pc not in L.after and pc not in labels:
            t, f = texts[(w, pc) if a64_lift.pc_relative(w) else w]
            if not f & (fastfp.a64emit.UNHANDLED | fastfp.a64emit.TERMINATOR):
                joins = fastfp.ff_joins(t, dead.get(pc, 0), stores)
        if joins:   # (the text the emitter puts in the run: its dead flag stores dropped)
            run.append((pc, a64_lift.drop_flag_stores(t, dead[pc]) if pc in dead else t))
        else:
            flush()
    flush()
    return regions


def costs_ff(regions, cut, least):
    """whether fused sites at the pcs in cut leave a part of a region with some float ops but fewer than least: ops the
    switch off makes fast and on would not"""
    for region in regions:
        part = 0
        for pc, n in region + [(None, 0)]:
            if pc is None or pc in cut:
                if 0 < part < least:
                    return True
                part = 0
            else:
                part += n
    return False


def fuse(L, e, texts):
    """(the function's body and texts with its runs fused, the b.cond conditions in order, which close a run, the flag
    reads fused), or None: nothing fused. The runs left unfused for a fast float region are counted in L.stats, fused or
    not"""
    runs = plan(L, e, texts)
    if not runs:
        return None
    body = L.funcs[e][0]
    pcs = sorted(body)
    regions = ff_regions_off(L, e, texts)
    if regions:   # (a run fused only where its sites cost no fast float op: costs_ff)
        import fastfp
        least, in_region, cut, kept = fastfp.ff_min(), {pc for r in regions for pc, _ in r}, set(), []
        for run in runs:
            sites = {pcs[i] for i, role, _ in run if role != "bcond"} & in_region
            if sites and costs_ff(regions, cut | sites, least):
                continue
            cut |= sites
            kept.append(run)
        L.stats["fused_runs_kept_for_fastfp"] += len(runs) - len(kept)
        runs = kept
        if not runs:
            return None
    new_body, extra, conds, n, reads = dict(body), {}, [], 0, 0
    for run in runs:
        state = None   # (kind, ty, ccmp NZCV or None): what _ffa/_ffb (and _ffk) hold
        roles = {role for _, role, _ in run}
        for at, (i, role, data) in enumerate(run):
            pc = pcs[i]
            k, w = body[pc]
            closes = at == len(run) - 1

            def read(cond):
                c = cond_of(state[0], state[1], cond)
                if state[2] is not None:
                    c = "(_ffk ? %s : %d)" % (c, cond_const(cond, *state[2]))
                return c
            if role == "bcond":
                new_body[pc] = (("bcond", k[1], FUSED), w)
                conds.append((read(data), closes))
                reads += 1
                continue
            text, fl = texts[(w, pc) if a64_lift.pc_relative(w) else w]
            if role == "set":
                m = data
                text = text[:m.end() - 1] + "_ffa=_fa; _ffb=_fb; " + text[m.end() - 1:]
                state = kind_of(m) + (None,)
            elif role == "op":
                text = text.replace(a64_lift.COND[data], read(data), 1)
                reads += 1
            else:   # ccmp: its condition read as a reader, then a setter on either path
                g = list(data.groups())
                cond = a64_lift.COND.index(g[1])
                sf = SF.fullmatch(g[3])
                if state is not None:   # (a CCMP that starts a run reads the context's flags, as before)
                    g[1] = read(cond)
                    reads += 1
                g[3] = g[3][:-1] + "_ffa=_fa; _ffb=_fb; _ffk=1; }"
                g[4] += "_ffk=0; "
                text = "".join(g[:5]) + "c->n=%s; c->z=%s; c->c=%s; c->v=%s; " % tuple(g[5:9]) + g[9]
                state = kind_of(sf) + (tuple(int(x) for x in g[5:9]),)
            if at == 0:
                lead = len(text) - len(text.lstrip())
                text = text[:lead] + "{ uint64_t _ffa, _ffb;%s " % (" int _ffk;" if "ccmp" in roles else "") + text[lead:]
            if closes:
                text = text.rstrip() + " }"
            n += 1
            key = w | n << 32
            new_body[pc] = (k, key)
            extra[key] = (text, fl)
    return new_body, Texts(texts, extra), conds, reads


def finish(text, conds):
    """the emitted function with each fused b.cond's condition in place of the marker, and its run closed after it"""
    out, at = [], 0
    for cond, closes in conds:
        m = text.find("if %s {" % MARK, at)
        if m < 0:
            raise SystemExit("flag_fuse: a fused b.cond is missing from the emitted function")
        end = text.find("\n", m)
        end = len(text) if end < 0 else end
        out.append(text[at:m] + "if " + cond + text[m + 3 + len(MARK):end] + (" }" if closes else ""))
        at = end
    if MARK in text[at:]:
        raise SystemExit("flag_fuse: more fused b.conds emitted than planned")
    return "".join(out) + text[at:]


_installed = False


def install():
    """op_text, Lifter.emit_function and fastfp.ff_eligible wrapped. Once; nx2/guest_locals.py's install_plain calls it
    between its plain text and its own wrappers, so the functions that keep their context get the kit's text"""
    global _installed, FUSED
    if _installed:
        return
    _installed = True
    import fastfp
    FUSED = len(a64_lift.COND)
    a64_lift.COND.append(MARK)
    a64_lift.COND_READS.append(0)
    base_op_text = a64_lift.op_text

    def op_text(text, fpx):
        text = base_op_text(text, fpx)
        return native_text(text) if enabled() else text

    a64_lift.op_text = op_text
    # (nx2/fastfp.py's fast float regions emit a straight run twice, a fast copy and the exact one, inside a block of their
    # own. A fused run opens its block at its first site and closes it at its last, often a b.cond, which no region holds:
    # a region holding some of a run's sites but not all left the braces unbalanced (a lift of 2026-11-18 on the branch
    # this comes from did not compile), and a region's exact copy, run again after the fast one, would read
    # _ffa/_ffb as the fast copy left them. So no fused site joins a region: a region ends before one and starts again after
    # it, the run's other instructions still in regions, which nest inside its block)
    base_eligible = fastfp.ff_eligible

    def ff_eligible(text, stores=None):
        return base_eligible(text, stores) and not FUSED_LOCAL.search(text)

    fastfp.ff_eligible = ff_eligible
    base_emit = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        if not enabled() or e in self.no_local:
            return base_emit(self, e, texts)
        fused = fuse(self, e, texts)
        if fused is None:
            return base_emit(self, e, texts)
        new_body, new_texts, conds, reads = fused
        saved = self.funcs[e]
        self.funcs[e] = (new_body, saved[1])
        try:
            text, refs = base_emit(self, e, new_texts)
        finally:
            self.funcs[e] = saved
        self.stats["fused_flag_reads"] += reads
        if self.comments:   # (a fused site's body word is its text's key, word | n << 32: the comment shows the guest's word)
            for pc, (k, key) in new_body.items():
                if key >> 32:
                    text = text.replace("/* %08x: %08x */" % (pc, key), "/* %08x: %08x */" % (pc, key & 0xFFFFFFFF), 1)
        return finish(text, conds), refs

    a64_lift.Lifter.emit_function = emit_function
