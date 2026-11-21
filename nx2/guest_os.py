"""nn::os's field reads answered where the lifted code calls them (A64_OS_INLINE=0: through the HLE functions, as before).

nn::os::GetCurrentThread, GetTlsValue and SetTlsValue are HLE functions of host/hos_thread.c that read or write one field of
the calling thread's record: its ThreadType's guest address, or one of its 32 TLS slots. Called, each pays the whole way out
of lifted code: the caller's guest registers stored to the context and loaded again after the call, the hooked definition's
tail call, the HLE counter's test (host/hos.h HLE) and the host thread-local `cur` (2.6-2.8 ns a call more than the read
alone in tests/test_guest_os.py's micro-benchmark, i7-9700). Their definitions are hooked in the standalone lift (below).
Here each direct call of the hooked definition (a BL, a devirtualised BLR's likely arm, a B as a tail call) becomes the read
itself, through the context's thread pointer: Ctx.thread is the HosThread running that context (hos_thread.c setup_guest; a
fiber's context takes the thread's at each switch), whose record begins with HosThreadHead's fields (the generated a64.h,
nx2/rtgen.py; asserted in hos_thread.c), read as that type: tls_slots as its array. The same field the HLE function reads,
in the same thread, with no other register written, and no virtual-core checkpoint skipped (those three never had one). A TLS
slot and the priority are read and written atomically (relaxed), as the host does: the virtual-core scheduler writes a
running thread's core cell slot (vc_sync_tls), and another thread can set its priority.

nn::os::GetThreadPriority(ThreadType*) is answered so for the calling thread's own ThreadType (the HLE function's own fast
case: hos_thread.c thread_arg), from the record's priority; about any other thread it calls the hooked definition as before,
as a tail call where the call was one (TAILCALL, which nx2/split_giants.py's pieces keep too).

Left as they are: a call through a pointer (it still reaches the HLE function), and the emitted body of a PLT stub (a function
pointer can enter it: its tail call of the hooked definition stays). A function that calls none of the hooked definitions
(its refs) is not scanned. HOS_HLE_STATS=1 no longer counts the inlined calls (docs/dev/reference/build.md).

The callees are found by the hooks, by symbol name: the definitions the standalone lift hooked to these HLE functions
(configure). Nothing changes in a lift without them (the emulator-hosted DLL's) or with A64_OS_INLINE=0. The wrapper of
emit_function sits outside nx2/guest_locals.py's: a call's register syncs are already written around it, so the inlined C
reads and writes the context as the HLE function did (tests/test_guest_os.py checks it against the HLE functions, and
tests/test_spawn_emit.py the real emit's output, in one process and in spawned ones).
"""
import os
import re

import a64_lift
import kit

# (the HLE functions' bodies as C on the context, through HosThreadHead; SLOTS: hos.h's HOS_TLS_SLOTS. @CALL@: the call of
# the hooked definition, for the case the inlined C leaves to it)
SLOTS = 32
_TH = "((%sHosThreadHead *)c->thread)"
READS = {
    "_ZN2nn2os16GetCurrentThreadEv": "{ c->x[0] = %s->guest_tt; }" % (_TH % "const "),
    "_ZN2nn2os11GetTlsValueENS0_7TlsSlotE":
        "{ const uint32_t _slot = (uint32_t)c->x[0]; "
        "c->x[0] = _slot < %du ? __atomic_load_n(&%s->tls_slots[_slot], __ATOMIC_RELAXED) : 0; }" % (SLOTS, _TH % "const "),
    "_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm":
        "{ const uint32_t _slot = (uint32_t)c->x[0]; "
        "if (_slot < %du) __atomic_store_n(&%s->tls_slots[_slot], c->x[1], __ATOMIC_RELAXED); }" % (SLOTS, _TH % ""),
    "_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE":
        "{ const HosThreadHead *_th = %s; if (c->x[0] == _th->guest_tt) "
        "c->x[0] = (uint32_t)__atomic_load_n(&_th->priority, __ATOMIC_RELAXED); else { @CALL@ } }" % (_TH % "const "),
}

CALL = re.compile(r"\b(?:TAILCALL\((f_[0-9a-f]{8})\);|(f_[0-9a-f]{8})\(c\);)")


def enabled():
    """A64_OS_INLINE: on unless set to an off value (kit.env_on's rule)"""
    return "A64_OS_INLINE" not in os.environ or kit.env_on("A64_OS_INLINE")


def sites(c, name):
    """READS' C for one hooked definition (name: its f_ name): (at a call, at a tail call: the C and a return)"""
    return (c.replace("@CALL@", "%s(c);" % name),
            c.replace("@CALL@", "TAILCALL(%s);" % name) + " return;")


def configure(L, img):
    """The lifter's os_inline table, {f_ name: (C at a call, C at a tail call)}: the definitions hooked to one of READS' HLE
    functions"""
    names = {"imp_" + s: c for s, c in READS.items()}
    L.os_inline = {"f_%08x" % a: sites(names[n], "f_%08x" % a) for a, n in img.hooks.items() if n in names} \
        if enabled() else {}
    return len(L.os_inline)


def inline(text, table):
    """text with each direct call of a table function (call or tail call) replaced by its C; and the number replaced"""
    n = 0

    def sub(m):
        nonlocal n
        tail = m.group(1)
        c = table.get(tail or m.group(2))
        if c is None:
            return m.group(0)
        n += 1
        return c[1] if tail else c[0]
    return CALL.sub(sub, text), n


_installed = False


def install():
    """Wraps Lifter.emit_function: a function's C with its calls of the os_inline table's functions inlined. Once, at
    nx2/lift.py's module level, so the emit's new processes wrap it the same way (nx2/chunks.py _identities)"""
    global _installed
    if _installed:
        return
    _installed = True
    base = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        text, refs = base(self, e, texts)
        table = getattr(self, "os_inline", None)
        # (a PLT stub's body is left whole: a function pointer can enter it; a function that calls none of them, by its
        # refs, is not scanned)
        if table and e not in self.plt and not refs.isdisjoint(table):
            text, n = inline(text, table)
            self.stats["os_inline_sites"] += n   # (the lifter's counter: the emit processes' are added up)
        return text, refs

    a64_lift.Lifter.emit_function = emit_function
