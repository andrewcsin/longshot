"""A64_PIN_REGS (an experiment measured as a no-go, isolated from the game's build): guest registers passed from lifted
function to lifted function in host registers, instead of through the context at every call.

Every lifted function becomes `A64_PFN A64Ret f(Ctx *c, <the pinned registers>)`, clang's preserve_none convention: on
x86-64 it passes 12 arguments in registers (R12, R13, R14, R15, RDI, RSI, RDX, RCX, R8, R9, R11, RAX), so the
context and up to 10 guest registers (MAX_REGS). The guest's direct calls, tail calls (musttail: every function has
the one signature) and site-cached indirect calls hand them on. A function's pinned registers are its parameters
(xN_); its other registers stay in the context as before. A call returns one or two of them in host registers (A64Ret:
RAX:RDX on System V; Win64 returns 16 bytes in memory, so there one in RAX and the second through the context).

What comes back from a call (the generated a64_pin.h writes it down):
- exact (default): every pinned register. The returned ones in host registers (x0 first, then SP, then x1); every
  other pinned register is stored to the context by the callee at each return and read again by the caller. No
  assumption about the guest's code.
- A64_PIN_ABI=1: trusts AAPCS64, as A64_LOCAL_REGS does, one step further: x0 and x1 (the result registers) come back,
  and the caller keeps its own copy of every other pinned register. Callee-saved ones come back unchanged; the rest
  are undefined after a call, and a conforming caller never reads them. a64_run (the host's and the runtime's way in)
  keeps them across the call too, and puts them back in the context.

The context is written back only where code outside the lifted functions reads it: SVCs (read again after), traps,
indirect calls and jumps that miss their site's cache (the runtime takes the context, and runs the target through
a64_run), and the HLE hooks (a64_hooks.c: exit trampolines). Interrupt polls hand the backend nothing (nx2/poll.py),
so they need nothing. The host's `void f(Ctx *)` world enters lifted code through a64_run (write_rt's a64.h): the
pinned registers from the context, the returned ones back to it.

A pass over the finished C (pin_dir, after every other edit of it: the game's patches anchor on the plain text), one
function at a time. A function that hands the context to anything but the kit's own helpers (code spliced in, a game
patch's host call), or uses the register file other than as c->x[N], keeps a context-based body: its head stores the
parameters, and each transfer reads them again first and stores what came back.

Not yet (the pass stops): setjmp owners (their host setjmp frame would come back with stale pinned values), a definition
a game patch puts between lifted functions (the gameplay HUD wrapper's helper: it would be pinned as part of the
function before it), and a lift with main's locals on (A64_LOCAL_REGS, A64_LOCAL_FLAGS: one owner of the registers).
What a full integration still needs: docs/dev/reference/pin-regs.md.

Isolated: the lift (nx2/lift.py) does not import this module and nx2/rtgen.py is main's, so the game's lift, its lift
key, its generated a64.h and its object keys are as without it. Only nx2/pin_regs_fixture.py (by hand) runs the pass, over programs
the real lifter emits from a made-up image, and builds them against write_rt's pinned runtime.
"""
import os
import re

HEADER = "a64_pin.h"
# (preserve_none passes 12 arguments in registers on x86-64, one of them the context. With 11 guest registers an
# indirect musttail (a site-cached BR) has no register left for its target: clang 22 "ran out of registers")
MAX_REGS = 10
HEAD = re.compile(r"^void (f_[0-9a-f]{8})\(Ctx \*__restrict A64_NOESC c\) \{", re.M)
PIN_HEAD = r"A64_PFN A64Ret \1(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS) {"
DECL = re.compile(r"^void (f_[0-9a-f]{8})\(Ctx \*A64_NOESC\);$", re.M)
PIN_DECL = r"A64_PFN A64Ret \1(Ctx *A64_NOESC, A64_PIN_PARAMS);"
HOOK = re.compile(r"^void (f_[0-9a-f]{8})\(Ctx \*A64_NOESC c\) \{ TAILCALL\((\w+)\); \}$", re.M)
PIN_HOOK = (r"A64_PFN A64Ret \1(Ctx *A64_NOESC c, A64_PIN_PARAMS) { A64_PIN_STORE(c); \2(c); A64_PIN_LOAD(c); "
            r"A64_PRETURN; }")   # (an HLE function reads and writes the context)
