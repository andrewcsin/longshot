"""(longshot) The hook compiler: hook sites of the game, as data, compiled into the lifted code (the Modding API Spec, section 8.1;
the plan's milestone M2).

A site is a place in the game's code where the host can step in: the engine's own features (text speed, the field of view ...)
and, later, mods. Each supported game build has one table of them, nx2/sites/<the main module's build id>.toml, read here when
the game is lifted. A site names its place by a **signature**, the instruction words around it, not by an address, so it finds
itself again when the game is updated; a site whose signature does not match exactly once in its module stops the lift, with
the reason. A game build with no table gets no sites.

The table:

    [[site]]
    name = "textSpeed"                 # unique; what the host attaches a handler to (letters, digits and _)
    when = "after"                     # "after": once the instruction at the site has run, when it falls through to the next
                                       # (a taken branch skips it); "entry": first thing in the function the site starts
    signature = ["79400269/ffc003ff", "34000009"]   # instruction words, in order: 8 hex digits, "/" and a mask for the
                                       # bits that must match, or "*" for any word
    at = 1                             # which word of the signature the site is (0, the default: the first)
    module = "main"                    # the module searched (default main)
    address = "0x80b1e1b8"             # optional: where it is in this build, checked against the signature
    thread = "serial"                  # optional, for the script API: "serial" or "worker", where the code runs, when it is
                                       # known (left out: not known, so taken as a worker thread: no script filter there)
    note = "the letters' block of f_80b1e140"   # optional: what the place is

What a site compiles to: a byte of the host's (hos_sites[n], n the site's place in the table) and a call of
hos_site_call(c, n) when it is set, so a site no handler wants costs a load and a predicted branch, and its function keeps its
registers in C locals (nx2/guest_locals.py): a site does not move a function off the fast path. An "after" site is C
spliced after its instruction (Lifter.site_after, nx2/emit.py) that writes the locals back only when its byte is set, and
reads them again after the call (site_call); an "entry" site is a head line (nx2/emit.py's head hooks) whose call returns nonzero when the function is
done, and it returns at once; otherwise the function's locals are read again from the context, and it goes on. The host's side, the byte table, the call and the handlers by
name, comes with the first site.

`python -I nx2/hooks.py <exefs>` resolves the table of that game build and prints each site's address, without lifting."""
import os
import re
import sys

SITES_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sites")
KEYS = {"name", "when", "signature", "at", "module", "address", "thread", "note"}
WHEN = ("after", "entry")
THREADS = ("serial", "worker")
NAME = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,63}$")
WORD = re.compile(r"^([0-9a-fA-F]{8})(?:/([0-9a-fA-F]{8}))?$")


class SiteError(Exception):
    """a table that is not valid, or a site that does not resolve: the lift stops with it"""


class Site:
    def __init__(self, index, name, when, words, at, module, address, thread, note):
        self.index, self.name, self.when, self.words, self.at = index, name, when, words, at
        self.module, self.address, self.thread, self.note = module, address, thread, note
        self.pc = None   # (resolved: the site's address)

    def __repr__(self):
        return "Site(%s %s %s)" % (self.name, self.when, "%#x" % self.pc if self.pc is not None else "unresolved")


def parse_word(text):
    """(value, mask) of a signature word: "d503201f", "79400269/ffc003ff" or "*" """
    if text == "*":
        return 0, 0
    m = WORD.match(text)
    if not m:
        raise SiteError("signature word %r: 8 hex digits, then /mask (8 hex digits) or nothing, or *" % text)
    mask = int(m.group(2), 16) if m.group(2) else 0xFFFFFFFF
    value = int(m.group(1), 16)
    if value & ~mask:
        raise SiteError("signature word %r: the value has bits the mask leaves out" % text)
    return value, mask


