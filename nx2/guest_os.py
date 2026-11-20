"""nn::os's field reads answered where the lifted code calls them (A64_OS_INLINE=0: through the HLE functions, as before).

nn::os::GetCurrentThread, GetTlsValue and SetTlsValue are HLE functions of host/hos_thread.c that read or write one field of
the calling thread's record: its ThreadType's guest address, or one of its 32 TLS slots. Called, each pays the whole way out
of lifted code: the caller's guest registers stored to the context and loaded again after the call, the hooked definition's
tail call, the HLE counter's test (host/hos.h HLE) and the host thread-local `cur` (2.6-2.8 ns a call more than the read
alone, i7-9700). Their definitions are hooked in the standalone lift (below). Here each direct call of the hooked
definition (a BL, a devirtualised BLR's likely arm, a B as a tail call) becomes the read itself, through the context's thread
pointer: Ctx.thread is the HosThread running that context (hos_thread.c setup_guest; a fiber's context takes the thread's at
each switch), whose record begins with guest_tt and tls_slots (_Static_assert there). The same field the HLE function reads,
in the same thread, with no other register written, and no virtual-core checkpoint skipped (those three never had one). A
call through a pointer still reaches the HLE function, and HOS_HLE_STATS=1 no longer counts the inlined calls.

nn::os::GetThreadPriority(ThreadType*) is answered so for the calling thread's own ThreadType (the HLE function's own fast
case: hos_thread.c thread_arg), from the record's priority, and called as before for any other thread.

The callees are found by the hooks, by symbol name: the definitions the standalone lift hooked to these HLE functions
(configure). Nothing changes in a lift without them (the emulator-hosted DLL's) or with A64_OS_INLINE=0. The wrapper of
emit_function sits outside nx2/guest_locals.py's: a call's register syncs are already written around it, so the inlined C
reads and writes the context as the HLE function did (tests/test_guest_os.py checks it against the HLE functions).
"""
import os
import re

import a64_lift
import kit

# (hos_thread.c's HosThread: guest_tt at 0, tls_slots[HOS_TLS_SLOTS] from 8, priority at PRIORITY_AT; the HLE functions'
# bodies as C on the context. @F@: the hooked definition, for the cases the inlined C leaves to it)
SLOTS = 32
PRIORITY_AT = 264
READS = {
    "_ZN2nn2os16GetCurrentThreadEv": "{ c->x[0] = ((const uint64_t *)c->thread)[0]; }",
    "_ZN2nn2os11GetTlsValueENS0_7TlsSlotE":
        "{ const uint32_t _slot = (uint32_t)c->x[0]; c->x[0] = _slot < %du ? ((const uint64_t *)c->thread)[1 + _slot] : 0; }"
        % SLOTS,
    "_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm":
        "{ const uint32_t _slot = (uint32_t)c->x[0]; if (_slot < %du) ((uint64_t *)c->thread)[1 + _slot] = c->x[1]; }" % SLOTS,
    "_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE":
        "{ const uint8_t *_th = (const uint8_t *)c->thread; if (c->x[0] == *(const uint64_t *)_th) "
        "c->x[0] = (uint32_t)*(const int32_t *)(_th + %d); else @F@(c); }" % PRIORITY_AT,
}

CALL = re.compile(r"\b(?:TAILCALL\(f_([0-9a-f]{8})\);|f_([0-9a-f]{8})\(c\);)")


def enabled():
    """A64_OS_INLINE: on unless set to an off value (kit.env_on's rule)"""
    return "A64_OS_INLINE" not in os.environ or kit.env_on("A64_OS_INLINE")


def configure(L, img):
    """The lifter's os_inline table, {guest address: C}: the definitions hooked to one of READS' HLE functions"""
    names = {"imp_" + s: c for s, c in READS.items()}
    L.os_inline = {a: names[n].replace("@F@", "f_%08x" % a) for a, n in img.hooks.items() if n in names} if enabled() else {}
    return len(L.os_inline)


def inline(text, table):
    """text with each direct call of a table address (call or tail call) replaced by its C; and the number replaced"""
    n = 0

    def sub(m):
        nonlocal n
        tail = m.group(1)
        body = table.get(int(tail or m.group(2), 16))
        if body is None:
            return m.group(0)
        n += 1
        return body + (" return;" if tail else "")
    return CALL.sub(sub, text), n


_installed = False


def install():
    """Wraps Lifter.emit_function: a function's C with its calls of the os_inline table's addresses inlined. Once, at
    nx2/lift.py's module level, so the emit's new processes wrap it the same way (nx2/chunks.py _identities)"""
    global _installed
    if _installed:
        return
    _installed = True
    base = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        text, refs = base(self, e, texts)
        table = getattr(self, "os_inline", None)
        if table:
            text, n = inline(text, table)
            self.stats["os_inline_sites"] += n   # (the lifter's counter: the emit processes' are added up)
        return text, refs

    a64_lift.Lifter.emit_function = emit_function