REG = re.compile(r"\bc->x\[(\d+)\]")   # (a64_lift.REG_REF's form: after a cast too, `(uint32_t)c->x[0]`)
CALL = re.compile(r"(?<![\w>.])(f_[0-9a-f]{8})\(c\)")
RETURN = re.compile(r"\breturn;")
SVC = re.compile(r"\ba64_svc\(c, \d+u\);")
# (calls handed the context: the kit's own helpers read none of its registers; a64_trap and recomp_unhandled read it
# for the OS layer, so they get it stored first)
TAKES_C = re.compile(r"(?<![\w>.])([A-Za-z_]\w*)\(\s*c\s*[,)]")
SAFE = re.compile(r"recomp_(?:load|store|ldp|stp)\w*|recomp_(?:ldxr|stxr|ldxp|stxp|clrex|ic_ivau|cntpct|fp_to_int|"
                  r"fp_to_fixed|fixed_to_fp|fp_estimate)|RECOMP_FPX_\w+|a64_(?:v?fpx_\w+|fcmp\w*|vfcmp|vset\w*|vst16|v_\w+)|"
                  r"A64_POLL|A64_ICALL|A64_IJUMP|a64_svc|a64_trap|recomp_unhandled|f_[0-9a-f]{8}\Z")
STORE_FIRST = re.compile(r"(?<![\w>.])(a64_trap|recomp_unhandled)\(c,")
OPAQUE = re.compile(r"(?<![\w>.])c->x(?!\[\d+\])")
# (a definition other than a lifted function's after the first one, as a game patch writes it: pin_file would cut it into
# the lifted function before it. nx2/oot_patches.py's gameplay HUD wrapper is one)
OTHER_DEF = re.compile(r"^(?:[A-Za-z_]\w*[ \t*]+)+(\w+)\([^;{}\n]*\)[ \t]*\{", re.M)
# (a context-based body: each transfer reads the parameters again first; a call stores what came back)
CTX_FORMS = ((re.compile(r"\bA64_PCALL\("), "A64_PCALL_CTX("), (re.compile(r"\bTAILCALL\("), "TAILCALL_CTX("),
             (re.compile(r"\bA64_ICALL\("), "A64_ICALL_CTX("), (re.compile(r"\bA64_IJUMP\("), "A64_IJUMP_CTX("),
             (re.compile(r"\bA64_PRETURN;"), "A64_PRETURN_CTX;"))


def regs():
    """A64_PIN_REGS: the pinned guest registers, in order (empty: off). Numbers and ranges, `sp` for x31: `0-7,29-31`"""
    v = os.environ.get("A64_PIN_REGS", "").strip()
    if not v:
        return ()
    out = set()
    for part in v.replace(" ", "").split(","):
        lo, dash, hi = part.lower().replace("sp", "31").replace("x", "").partition("-")
        hi = hi if dash else lo
        # (each end checked before the range is made: ASCII digits, a register, ascending)
        if not (lo.isascii() and lo.isdigit() and hi.isascii() and hi.isdigit()):
            raise SystemExit("A64_PIN_REGS=%s: registers are numbers, ranges or sp (0-7,29-31)" % v)
        a, b = int(lo), int(hi)
        if b > 31 or a > b:
            raise SystemExit("A64_PIN_REGS=%s: registers are x0-x30 and sp, a range ascending (0-7)" % v)
        out.update(range(a, b + 1))
        if len(out) > MAX_REGS:
            raise SystemExit("A64_PIN_REGS=%s: at most %d of x0-x30 and sp" % (v, MAX_REGS))
    return tuple(sorted(out))


def abi():
    """A64_PIN_ABI: 1 trusts AAPCS64 across calls; unset, empty or 0 is the exact contract; anything else stops"""
    v = os.environ.get("A64_PIN_ABI", "").strip()
    if v not in ("", "0", "1"):
        raise SystemExit("A64_PIN_ABI=%s: 1 (AAPCS64 across calls) or 0 / unset (exact)" % v)
    return v == "1"


def returned(pins, trust_abi):
    """The pinned registers a call returns in host registers, in order (at most two)"""
    return [n for n in ((0, 1) if trust_abi else (0, 31, 1)) if n in pins][:2]


def _expr(parts):
    parts = [p for p in parts if p]
    return "(%s)" % ", ".join(parts) if parts else "((void)0)"