def parse(table, where="the site table"):
    """[Site] of a table read by tomllib ({"site": [...]}; no key at all: no sites)"""
    unknown = set(table) - {"site"}
    if unknown:
        raise SiteError("%s: unknown top-level keys %s (only [[site]] entries)" % (where, sorted(unknown)))
    sites, names = [], set()
    for i, entry in enumerate(table.get("site", [])):
        label = "%s, site %d" % (where, i + 1)
        if not isinstance(entry, dict):
            raise SiteError("%s: not a table" % label)
        bad = set(entry) - KEYS
        if bad:
            raise SiteError("%s: unknown keys %s" % (label, sorted(bad)))
        for key in ("name", "when", "signature"):
            if key not in entry:
                raise SiteError("%s: no %s" % (label, key))
        name = entry["name"]
        if not isinstance(name, str) or not NAME.match(name):
            raise SiteError("%s: name %r: a letter, then letters, digits or _ (64 at most)" % (label, name))
        if name in names:
            raise SiteError("%s: %s is named twice" % (label, name))
        names.add(name)
        label = "%s (%s)" % (where, name)
        if entry["when"] not in WHEN:
            raise SiteError("%s: when = %r: one of %s" % (label, entry["when"], ", ".join(WHEN)))
        sig = entry["signature"]
        if not isinstance(sig, list) or not sig or not all(isinstance(w, str) for w in sig):
            raise SiteError("%s: signature: a list of words" % label)
        try:
            words = [parse_word(w) for w in sig]
        except SiteError as e:
            raise SiteError("%s: %s" % (label, e)) from None
        if not any(mask for _, mask in words):
            raise SiteError("%s: the signature has no word to match" % label)
        at = entry.get("at", 0)
        if not isinstance(at, int) or isinstance(at, bool) or not 0 <= at < len(words):
            raise SiteError("%s: at = %r: a word of the signature (0 to %d)" % (label, at, len(words) - 1))
        address = entry.get("address")
        if address is not None:
            try:
                address = int(address, 16) if isinstance(address, str) else None
            except ValueError:
                address = None
            if address is None:
                raise SiteError("%s: address: a hex string such as \"0x80b1e1b8\"" % label)
        thread = entry.get("thread")
        if thread is not None and thread not in THREADS:
            raise SiteError("%s: thread = %r: one of %s" % (label, thread, ", ".join(THREADS)))
        sites.append(Site(len(sites), name, entry["when"], words, at, entry.get("module", "main"), address, thread,
                          entry.get("note", "")))
    return sites


def table_path(build_id):
    return os.path.join(SITES_DIR, "%s.toml" % build_id.lower())


def load(build_id):
    """[Site] of a game build's table; [] when it has none (an unsupported build: no sites)"""
    import tomllib
    path = table_path(build_id) if build_id else None
    if not path or not os.path.isfile(path):
        return []
    with open(path, "rb") as f:
        try:
            table = tomllib.load(f)
        except tomllib.TOMLDecodeError as e:
            raise SiteError("%s: %s" % (os.path.relpath(path), e)) from None
    return parse(table, os.path.relpath(path))


def anchor(words):
    """the signature's word to search for: its first exact one (all 32 bits matched), else its first with any bits"""
    exact = [i for i, (_, mask) in enumerate(words) if mask == 0xFFFFFFFF]
    return exact[0] if exact else next(i for i, (_, mask) in enumerate(words) if mask)


def matches(code, base, words):
    """the addresses where the signature's words are, in code (bytes) at base, word-aligned, overlapping ones too. Found
    by its anchor word's bytes (bytes.find, fast over a large module), each candidate checked word by word"""
    import struct
    k = anchor(words)
    value, mask = words[k]
    found, n = [], len(words)
    if mask == 0xFFFFFFFF:
        key, at = struct.pack("<I", value), code.find(struct.pack("<I", value))
        while at >= 0:
            start = at - 4 * k
            if not (base + start) & 3 and start >= 0 and start + 4 * n <= len(code) and all(
                    (struct.unpack_from("<I", code, start + 4 * i)[0] & m) == v for i, (v, m) in enumerate(words)):
                found.append(base + start)
            at = code.find(key, at + 1)
        return found
    for start in range((-base) & 3, len(code) - 4 * n + 1, 4):   # (no exact word: every aligned place)
        if all((struct.unpack_from("<I", code, start + 4 * i)[0] & m) == v for i, (v, m) in enumerate(words)):
            found.append(base + start)
    return found


def struct_word(code, offset):
    import struct
    return struct.unpack_from("<I", code, offset)[0]


def never_falls(w):
    """B, BR, RET and the other unconditional register branches but BLR, BRK, HLT, UDF: an "after" site there would never run"""
    if (w & 0xFC000000) == 0x14000000:   # (B)
        return True
    if (w & 0xFE000000) == 0xD6000000 and (w & 0xFFFFFC1F) != 0xD63F0000 and (w & 0xFEFFF800) != 0xD63F0800:   # (BR, RET ...;
        # not BLR, nor BLRAAZ, BLRABZ, BLRAA, BLRAB: calls, which come back)
        return True
    return (w & 0xFFE0001F) in (0xD4200000, 0xD4400000) or (w & 0xFFFF0000) == 0   # (BRK, HLT, UDF)


