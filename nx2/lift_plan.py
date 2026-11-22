"""The lift plan: what a64-kit's discovery and nx2's passes decided, written for the new lifter (lifter/README.md).

The new lifter (lifter/crates/longshot-lift) writes LLVM IR for the functions the old lifter found, under the same names
(f_<entry>, void (Ctx *)), so that the objects of the two link together function by function (LONGSHOT_LIFTER, nx2/
build.py). It reads this plan for the functions, and the image (sa/image/image.bin) for their instructions. Its own
discovery is checked against the plan's (`longshot-lift discover --check`).

The plan is a text file, one record a line, numbers in hex (the format the lifter parses: lifter/crates/plan):

    longshot-lift-plan 1
    image <image.bin's path> <its base>
    code <lo> <hi>                              a code range (text of a module)
    entry <addr>                                every entry (a function's start, or an address control may enter at)
    hook <addr> <c name>                        an HLE or a stub: f_<addr> tail-calls it (a64_hooks.c)
    func <entry> <lo>-<hi>,... [labels <a>,...] a function: its instructions as runs of addresses, its branch targets
    jt <br pc> <target>,...                     a recovered jump table
    plt <stub> <target> <got slot>              a PLT stub, called through its target
    setjmp <owner> <return>,...                 a function that calls __setjmp, and its calls' return addresses
    devirt <blr pc> <usual target>              a BLR called directly when it goes to its usual target (A64_DEVIRT)
    old <entry> <reason>                        a function only the old lifter writes, for now (C it alone can splice)
    site <name> <ident> <form> <entry> <pc> k=v ...   a placed hook site (nx2/hooks.py), as a record for the IR

Every record is about the game's code at this PC's addresses: the plan stays in the work folder, as the lifted C does.
"""
import os

PLAN = "lift_plan.txt"
FORMAT = 1


def runs(pcs):
    """sorted addresses as [lo, hi) runs of consecutive instructions"""
    out = []
    for pc in sorted(pcs):
        if out and out[-1][1] == pc:
            out[-1][1] = pc + 4
        else:
            out.append([pc, pc + 4])
    return out


def install(hooks):
    """record each placed site structured, beside the C text nx2/hooks.py writes for it: Lifter.site_records"""
    base_place = hooks.place

    def place(sites, lifter, found, log=print, values=None):
        n = base_place(sites, lifter, found, log, values)
        records = lifter.__dict__.setdefault("site_records", [])
        for s in sites:
            if s.kind != "code":
                continue
            entry = found[s.name] - s.signature_offset
            pc = entry if s.at in ("entry", "return") else entry + s.offset
            rec = {"can_return": int(bool(s.can_return))}
            if s.at == "jump":
                rec["to"] = "%x" % (entry + s.to)
            if s.rule:
                rec["rule"] = s.rule
                rec["value"] = s.value
            if s.args:
                rec["args"] = ";".join(s.args)
            if s.at == "replace":
                body = lifter.funcs[entry][0]
                k = body[pc][0]
                if k[0] == "bl":
                    rec["callee"] = "%x" % lifter.callee(k[1])
            records.append((s.name, s.ident, s.at, entry, pc, rec))
        return n
    hooks.place = place


def old_only(lifter, mentioned=()):
    """{entry: reason} of the functions the new lifter must leave to the old one for now: C is spliced into them (a
    site's text, an after patch, an entry hook), a text patch over the lifted C names them, or they call a setjmp owner
    (the call takes a host setjmp)"""
    out = {}
    holders = {}

    def holding(pc):
        if pc not in holders:
            holders[pc] = [e for e, (body, _) in lifter.funcs.items() if pc in body]
        return holders[pc]
    for pc in getattr(lifter, "after", {}):
        for e in holding(pc):
            out.setdefault(e, "after")
    for name in ("site_before", "site_replace", "site_branch", "site_allow", "site_jump"):
        for pc in getattr(lifter, name, {}) or {}:
            for e in holding(pc):
                out.setdefault(e, name)
    for name in ("site_entry", "site_return"):
        for e in getattr(lifter, name, {}) or {}:
            out.setdefault(e, name)
    for e in getattr(lifter, "entry_hooks", {}) or {}:
        out.setdefault(e, "entry_hook")
    if mentioned:
        import bisect
        entries = sorted(lifter.funcs)
        for a in mentioned:
            i = bisect.bisect_right(entries, a) - 1
            e = entries[i] if i >= 0 else None
            if e is not None and (e == a or a in lifter.funcs[e][0]):
                out.setdefault(e, "text_patch")
            else:
                for x in holding(a):
                    out.setdefault(x, "text_patch")
    owners = getattr(lifter, "setjmp_owner", {}) or {}
    if owners:
        for e, (body, _) in lifter.funcs.items():
            for pc, (k, _w) in body.items():
                if k[0] == "bl" and lifter.callee(k[1]) in owners:
                    out.setdefault(e, "calls_setjmp_owner")
                    break
    return out


def write(lifter, img, img_dir, mentioned=()):
    """the plan of a discovered lift into img_dir/lift_plan.txt (after hooks.apply and the locals decisions). Returns its
    path"""
    path = os.path.join(img_dir, PLAN)
    old = old_only(lifter, mentioned)
    with open(path + ".part", "w", newline="\n") as f:
        w = f.write
        w("longshot-lift-plan %d\n" % FORMAT)
        w("image %s %x\n" % (os.path.abspath(os.path.join(img_dir, "image.bin")), img._base))
        for lo, hi in img._spans:
            w("code %x %x\n" % (lo, hi))
        for e in sorted(lifter.entries):
            w("entry %x\n" % e)
        for a, n in sorted(lifter.hooks.items()):
            w("hook %x %s\n" % (a, n))
        for e in sorted(lifter.funcs):
            body, labels = lifter.funcs[e]
            line = "func %x %s" % (e, ",".join("%x-%x" % (lo, hi) for lo, hi in runs(body)))
            if labels:
                line += " labels " + ",".join("%x" % t for t in sorted(labels))
            w(line + "\n")
        for pc, targets in sorted(lifter.jt.items()):
            w("jt %x %s\n" % (pc, ",".join("%x" % t for t in targets)))
        for e, (t, slot) in sorted(lifter.plt.items()):
            w("plt %x %x %x\n" % (e, t, slot))
        for e, rets in sorted((getattr(lifter, "setjmp_owner", {}) or {}).items()):
            w("setjmp %x %s\n" % (e, ",".join("%x" % r for r in rets)))
        for pc, t in sorted((getattr(lifter, "devirt", {}) or {}).items()):
            w("devirt %x %x\n" % (pc, t))
        for e, why in sorted(old.items()):
            w("old %x %s\n" % (e, why))
        for name, ident, at, entry, pc, rec in getattr(lifter, "site_records", []):
            w("site %s %s %s %x %x %s\n" % (name, ident, at, entry, pc, " ".join("%s=%s" % kv for kv in sorted(rec.items()))))
    os.replace(path + ".part", path)
    return path