def header(pins, trust_abi):
    """a64_pin.h: the pinned registers' macros, for write_rt's a64.h and so the lifted code and the runtime"""
    out = returned(pins, trust_abi)
    rest = [] if trust_abi else [n for n in pins if n not in out]
    o0, o1 = (out + [None, None])[:2]
    win_rest = rest + ([o1] if o1 is not None else [])
    # (A64_PIN_ABI: a call does not hand back the registers it keeps, so the context can still hold a value the callee
    # stored there, say a lowered SP at an SVC in its frame. a64_run, the host's and the runtime's way in (a site's miss,
    # its second slot), keeps them across the call and puts them back: the caller reads its own values again)
    kept = [n for n in pins if n not in out] if trust_abi else []
    restore = ["(c)->x[%d] = a64_k%d_" % (n, n) for n in kept]

    def store(rs):
        return ", ".join("(c)->x[%d] = x%d_" % (n, n) for n in rs)

    def load(rs):
        return ", ".join("x%d_ = (c)->x[%d]" % (n, n) for n in rs)

    def reg(n):
        return "x%d_" % n if n is not None else "0"
    lines = [
        "/* Generated by nx2/pin_regs.py: A64_PIN_REGS=%s%s. Do not edit. */" % (
            ",".join(map(str, pins)), " A64_PIN_ABI=1" if trust_abi else ""),
        "#ifndef A64_PIN_H",
        "#define A64_PIN_H",
        "#define A64_PIN 1",
        "#define A64_PIN_PARAMS " + ", ".join("uint64_t x%d_" % n for n in pins),
        "#define A64_PIN_ARGS " + ", ".join("x%d_" % n for n in pins),
        "#define A64_PIN_FROM(c) " + ", ".join("(c)->x[%d]" % n for n in pins),
        "#define A64_PIN_STORE(c) " + _expr([store(pins)]),
        "#define A64_PIN_LOAD(c) " + _expr([load(pins)]),
        "#define A64_PIN_KEEP(c) " + ("uint64_t " + ", ".join("a64_k%d_ = (c)->x[%d]" % (n, n) for n in kept)
                                     if kept else "(void)0"),
        "#if defined(_WIN32)   /* (Win64 returns 16 bytes in memory: one register back in RAX, a second through the context) */",
        "typedef uint64_t A64Ret;",
        "#define A64_PIN_RET(c) " + _expr([store(win_rest), reg(o0)]),
        "#define A64_PIN_BACK(c, r) " + _expr(["%s = (r)" % reg(o0) if o0 is not None else "(void)(r)", load(win_rest)]),
        "#define A64_PIN_RUN_BACK(c, r) " + _expr(["(c)->x[%d] = (r)" % o0 if o0 is not None else "(void)(r)"] + restore),
        "#else",
        "typedef struct { uint64_t a, b; } A64Ret;   /* (RAX:RDX) */",
        "#define A64_PIN_RET(c) " + _expr([store(rest), "(A64Ret){%s, %s}" % (reg(o0), reg(o1))]),
        "#define A64_PIN_BACK(c, r) " + _expr(["x%d_ = (r).a" % o0 if o0 is not None else "(void)(r)",
                                              "x%d_ = (r).b" % o1 if o1 is not None else "", load(rest)]),
        "#define A64_PIN_RUN_BACK(c, r) " + _expr(["(c)->x[%d] = (r).a" % o0 if o0 is not None else "(void)(r)",
                                                  "(c)->x[%d] = (r).b" % o1 if o1 is not None else ""] + restore),
        "#endif",
        "#endif",
    ]
    return "\n".join(lines) + "\n"


def context_based(body):
    """The function must keep the whole register file in the context: it hands the context to code that is not the kit's
    (a host call a game patch put in, code spliced in), or uses the register file other than as c->x[N]"""
    if OPAQUE.search(body):
        return True
    return any(not SAFE.fullmatch(name) for name in TAKES_C.findall(body))


def pin_function(text, pins, stats):
    """One lifted function's C (its head line to the next head), pinned"""
    text = CALL.sub(r"A64_PCALL(\1)", text)
    text = RETURN.sub("A64_PRETURN;", text)
    if context_based(text):
        stats["context"] += 1
        for pat, new in CTX_FORMS:
            text = pat.sub(new, text)
        return HEAD.sub(PIN_HEAD + " A64_PIN_STORE(c);", text, 1)
    stats["pinned"] += 1
    chosen = set(pins)
    text = REG.sub(lambda m: "x%s_" % m.group(1) if int(m.group(1)) in chosen else m.group(0), text)
    text = SVC.sub(lambda m: "A64_PIN_STORE(c); %s A64_PIN_LOAD(c);" % m.group(0), text)
    text = STORE_FIRST.sub(r"(A64_PIN_STORE(c), \1)(c,", text)
    return HEAD.sub(PIN_HEAD, text, 1)