def resolve(sites, modules):
    """each site's address (Site.pc), from modules: {name: (base, code bytes)} of each module's code. Raises SiteError
    naming every site that does not match exactly once, or whose address does not hold its signature"""
    errors = []
    for s in sites:
        if s.module not in modules:
            errors.append("%s: no module %s in this game" % (s.name, s.module))
            continue
        base, code = modules[s.module]
        found = matches(code, base, s.words)
        if len(found) != 1:
            errors.append("%s: its signature matches %d places in %s%s" % (
                s.name, len(found), s.module, " (" + ", ".join("%#x" % (a + 4 * s.at) for a in found[:4]) + ")" if found else ""))
            continue
        s.pc = found[0] + 4 * s.at
        if s.address is not None and s.address != s.pc:
            errors.append("%s: its signature is at %#x, its address says %#x" % (s.name, s.pc, s.address))
        elif s.when == "after" and never_falls(struct_word(code, s.pc - base)):
            errors.append("%s: an after site at %#x, a branch that never falls through to the next instruction"
                          % (s.name, s.pc))
    if errors:
        raise SiteError("hook sites that do not resolve (nx2/sites/, nx2/hooks.py):\n  " + "\n  ".join(errors))
    return sites


RELOAD = "\x01L0\x01"   # (a64_lift.SYNC_RELOAD of the first instruction: localize_regs reads every local again there)
TAIL_HERE, RELOAD_HERE = "\x01T*\x01", "\x01L*\x01"   # (the marks of the instruction an after site follows: after_text)


def site_call(s):
    """the C of an "after" site. hos_site_call's context is A64_NOESC, as every call lifted code makes (a64-kit's a64.h):
    without it the call "captures" the context in the whole function, the dormant path too, and the compiler reloads the
    context's registers after every guest store. Inside the branch a set byte takes, the instruction's own marks (after_text puts its index
    in): SYNC_TAIL writes back the locals that may differ from the context there, and the flags, so the handler reads the
    guest's state; SYNC_RELOAD reads them all again, so what it changed is what the function goes on with. The function keeps
    its locals, and a dormant site writes back nothing: a load of its byte and a branch"""
    return ("{ extern volatile unsigned char hos_sites[]; extern int hos_site_call(Ctx *A64_NOESC c, unsigned id); "
            "if (__builtin_expect(hos_sites[%d], 0)) { %s(void)hos_site_call(c, %du); %s} }   /* (nx2/hooks.py: site %s) */"
            % (s.index, TAIL_HERE, s.index, RELOAD_HERE, s.name))


SITE_ID = re.compile(r"hos_site_call\(c, (\d+)u\)")


def count(lifter, c_text):
    """one written place more for each site in c_text, in the lifter's counters (which come back from the emit's worker
    processes): check_written reads them"""
    for n in SITE_ID.findall(c_text):
        key = "hook_site %s" % n
        lifter.stats[key] = lifter.stats.get(key, 0) + 1


def after_text(lifter, c_text, i):
    """(nx2/emit.py) an after site's C (Lifter.site_after) for the instruction of index i: its marks made that
    instruction's. Counted"""
    count(lifter, c_text)
    return c_text.replace(TAIL_HERE, "\x01T%d\x01" % i).replace(RELOAD_HERE, "\x01L%d\x01" % i)


def check_written(lifter):
    """(nx2/lift.py, after the code is written) stops the lift when a site was written into no function: its table did not
    reach the emit (nx2/chunks.py EMIT_TABLES), or its place is in no function's code. Else a line: the sites, and how many
    of their functions have locals (each of the others is in Lifter.no_local for a reason of its own: not seen to run, a
    patch in it ...; a site does not put it there)"""
    sites = getattr(lifter, "hook_sites", None) or []
    lost = [s.name for s in sites if not lifter.stats.get("hook_site %d" % s.index)]
    if lost:
        raise SystemExit("hooks: sites written into no function: %s" % ", ".join(lost))
    if sites:
        entries = sorted(lifter.funcs)
        import bisect

        def owner(pc):
            if pc in lifter.funcs:
                return pc
            i = bisect.bisect_right(entries, pc) - 1
            return entries[i] if i >= 0 and pc in lifter.funcs[entries[i]][0] else None
        kept = [s for s in sites if owner(s.pc) in lifter.no_local]
        print("hooks: %d sites written, %d in functions with locals%s" % (
            len(sites), len(sites) - len(kept),
            "; in the context: " + ", ".join("%s (f_%08x)" % (s.name, owner(s.pc)) for s in kept) if kept else ""))


