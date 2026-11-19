"""(longshot) The hook compiler: hook sites of the game, as data, compiled into the lifted code (the Modding API Spec, sections
8.1 and 8.3; the plan's milestone M2).

A site is a place in the game's code where the host can step in: the engine's own features (features/: text speed, the field
of view ...) and, later, mods. Each site is a file of its own, nx2/sites/<name>.toml, so a change that adds one adds a file and
touches no other change's lines; the lift reads them all. A site names its place by a **signature**, the instruction words
around it, and says where that is in each game build it supports: a site whose signature does not match exactly once in its
module, or matches elsewhere than the address it gives, stops the lift with the reason. A game build no site names gets none.

A site's file (its name, the file's: what features attach to; letters, digits and _):

    when = "after"                     # "after": once the instruction at the site has run, when it falls through to the next
                                       # (a taken branch skips it); "entry": first thing in the function the site starts
    signature = ["79400269/ffc003ff", "34000009"]   # instruction words, in order: 8 hex digits, "/" and a mask for the
                                       # bits that must match, or "*" for any word
    at = 1                             # which word of the signature the site is (0, the default: the first)
    module = "main"                    # the module searched (default main)
    thread = "serial"                  # optional, for the script API: "serial" or "worker", where the code runs, when it is
                                       # known (left out: not known, so taken as a worker thread: no script filter there)
    note = "..."                       # optional: what the place is

    [builds.e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348]   # each game build it is in (the main module's build id)
    address = "0x80b1e1b8"             # the site, checked against the signature
    function = "0x80b1e140"            # the function it is in, checked by the lift (check_written): what nx2/features.py
                                       # audits the features by, without the game

What a site compiles to: a byte of its own, hos_site_<name>, and a call of hos_site_call(c, hos_site_id_<name>) when it
is set (a build's sites are numbered in name order, in a64_sites.c alone, so a new site changes no other site's function), so a site no handler wants costs a load and a predicted branch, and its function keeps its
registers in C locals (nx2/guest_locals.py): a site does not move a function off the fast path. An "after" site is C spliced
after its instruction (Lifter.site_after, nx2/emit.py) that writes the locals back only when its byte is set, and reads them
again after the call (site_call); an "entry" site is a head line (nx2/emit.py's head hooks) whose call returns nonzero when
the function is done, and it returns at once; otherwise the function's locals are read again from the context, and it goes
on. The host's side, the byte table, the call and the handlers by name: host/hook_sites.c; which handlers: features/.

`python -I nx2/hooks.py <exefs>` resolves the sites of that game build and prints each site's address, without lifting."""
import os
import re
import sys

SITES_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sites")
KEYS = {"when", "signature", "at", "module", "thread", "note", "builds"}
BUILD_KEYS = {"address", "function"}
WHEN = ("after", "entry")
THREADS = ("serial", "worker")
NAME = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,63}$")
WORD = re.compile(r"^([0-9a-fA-F]{8})(?:/([0-9a-fA-F]{8}))?$")
BUILD = re.compile(r"^[0-9a-f]{40}$")


class SiteError(Exception):
    """a table that is not valid, or a site that does not resolve: the lift stops with it"""


class Declared:
    """a site as its file declares it: builds is {build id: (address, function)}"""
    def __init__(self, name, when, words, at, module, thread, note, builds):
        self.name, self.when, self.words, self.at, self.module = name, when, words, at, module
        self.thread, self.note, self.builds = thread, note, builds


class Site:
    """a site of one game build, as the lift compiles it: index is its place among the build's sites (by name)"""
    def __init__(self, index, name, when, words, at, module, address, thread, note, function=None):
        self.index, self.name, self.when, self.words, self.at = index, name, when, words, at
        self.module, self.address, self.thread, self.note, self.function = module, address, thread, note, function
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


def hex_address(value):
    try:
        return int(value, 16) if isinstance(value, str) and value.lower().startswith("0x") else None
    except ValueError:
        return None