def pin_file(s, pins, stats):
    """A lifted C file (code_*.c, a64_table.c, a64_hooks.c), pinned"""
    if "recomp_sj_setjmp(_sj)" in s:   # (a call site; the declaration alone is harmless)
        raise SystemExit("A64_PIN_REGS: a call of a setjmp owner: its host setjmp frame would come back with stale "
                         "pinned registers (docs/dev/reference/pin-regs.md)")
    s = HOOK.sub(PIN_HOOK, DECL.sub(PIN_DECL, s))
    starts = [m.start() for m in HEAD.finditer(s)]
    if not starts:
        return s
    other = next((m for m in OTHER_DEF.finditer(s, starts[0]) if not HEAD.match(s, m.start())), None)
    if other:
        raise SystemExit("A64_PIN_REGS: %s is defined between lifted functions (a game patch's helper, as the gameplay "
                         "HUD wrapper's): the pass would pin it as part of the function before it; it needs its own "
                         "signature and returns first (docs/dev/reference/pin-regs.md)" % other.group(1))
    parts = [s[:starts[0]]]
    for a, b in zip(starts, starts[1:] + [len(s)]):
        parts.append(pin_function(s[a:b], pins, stats))
    return "".join(parts)


def pin_dir(gen):
    """Pin every lifted C file of gen (after the lift's last edit of it), and write a64_pin.h. Off: the C is left as it
    is, and a stale a64_pin.h removed (write_rt's a64.h includes it from the C's folder). Returns the counts or None"""
    path = os.path.join(gen, HEADER)
    pins = regs()
    if not pins:
        if os.path.exists(path):
            os.remove(path)
        return None
    import guest_locals   # (main's locals, as the lift reads their switches: on unless set to 0)
    if guest_locals.local_regs() or guest_locals.local_flags():
        raise SystemExit("A64_PIN_REGS: only over a lift without main's register and flag locals (A64_LOCAL_REGS=0 "
                         "A64_LOCAL_FLAGS=0): one owner of the registers")
    text = header(pins, abi())
    # (every file pinned in memory first: a refusal in a later file leaves the folder as the lift wrote it)
    stats, out = {"pinned": 0, "context": 0}, {}
    for name in sorted(os.listdir(gen)):
        if not ((name.startswith("code_") and name.endswith(".c")) or name in ("a64_table.c", "a64_hooks.c")):
            continue
        p = os.path.join(gen, name)
        with open(p, encoding="utf-8") as f:
            s = f.read()
        t = pin_file(s, pins, stats)
        if t != s:
            out[p] = t
    for p, t in out.items():
        with open(p, "w", newline="\n", encoding="utf-8") as f:
            f.write(t)
    with open(path, "w", newline="\n") as f:
        f.write(text)
    return stats


# The pinned runtime, for nx2/pin_regs_fixture.py only: nx2/rtgen.py's a64.h and a64_rt.c (the game's, unchanged), then these.
A64FN = "typedef void (*A64Fn)(Ctx *A64_NOESC);"
PIN_FN = r"""#include "a64_pin.h"   /* (nx2/pin_regs.py: the lift's pinned registers) */
/* clang's preserve_none: the context and up to 10 guest registers in host registers. musttail needs the one signature
   everywhere; the pinned registers are the caller's xN_ (A64_PIN_ARGS) */
#define A64_PFN __attribute__((preserve_none))
typedef A64_PFN A64Ret (*A64Fn)(Ctx *A64_NOESC, A64_PIN_PARAMS);
#undef TAILCALL
#define TAILCALL(f) __attribute__((musttail)) return f(c, A64_PIN_ARGS)
#define A64_PCALL(f) do { A64Ret a64_r_ = f(c, A64_PIN_ARGS); A64_PIN_BACK(c, a64_r_); } while (0)
#define A64_PRETURN return A64_PIN_RET(c)
/* (a body that keeps the registers in the context: read them before control leaves, store what a call brought back) */
#define A64_PCALL_CTX(f) do { A64_PIN_LOAD(c); A64_PCALL(f); A64_PIN_STORE(c); } while (0)
#define TAILCALL_CTX(f) do { A64_PIN_LOAD(c); TAILCALL(f); } while (0)
#define A64_PRETURN_CTX do { A64_PIN_LOAD(c); A64_PRETURN; } while (0)
/* the host's world into lifted code: the pinned registers from the context, the returned ones back to it (and with
   A64_PIN_ABI the ones a call keeps, as they were) */
#define a64_run(c, f) do { Ctx *a64_rc_ = (c); A64_PIN_KEEP(a64_rc_); \
    A64Ret a64_rr_ = (f)(a64_rc_, A64_PIN_FROM(a64_rc_)); A64_PIN_RUN_BACK(a64_rc_, a64_rr_); } while (0)"""