def site_head(s):
    """the head line of an "entry" site. It goes in before the function's locals are declared (nx2/emit.py), and they are
    declared, loaded from the context, above it: after a call that lets the function go on, the RELOAD mark reads them
    again, so what the handler changed in the context is what the function sees"""
    return ("    { extern volatile unsigned char hos_sites[]; extern int hos_site_call(Ctx *A64_NOESC c, unsigned id); "
            "if (__builtin_expect(hos_sites[%d], 0)) { if (hos_site_call(c, %du)) return; %s} }   /* (nx2/hooks.py: site %s) */"
            % (s.index, s.index, RELOAD, s.name))


def entry_head(lifter, e):
    """(nx2/emit.py's head hook "site_entry") the entry sites' line, or None. From lifter.site_entries, which the emit's
    new processes get with nx2/chunks.py's EMIT_TABLES (they run nx2/lift.py's module level again, not install). A PLT
    stub's head lines are spliced into its finished text, where no mark is expanded any more: its line has none (a stub
    has no locals to read again)"""
    line = (getattr(lifter, "site_entries", None) or {}).get(e)
    if line is None:
        return None
    count(lifter, line)
    return line.replace(RELOAD, "") if e in lifter.plt else line


def install_emit():
    """the head hook, from nx2/lift.py's module level (as nx2/entry_hooks.py's): every emit process registers it"""
    import emit
    emit.install()
    emit.add("head", "site_entry", entry_head)


SITES_C = "a64_sites.c"   # (in the lift's gen folder, compiled by nx2/build.py)
SITES_MAX = 512   # (host/hook_sites.c's table: a lift with more is refused, not cut short)


def write(gen, sites):
    """a64_sites.c: the sites' count, names (which host/hook_sites.c attaches handlers by) and kinds, and the byte of each
    that the lifted code reads (hos_sites). Written by every lift, with no sites too"""
    if len(sites) > SITES_MAX:
        raise SystemExit("hooks: %d sites, more than host/hook_sites.c holds (SITES_MAX %d)" % (len(sites), SITES_MAX))
    names = "".join('    "%s",\n' % s.name for s in sites)
    kinds = "".join("%d, " % (s.when == "entry") for s in sites)
    text = ("/* Generated by nx2/hooks.py: this lift's hook sites (nx2/sites/), in their order. Do not edit. */\n"
            "const unsigned a64_site_count = %du;\n"
            "const char *const a64_site_names[] = {\n%s    0\n};\n"
            "const unsigned char a64_site_entry[] = {%s0};   /* (1: an entry site, whose handler may end its function) */\n"
            "volatile unsigned char hos_sites[%d];   /* (set while a site has a handler: host/hook_sites.c) */\n"
            % (len(sites), names, kinds, len(sites) + 1))
    path = os.path.join(gen, SITES_C)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return path


def install(lifter, img, build_id):
    """the build's sites resolved and put into the lift: "after" ones into lifter.site_after (not Lifter.after, whose C
    makes its function keep the context: nx2/guest_locals.py keep_spliced), "entry" ones as head lines.
    Returns the sites; stops the lift when the table is not valid or a site does not resolve"""
    try:
        sites = load(build_id)
        if sites:
            modules = {name: (lo, img.read(lo, hi - lo)) for lo, hi, name in img.code}
            resolve(sites, modules)
    except SiteError as e:
        raise SystemExit("hooks: %s" % e) from None
    entries = lifter.site_entries = {}
    after = lifter.site_after = {}
    lifter.hook_sites = sites   # (for write: nx2/lift.py)
    for s in sites:
        if s.when == "after":
            after[s.pc] = (after[s.pc] + "\n" if s.pc in after else "") + site_call(s)
        else:
            if s.pc not in img.entries:
                raise SystemExit("hooks: %s: an entry site at %#x, where no function starts" % (s.name, s.pc))
            entries[s.pc] = (entries[s.pc] + "\n" if s.pc in entries else "") + site_head(s)
    print("hooks: %d sites (%s)" % (len(sites), os.path.relpath(table_path(build_id)) if build_id else "no build id"))
    return sites


def main():
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import kit  # noqa: F401  (a64-kit on the path)
    import nso
    import image
    img = image.EdenImage(sys.argv[1])   # (the lift's own layout, nx2/lift.py --layout eden: main at 0x80020000)
    build = next((m.build_id for m in nso.load_exefs(sys.argv[1]) if m.name == "main"), "")
    try:
        sites = load(build)
        resolve(sites, {name: (lo, img.read(lo, hi - lo)) for lo, hi, name in img.code})
    except SiteError as e:
        sys.exit(str(e))
    print("%d sites for build %s" % (len(sites), build))
    for s in sites:
        print("  %-24s %-5s %#x" % (s.name, s.when, s.pc))


if __name__ == "__main__":
    main()