def parse(name, entry, where=None):
    """the Declared site of one file's table (read by tomllib), named by its file"""
    label = where or name
    if not isinstance(name, str) or not NAME.match(name):
        raise SiteError("%s: the name %r: a letter, then letters, digits or _ (64 at most)" % (label, name))
    if not isinstance(entry, dict):
        raise SiteError("%s: not a table" % label)
    bad = set(entry) - KEYS
    if bad:
        raise SiteError("%s: unknown keys %s" % (label, sorted(bad)))
    for key in ("when", "signature", "builds"):
        if key not in entry:
            raise SiteError("%s: no %s" % (label, key))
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
    thread = entry.get("thread")
    if thread is not None and thread not in THREADS:
        raise SiteError("%s: thread = %r: one of %s" % (label, thread, ", ".join(THREADS)))
    module = entry.get("module", "main")
    if not isinstance(module, str):
        raise SiteError("%s: module: a module's name" % label)
    builds_in = entry["builds"]
    if not isinstance(builds_in, dict) or not builds_in:
        raise SiteError("%s: builds: a table per game build ([builds.<build id>], with address and function)" % label)
    builds = {}
    for build, place in builds_in.items():
        blabel = "%s, build %s" % (label, build)
        if not BUILD.match(build):
            raise SiteError("%s: a build id is 40 lower-case hex digits" % blabel)
        if not isinstance(place, dict):
            raise SiteError("%s: not a table (address and function)" % blabel)
        bad = set(place) - BUILD_KEYS
        if bad:
            raise SiteError("%s: unknown keys %s" % (blabel, sorted(bad)))
        found = []
        for key in ("address", "function"):
            v = hex_address(place.get(key))
            if v is None:
                raise SiteError("%s: %s: a hex string such as \"0x80b1e1b8\"" % (blabel, key))
            found.append(v)
        address, function = found
        if address & 3 or function & 3:
            raise SiteError("%s: address and function are instruction addresses (a multiple of 4)" % blabel)
        if function > address:
            raise SiteError("%s: the function starts after the site" % blabel)
        if entry["when"] == "entry" and address != function:
            raise SiteError("%s: an entry site is the start of its function: address and function the same" % blabel)
        builds[build] = (address, function)
    return Declared(name, entry["when"], words, at, module, thread, entry.get("note", ""), builds)


def catalogue(folder=None):
    """{name: Declared} of every site in nx2/sites/ (a file each, named by the site), in name order. Stops with every file
    that is not valid, and with names that differ only by case (one file system's files are another's one file)"""
    import tomllib
    folder = folder or SITES_DIR
    out, errors, lower = {}, [], {}
    names = sorted(f for f in os.listdir(folder) if f.endswith(".toml")) if os.path.isdir(folder) else []
    for f in names:
        name, where = f[:-5], os.path.join(os.path.basename(folder), f)
        if name.lower() in lower:
            errors.append("%s: the same name as %s but for its case" % (where, lower[name.lower()]))
            continue
        lower[name.lower()] = f
        try:
            with open(os.path.join(folder, f), "rb") as fh:
                out[name] = parse(name, tomllib.load(fh), where)
        except tomllib.TOMLDecodeError as e:
            errors.append("%s: %s" % (where, e))
        except SiteError as e:
            errors.append(str(e))
    places = {}
    for name, d in out.items():
        for build, (address, _) in d.builds.items():
            other = places.setdefault((build, address, d.when), name)
            if other != name:
                errors.append("%s and %s: the same place (%s at %#x in build %s): one site, which features share"
                              % (other, name, d.when, address, build[:12]))
    if errors:
        raise SiteError("hook sites that are not valid (nx2/sites/, nx2/hooks.py):\n  " + "\n  ".join(errors))
    return out


def load(build_id, folder=None):
    """[Site] of one game build: the sites that name it, in name order (their numbers, hos_sites[n]); [] for a build none
    names (an unsupported build: no sites)"""
    if not build_id:
        return []
    return for_build(catalogue(folder).values(), build_id)


def for_build(declared, build_id):
    """[Site] of one build, of the Declared sites that name it, numbered in the order given"""
    b = build_id.lower()
    found = [d for d in declared if b in d.builds]
    return [Site(i, d.name, d.when, d.words, d.at, d.module, d.builds[b][0], d.thread, d.note, d.builds[b][1])
            for i, d in enumerate(found)]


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


def declared(s):
    """the names a site's C reads, declared: its byte and its number (a64_sites.c), and the host's call, whose context
    parameter is A64_NOESC as every call lifted code makes (a64-kit's a64.h): without it the call "captures" the context in
    the whole function, the dormant path too, and the compiler reloads the context's registers after every guest store"""
    return ("extern volatile unsigned char hos_site_%s; extern const unsigned hos_site_id_%s; "
            "extern int hos_site_call(Ctx *A64_NOESC c, unsigned id);" % (s.name, s.name))


