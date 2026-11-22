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
import shutil
import subprocess

PLAN = "lift_plan.txt"
FORMAT = 1
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIFTED = "lifted.txt"   # (the entries the new lifter wrote, in the lifted C's folder: longshot-lift emit)


def lifter_mode():
    """LONGSHOT_LIFTER: "old" (the default: a64-kit's lifter writes every function), or "mix" (the new lifter, lifter/, writes
    every function it can, the old one the rest, and the build links both)"""
    mode = os.environ.get("LONGSHOT_LIFTER", "old").strip().lower() or "old"
    if mode not in ("old", "mix"):
        raise SystemExit("LONGSHOT_LIFTER=%s: old or mix" % mode)
    return mode


def lifter_exe():
    """The new lifter's command: LONGSHOT_LIFT, else lifter/'s release build, which cargo brings up to date first when this
    PC has it (the lift key holds the lifter's sources, so the command must be the one they make)"""
    if os.environ.get("LONGSHOT_LIFT"):
        return os.environ["LONGSHOT_LIFT"]
    exe = os.path.join(ROOT, "lifter", "target", "release", "longshot-lift" + (".exe" if os.name == "nt" else ""))
    cargo = shutil.which("cargo")
    if cargo:
        subprocess.run([cargo, "build", "--release", "--locked", "-q", "-p", "longshot-lift"],
                       cwd=os.path.join(ROOT, "lifter"), check=True)
    if not os.path.isfile(exe):
        raise SystemExit("LONGSHOT_LIFTER=mix: the new lifter is not built (%s): `cargo build --release` in lifter/, or "
                         "LONGSHOT_LIFT=<its path>" % exe)
    return exe


def lifter_sources():
    """(nx2/make_game.py lift_key, with LONGSHOT_LIFTER=mix) the new lifter's files: its sources, manifests and lock"""
    base = os.path.join(ROOT, "lifter")
    out = []
    for d, dirs, files in os.walk(base):
        dirs[:] = sorted(x for x in dirs if x != "target")
        out += sorted(os.path.join(d, f) for f in files if f.endswith((".rs", ".toml", ".lock")))
    return out


def guest_profile():
    """LONGSHOT_GUEST_PROFILE (with LONGSHOT_LIFTER=mix): "gen", the new lifter's units count their blocks and branches for a
    guest profile (host/guest_profile.c writes them where HOS_GUEST_PROFILE says; `longshot-lift profile` makes the
    profile); a file, the guest profile the units are built by (branch weights, cold functions, the hot functions in
    lifted_hot_*.ll at the hot code's level); unset or empty, none (the hot list's functions stay with the old lifter)"""
    v = os.environ.get("LONGSHOT_GUEST_PROFILE", "").strip()
    if v and v != "gen" and not os.path.isfile(v):
        raise SystemExit("LONGSHOT_GUEST_PROFILE=%s: \"gen\" or a guest profile's file" % v)
    return v


def emit_new(plan_path, img_dir, gen, polls, hot=()):
    """The new lifter's functions into gen (lifted_NNN.ll, lifted.txt): the set of entries it wrote. Without a guest
    profile, `hot` (the hot list's f_<entry> names, A64_HOT_FUNCS) stay with the old lifter: its code_hot.c builds them at
    the hot code's level with clang's play profile. With one (guest_profile), the new lifter takes them too"""
    cmd = [lifter_exe(), "emit", "--image", img_dir, "--plan", plan_path, "--out", gen]
    prof = guest_profile()
    if prof == "gen":
        cmd.append("--profile-generate")
        hot = ()
    elif prof:
        cmd += ["--profile", prof]
        hot = ()
    if hot:
        except_path = os.path.join(img_dir, "lifted_except.txt")
        with open(except_path, "w") as f:
            f.write("".join("%s\n" % name[2:] for name in sorted(hot)))
        cmd += ["--except", except_path]
    if not polls:
        cmd.append("--no-polls")
    if os.environ.get("RX_MARK_BITMAP", "").strip().lower() in ("0", "off", "false", "no"):
        cmd.append("--no-mark-bitmap")
    subprocess.run(cmd, check=True)
    with open(os.path.join(gen, LIFTED)) as f:
        return {int(line, 16) for line in f if line.strip()}


def clear_new(gen):
    """(LONGSHOT_LIFTER=old) the new lifter's files of an earlier mixed lift out of gen: the build compiles what is there"""
    for name in os.listdir(gen) if os.path.isdir(gen) else ():
        if name in (LIFTED, "profile_map.txt") or (name.startswith("lifted_") and name.endswith(".ll")):
            os.remove(os.path.join(gen, name))


def leave_out(entries):
    """The old lifter writes no C for these functions (the new lifter's): Lifter.emit_function, outermost, gives nothing
    for them. Their names stay declared where other functions call them, and a64_table.c lists them, as before"""
    import a64_lift
    base = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        if e in entries:
            return "", set()
        return base(self, e, texts)
    a64_lift.Lifter.emit_function = emit_function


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