IJUMP = "#define A64_IJUMP(c, t) A64_SITE_CALL(c, t, a64_ijump_site)\n#endif"
PIN_SITE = IJUMP + r"""
/* (nx2/pin_regs.py) a site's cached target gets the pinned registers (an indirect jump as a tail call); a miss goes to
   the runtime with them in the context, and reads them again after */
#undef A64_ICALL
#undef A64_IJUMP
#ifdef A64_NO_SITE_CACHE
#define A64_ICALL(c, t) do { const uint64_t a64_site_t_ = (t); A64_PIN_STORE(c); a64_icall(c, a64_site_t_); A64_PIN_LOAD(c); } while (0)
#define A64_IJUMP(c, t) do { const uint64_t a64_site_t_ = (t); A64_PIN_STORE(c); a64_ijump(c, a64_site_t_); A64_PIN_LOAD(c); } while (0)
#else
#define A64_PIN_SITE(t) static uint64_t a64_site_[2]; \
    const uint64_t a64_site_t_ = (t), a64_site_e_ = __atomic_load_n(&a64_site_[0], __ATOMIC_RELAXED); \
    const int a64_site_hit_ = __builtin_expect(a64_site_e_ >> 32 == a64_site_t_ && a64_site_e_ != 0, 1)
#define A64_PIN_SITE_FN ((A64Fn)((intptr_t)&a64_lookup + (int32_t)(uint32_t)a64_site_e_))
#define A64_ICALL(c, t) do { A64_PIN_SITE(t); if (a64_site_hit_) A64_PCALL(A64_PIN_SITE_FN); \
    else { A64_PIN_STORE(c); a64_icall_site(c, a64_site_t_, a64_site_); A64_PIN_LOAD(c); } } while (0)
#define A64_IJUMP(c, t) do { A64_PIN_SITE(t); if (a64_site_hit_) { __attribute__((musttail)) return A64_PIN_SITE_FN(c, A64_PIN_ARGS); } \
    A64_PIN_STORE(c); a64_ijump_site(c, a64_site_t_, a64_site_); A64_PIN_LOAD(c); } while (0)
#endif
#define A64_ICALL_CTX(c, t) do { A64_PIN_LOAD(c); A64_ICALL(c, t); A64_PIN_STORE(c); } while (0)
#define A64_IJUMP_CTX(c, t) do { A64_PIN_LOAD(c); A64_IJUMP(c, t); } while (0)"""
# (a64_rt.c runs a lifted function through a64_run. Host functions are void f(Ctx *), not the pinned signature: a64_lookup
# leaves them to a64_call_miss instead of the sites' caches)
RT_CALL = "    f(c);\n}"
RT_SITE2 = "((A64Fn)((intptr_t)&a64_lookup + (int32_t)(uint32_t)e))(c);"
RT_HOST = "    A64Fn h = a64_lookup_host(addr);"
RT_SUBST = {
    "a64.h": [(A64FN, PIN_FN, 1), (IJUMP, PIN_SITE, 1)],
    "a64_rt.c": [(RT_CALL, "    a64_run(c, f);\n}", 3),   # (a64_icall, a64_ijump, site_call)
                 (RT_SITE2, "a64_run(c, ((A64Fn)((intptr_t)&a64_lookup + (int32_t)(uint32_t)e)));", 1),
                 (RT_HOST, "    A64Fn h = NULL;   /* (nx2/pin_regs.py: host functions are not A64Fn) */", 1)],
}


def write_rt(out_dir):
    """The pinned runtime into out_dir: rt64's a64.h and a64_rt.c as nx2/rtgen.py writes them for the game, with the
    pinned forms (a64_pin.h, from the pinned lift's folder, included). For nx2/pin_regs_fixture.py: nothing of the
    game's build calls it"""
    import rtgen
    rtgen.write(out_dir)
    for name, subs in RT_SUBST.items():
        path = os.path.join(out_dir, name)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        for old, new, want in subs:
            if text.count(old) != want:
                raise SystemExit("pin_regs: %r found %d times in rtgen's %s (expected %d): update nx2/pin_regs.py"
                                 % (old[:60], text.count(old), name, want))
            text = text.replace(old, new)
        with open(path, "w", newline="\n", encoding="utf-8") as f:
            f.write(text)
    return out_dir