def site_call(s):
    """the C of an "after" site. Inside the branch a set byte takes, the instruction's own marks (after_text puts its index
    in): SYNC_TAIL writes back the locals that may differ from the context there, and the flags, so the handler reads the
    guest's state; SYNC_RELOAD reads them all again, so what it changed is what the function goes on with. The function keeps
    its locals, and a dormant site writes back nothing: a load of its byte and a branch. The C names the site, not its
    number, so another site added changes nothing here"""
    return ("{ %s if (__builtin_expect(hos_site_%s, 0)) { %s(void)hos_site_call(c, hos_site_id_%s); %s} }   "
            "/* (nx2/hooks.py: site %s) */" % (declared(s), s.name, TAIL_HERE, s.name, RELOAD_HERE, s.name))


SITE_ID = re.compile(r"hos_site_call\(c, hos_site_id_(\w+)\)")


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
    reach the emit (nx2/chunks.py EMIT_TABLES), or its place is in no function's code; or when a site is not in the function
    its file declares for this build. Else a line: the sites, and how many
    of their functions have locals (each of the others is in Lifter.no_local for a reason of its own: not seen to run, a
    patch in it ...; a site does not put it there)"""
    sites = getattr(lifter, "hook_sites", None) or []
    lost = [s.name for s in sites if not lifter.stats.get("hook_site %s" % s.name)]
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
        # (the declared function's own code must hold the site: the lifter's nearest entry below it may be a return
        # address it starts a piece at, a setjmp's, and not the function's start)
        wrong = ["%s: declares the function %#x, which %s" % (
                     s.name, s.function, "the lift does not start a function at" if s.function not in lifter.funcs else
                     "does not hold the site (the lift's nearest function start below it: %s)"
                     % ("%#x" % owner(s.pc) if owner(s.pc) is not None else "none"))
                 for s in sites if s.function is not None
                 and not (s.function in lifter.funcs and s.pc in lifter.funcs[s.function][0])]
        if wrong:   # (nx2/features.py audits by the declared functions, without the game: they must be the lift's)
            raise SystemExit("hooks: sites in another function than their file says (nx2/sites/):\n  " + "\n  ".join(wrong))
        kept = [s for s in sites if (s.function if s.function is not None else owner(s.pc)) in lifter.no_local]
        print("hooks: %d sites written, %d in functions with locals%s" % (
            len(sites), len(sites) - len(kept),
            "; in the context: " + ", ".join("%s (f_%08x)" % (s.name, s.function if s.function is not None else owner(s.pc))
                                             for s in kept) if kept else ""))


def site_head(s):
    """the head line of an "entry" site. It goes in before the function's locals are declared (nx2/emit.py), and they are
    declared, loaded from the context, above it: after a call that lets the function go on, the RELOAD mark reads them
    again, so what the handler changed in the context is what the function sees"""
    return ("    { %s if (__builtin_expect(hos_site_%s, 0)) { if (hos_site_call(c, hos_site_id_%s)) return; %s} }   "
            "/* (nx2/hooks.py: site %s) */" % (declared(s), s.name, s.name, RELOAD, s.name))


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
    """a64_sites.c: the sites' count, names (which host/hook_sites.c attaches handlers by) and kinds; for each the byte the
    lifted code reads (hos_site_<name>, set while it has a handler) and its number (hos_site_id_<name>), and the bytes in
    order for the host. Written by every lift, with no sites too"""
    if len(sites) > SITES_MAX:
        raise SystemExit("hooks: %d sites, more than host/hook_sites.c holds (SITES_MAX %d)" % (len(sites), SITES_MAX))
    names = "".join('    "%s",\n' % s.name for s in sites)
    kinds = "".join("%d, " % (s.when == "entry") for s in sites)
    own = "".join("volatile unsigned char hos_site_%s;\nconst unsigned hos_site_id_%s = %du;\n" % (s.name, s.name, s.index)
                  for s in sites)
    bytes_ = "".join("&hos_site_%s, " % s.name for s in sites)
    text = ("/* Generated by nx2/hooks.py: this lift's hook sites (nx2/sites/), in their order. Do not edit. */\n"
            "const unsigned a64_site_count = %du;\n"
            "const char *const a64_site_names[] = {\n%s    0\n};\n"
            "const unsigned char a64_site_entry[] = {%s0};   /* (1: an entry site, whose handler may end its function) */\n"
            "%s"
            "volatile unsigned char *const a64_site_bytes[] = {%s0};   /* (host/hook_sites.c sets them) */\n"
            % (len(sites), names, kinds, own, bytes_))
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
    print("hooks: %d sites of build %s (nx2/sites/)" % (len(sites), build_id[:12] if build_id else "(none)"))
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
