"""longshot-builder, the builder players' builders run (builder/README.md, "longshot-builder"), built from builder/ as one program
per system with the pinned Rust (scripts/renhdrum.py's RUST: each part's SHA-256 checked, kept in --cache) and the
crates Cargo.lock pins (each checked by its SHA-256; nothing else is asked of the network). Python's standard
library only.

    python -I scripts/longshot_builder.py build [--target linux|windows] [--profile dist|release] [--llvm-mingw <folder>]
                                              [--linker <cc>] [--cache <folder>] [--out <file>] [--jobs N]
                                              [--sources <archive>]
    python -I scripts/longshot_builder.py sources --out <archive> --version <name> [--third-party-objects <folder>]
                                                [--add <path in the tree>=<file> ...] [--tool <name>=<folder> ...]
    python -I scripts/longshot_builder.py unpack <archive> <folder>
    python -I scripts/longshot_builder.py check <file>
    python -I scripts/longshot_builder.py llvm-mingw [<folder>] [--name] [--host windows|linux]
    python -I scripts/longshot_builder.py fetch-bases --platform <p> --channel nightly|stable --not <tag> --out <folder>
                                                    [--api <url>] [--repo <owner/name>] [--keep 5]
    python -I scripts/longshot_builder.py deltas <full file> --version <tag> --channel nightly|stable --platform <p>
                                               --bases <folder> --out <folder> [--stamps <json file>]

A release's longshot-builder is self-contained: `sources` makes the archive of everything a player's PC compiles the game
from (SOURCES: the tracked host/, gpu/, the third_party/ the compile reads, the assets the build reads; the release's
name as VERSION; the third-party objects `longshot-builder compile --third-party-objects` made, as third_party_objects/;
--add: a file built for the release, such as RenHDrum's library or the prebuilt SDL DLLs; --tool: a build tool's folder),
as members each compressed apart (tree/<top folder> and tools/<name>: a release whose tools or most sources did not
change has the same bytes there, so a delta from it is small), the same files giving the same bytes, and `build
--sources` embeds it (builder/crates/longshot-builder/build.rs; the format:
builder/crates/build-driver/src/sources.rs, which unpacks it into the player's cache at the first use). `unpack` reads one
back, as the program would (a release's check of its archive). `llvm-mingw`: llvm-mingw unpacked into <folder>, its
SHA-256 checked, and its folder printed (--name: only its name, a cache key); --host windows is tools.lock's, linux the
same release's Linux build (scripts/windows/deps.sh pins it), which CI makes the Windows files with.

The release's files, per platform (linux-x64, windows-x64): the full program, NAME % (version, platform) (.exe on
Windows); a delta from each of the last KEEP releases of its channel, `zstd --patch-from=<that release's full file>
--long=LONG` of the full file, DELTA % (from, version, platform); and the manifest, MANIFEST % (version, platform):

    {"v": 1, "version": <tag>, "channel": "nightly" | "stable", "platform": <p>,
     "full": {"name", "size", "sha256"},
     "deltas": [{"from": <older tag>, "from_sha256": <its full file's>, "name", "size", "sha256", "long": LONG}],
     "stamps": {...}}                         (`longshot-builder stamps`' answer, when given)

A launcher with an earlier full file whose SHA-256 a delta names downloads that delta, checks it, runs `zstd -d
--long=LONG --patch-from=<its file> <delta>` (any zstd 1.4.5 or later, with a window of 2^LONG), and checks the result
against "full"'s SHA-256; else it downloads the full file. `fetch-bases` gets the earlier full files from the
release pages (newest first, the same channel: nightly-* tags for nightly, vX.Y.Z for stable), each checked against
the manifest it was published with.

`build` compiles the longshot-builder package with Cargo.toml's profile (dist, the release's: fat LTO, one codegen
unit; release, a developer's quicker one):
- linux (the default elsewhere): x86_64-unknown-linux-musl, static, so it runs on any Linux system whatever its C
  library (any distribution's, the Steam Deck's); linked by --linker (default cc), with Rust's own musl start files;
- windows (the default on Windows): x86_64-pc-windows-gnullvm, linked by llvm-mingw (--llvm-mingw, else LONGSHOT_MINGW),
  the one the game is built with, its unwinder linked in and the C runtime Windows' own UCRT.
No time stamp and no path of this machine go in. Its output (--out, default build-<system>/longshot-builder[.exe]) is
checked as `check` checks it: x86-64, and a Linux program with no library to load, a Windows one with Windows' own only.

The release builds both in CI (.forgejo/workflows/build-linux.yml, build-windows.yml) and publishes them as they are:
longshot-builder-<version>-linux-x64 and longshot-builder-<version>-windows-x64.exe. A developer runs `cargo build
--release -p longshot-builder` in builder/ with mise's Rust instead (scripts/devtools/packs.py does), which carries no
sources and builds from the checkout (--root).
"""
import argparse
import hashlib
import io
import os
import shutil
import struct
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import helpers  # noqa: E402
import renhdrum  # noqa: E402
from helpers import ROOT  # noqa: E402

RUST_DIR = os.path.join(ROOT, "builder")   # (the builder's crates; the Cargo workspace and its Cargo.lock are the root's)
TARGETS = {"linux": "x86_64-unknown-linux-musl", "windows": "x86_64-pc-windows-gnullvm"}
STD = {"linux": "linux-musl", "windows": "windows"}   # (renhdrum.RUST_STD's keys)
NAMES = {"linux": "longshot-builder", "windows": "longshot-builder.exe"}
PROFILES = ("dist", "release")
PT_INTERP = 3
NAME = "longshot-builder-%s-%s"                   # (version, platform): + ".exe" on Windows
DELTA = "longshot-builder-%s-to-%s-%s.zst-patch"   # (from, version, platform)
MANIFEST = "longshot-builder-%s-%s.json"
KEEP = 5
LONG = 30   # (the delta's window log: 1 GB, past any full file; LongshotLauncher's LongshotBuildRelease.DeltaWindowLog)
PLATFORMS = {"linux-x64": "", "windows-x64": ".exe"}
API = "https://git.magicbean.dev/api/v1"
REPO = "MagicBeanDev/Longshot"
# (the tree a player's build reads, as tracked: the game's sources, the third-party code it compiles and the licences the
# game folder gets, the assets the finish makes its files from. Not the third-party code only developers build
# (Tracy's client, FidelityFX SDK's shader sources) nor RenHDrum's Rust sources: its built library comes with --add)
SOURCES = ("host", "gpu", "third_party", "assets/profiles", "assets/pipeline_states", "assets/prompt_faces",
           "assets/longshot.png", "assets/longshot.ico", "assets/addresses.ini", "LICENSE", "tools.lock")
LEFT_OUT = ("third_party/a64-kit/", "third_party/tracy/", "third_party/fidelityfx-sdk/", "third_party/renhdrum/src/",
            "third_party/renhdrum/vendor/", "third_party/renhdrum/Cargo.", "third_party/renhdrum/build.rs")
MAGIC = b"LSSRC01\n"        # (a member: builder/crates/build-driver/src/sources.rs)
PACK_MAGIC = b"LSPAK02\n"   # (the pack of members)
ZSTD_LEVEL = 19
# llvm-mingw's Linux build, the same release as tools.lock's (its pin is scripts/windows/deps.sh's LLVM_MINGW_VER and
# LLVM_MINGW_LINUX_SHA256, written there only): CI has no Windows runner, so the Windows longshot-builder, the Windows
# renderer and dav1d are compiled on Linux with it.


def linux_llvm_mingw():
    """(version, folder in the archive, SHA-256, URL) of llvm-mingw's Linux build, as scripts/windows/deps.sh pins it"""
    with open(os.path.join(ROOT, "scripts", "windows", "deps.sh"), encoding="utf-8") as f:
        pins = dict(re.findall(r"^(LLVM_MINGW_VER|LLVM_MINGW_LINUX_SHA256)=([0-9a-f]+)$", f.read(), re.M))
    if len(pins) != 2:
        fail("scripts/windows/deps.sh pins no LLVM_MINGW_VER and LLVM_MINGW_LINUX_SHA256")
    version = pins["LLVM_MINGW_VER"]
    prefix = "llvm-mingw-%s-ucrt-ubuntu-22.04-x86_64" % version
    url = "https://github.com/mstorsjo/llvm-mingw/releases/download/%s/%s.tar.xz" % (version, prefix)
    return version, prefix, pins["LLVM_MINGW_LINUX_SHA256"], url


def fail(message):
    print("longshot_builder: " + message, file=sys.stderr)
    raise SystemExit(1)


def elf_interpreter(data):
    """Whether a 64-bit ELF asks for a program interpreter (a dynamic one: ld-linux, which a static program has none of)"""
    phoff = int.from_bytes(data[32:40], "little")
    phentsize, phnum = int.from_bytes(data[54:56], "little"), int.from_bytes(data[56:58], "little")
    return any(int.from_bytes(data[phoff + i * phentsize:phoff + i * phentsize + 4], "little") == PT_INTERP
               for i in range(phnum))


def problems(data, target):
    """What makes the program unusable on a player's PC of target's system: [] when nothing does"""
    is_elf = data[:4] == b"\x7fELF"
    if target == "windows":
        if is_elf:
            return ["a Linux (ELF) program, not a Windows one (--target windows)"]
        machine, imports, _ = renhdrum.pe_info(data)
        out = [] if machine == 0x8664 else ["machine %#x, not x86-64" % machine]
        return out + ["needs %s, which is not part of Windows: a player would need it installed" % i
                      for i in imports if not renhdrum.SYSTEM_IMPORT.match(i)]
    if not is_elf:
        return ["not a Linux (ELF) program (--target linux)"]
    machine, needed, _ = renhdrum.elf_info(data)
    out = [] if machine == 62 else ["machine %#x, not x86-64" % machine]
    out += ["needs %s: a static program needs no library" % n for n in needed]
    if elf_interpreter(data):
        out.append("asks for a program interpreter: not a static program")
    return out


def cmd_check(a):
    if not os.path.isfile(a.file):
        fail("%s is not there (python -I scripts/longshot_builder.py build makes it)" % a.file)
    with open(a.file, "rb") as f:
        data = f.read()
    target = a.target or ("windows" if a.file.lower().endswith(".exe") else "linux")
    print("%s: %d bytes, sha256 %s" % (a.file, len(data), hashlib.sha256(data).hexdigest()))
    bad = problems(data, target)
    for p in bad:
        print("  " + p)
    print("  usable" if not bad else "  not usable")
    return 1 if bad else 0


def tracked(paths):
    """The files tracked under paths, relative with /: jj's in a jj checkout, else git's"""
    if os.path.isdir(os.path.join(ROOT, ".jj")):
        out = subprocess.run(["jj", "file", "list", "--ignore-working-copy", "-r", "@"] + list(paths), cwd=ROOT,
                             capture_output=True, text=True)
        if out.returncode == 0:
            # (jj's working copy, as the last jj command saw it: `jj status` first takes in what changed since)
            return sorted(l.strip().replace("\\", "/") for l in out.stdout.splitlines() if l.strip())
    return sorted(helpers.git_files(*paths, root=ROOT))


def zstd_program():
    """The zstd program (1.4.5 or later: --patch-from), which makes the pack's members, reads them back and makes the
    deltas"""
    return shutil.which("zstd") or fail("no zstd program (zstd 1.4.5 or later): install it")


def compress(raw):
    """raw as one zstd frame at ZSTD_LEVEL, with its checksum, the same bytes each time (one thread)"""
    r = subprocess.run([zstd_program(), "-%d" % ZSTD_LEVEL, "-T1", "-q", "-c", "--check"], input=raw, capture_output=True)
    if r.returncode:
        fail("zstd failed: %s" % r.stderr.decode(errors="replace")[-300:])
    return r.stdout


def archive_entries(version, objects=None, extra=()):
    """[(path in the tree, bytes or file, executable)], sorted: the tracked SOURCES but LEFT_OUT, VERSION, the third-party
    objects (third_party_objects/) and extra (path=file)"""
    entries = {}
    for rel in tracked([p for p in SOURCES if os.path.exists(os.path.join(ROOT, p))]):
        if rel.startswith(LEFT_OUT) or not os.path.isfile(os.path.join(ROOT, rel)):
            continue
        full = os.path.join(ROOT, rel)
        entries[rel] = (full, os.access(full, os.X_OK))
    entries["VERSION"] = ((version + "\n").encode(), False)
    if objects:
        if not os.path.isfile(os.path.join(objects, "set.json")):
            fail("%s has no set.json (longshot-builder compile --third-party-objects makes it)" % objects)
        for rel, full in helpers.walk_files(objects):
            entries["third_party_objects/" + rel] = (full, False)
    for spec in extra:
        rel, _, full = spec.partition("=")
        if not rel or not os.path.isfile(full):
            fail("--add %s: not <path in the tree>=<file>" % spec)
        entries[rel.replace("\\", "/")] = (full, os.access(full, os.X_OK))
    if not any(r.startswith("assets/pipeline_states/") and r.endswith(".bin.xz") for r in entries):
        fail("assets/pipeline_states/ holds no pipeline state list: a release ships them")
    return sorted((rel, data, x) for rel, (data, x) in entries.items())


def member(entries):
    """A member's bytes before compression (sources.rs's format): its files"""
    out = io.BytesIO()
    out.write(MAGIC)
    for rel, data, mode in entries:   # (mode: False/0 plain, True/1 executable, 2 a link, data its target)
        if not isinstance(data, bytes):
            with open(data, "rb") as f:
                data = f.read()
        name = rel.encode("utf-8")
        out.write(struct.pack("<H", len(name)) + name + bytes([int(mode)]) + struct.pack("<Q", len(data)))
        out.write(hashlib.sha256(data).digest())
        out.write(data)
    out.write(struct.pack("<HQ", 0, len(entries)))
    return out.getvalue()


def link_inside(rel, target):
    """A link at rel to target stays inside its folder (sources.rs's link_inside)"""
    if not target or target.startswith("/") or "\\" in target or ":" in target:
        return False
    depth = rel.count("/")
    for c in target.split("/"):
        depth += {"": 0, ".": 0, "..": -1}.get(c, 1)
        if depth < 0:
            return False
    return True


def tool_entries(folder):
    """[(path, file or link target, mode)] of a tool's folder, its relative links kept as links (mode 2)"""
    out = []
    for top, dirs, names in os.walk(folder):
        for name in sorted(dirs + names):
            full = os.path.join(top, name)
            rel = os.path.relpath(full, folder).replace(os.sep, "/")
            if os.path.islink(full):
                target = os.readlink(full)
                if not link_inside(rel, target):
                    fail("%s: %s links outside the tool (%s)" % (folder, rel, target))
                out.append((rel, target.encode("utf-8"), 2))
            elif os.path.isfile(full):
                out.append((rel, full, 1 if os.access(full, os.X_OK) else 0))
        dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(top, d))]
    return sorted(out)


def group(rel):
    """The tree member a file goes in: tree/<its top folder> (third_party/<name>, the objects by their top folder too:
    a change compresses again only its own part), tree/files for the top-level files"""
    parts = rel.split("/")
    if len(parts) == 1:
        return "tree/files"
    if parts[0] in ("third_party", "assets", "gpu") and len(parts) > 2:
        return "tree/%s-%s" % (parts[0], parts[1])
    return "tree/" + parts[0]


def make_pack(members):
    """[(name, compressed bytes)] as the pack (sources.rs's format)"""
    head = io.BytesIO()
    head.write(PACK_MAGIC + struct.pack("<I", len(members)))
    off = len(PACK_MAGIC) + 4 + sum(2 + len(n.encode()) + 48 for n, _ in members)
    for name, data in members:
        n = name.encode()
        head.write(struct.pack("<H", len(n)) + n + struct.pack("<QQ", off, len(data)) + hashlib.sha256(data).digest())
        off += len(data)
    return head.getvalue() + b"".join(d for _, d in members)


def cmd_sources(a):
    entries = archive_entries(a.version, a.third_party_objects, a.add or ())
    groups = {}
    for e in entries:
        groups.setdefault(group(e[0]), []).append(e)
    members, raw_size, files = [], 0, len(entries)
    for name in sorted(groups):
        raw = member(groups[name])
        raw_size += len(raw)
        members.append((name, compress(raw)))
    tools = list(a.tool or ())
    for d in a.tools or ():   # (a bundle's tools/: each folder a tool)
        tools += ["%s=%s" % (n, os.path.join(d, n)) for n in sorted(os.listdir(d)) if os.path.isdir(os.path.join(d, n))]
    for spec in tools:
        name, _, folder = spec.partition("=")
        if not name or not os.path.isdir(folder):
            fail("--tool %s: not <name>=<folder>" % spec)
        tool = tool_entries(folder)
        raw = member(tool)
        raw_size += len(raw)
        files += len(tool)
        members.append(("tools/" + name, compress(raw)))
    data = make_pack(members)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out + ".new", "wb") as f:
        f.write(data)
    os.replace(a.out + ".new", a.out)
    print("longshot_builder: %s: %d members, %d files, %d MB, %d MB compressed, sha256 %s" % (
        a.out, len(members), files, raw_size >> 20, len(data) >> 20, hashlib.sha256(data).hexdigest()))
    return 0


def decompress(data):
    r = subprocess.run([zstd_program(), "-d", "-q", "-c"], input=data, capture_output=True)
    if r.returncode:
        fail("zstd -d failed: %s" % r.stderr.decode(errors="replace")[-300:])
    return r.stdout


def unpack_member(raw, folder):
    """A member's files written into folder, each checked (as sources.rs does); how many"""
    if raw[:len(MAGIC)] != MAGIC:
        fail("not a member of this format")
    at, n = len(MAGIC), 0
    while True:
        (length,) = struct.unpack_from("<H", raw, at)
        at += 2
        if not length:
            (count,) = struct.unpack_from("<Q", raw, at)
            if count != n:
                fail("%d files, the member says %d" % (n, count))
            return n
        rel = raw[at:at + length].decode("utf-8")
        at += length
        mode, (size,) = raw[at], struct.unpack_from("<Q", raw, at + 1)
        want, at = raw[at + 9:at + 41], at + 41
        body, at = raw[at:at + size], at + size
        parts = rel.split("/")
        if rel.startswith("/") or "\\" in rel or ":" in rel or any(p in ("", ".", "..") for p in parts):
            fail("a path outside the folder: %r" % rel)
        if hashlib.sha256(body).digest() != want:
            fail("%s is damaged" % rel)
        dst = os.path.join(folder, *parts)
        if helpers.through_link(folder, rel):
            fail("%s goes through the link %s" % (rel, helpers.through_link(folder, rel)))
        if os.path.lexists(dst):
            fail("%s is there twice" % rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if mode == 2:
            if not link_inside(rel, body.decode("utf-8")):
                fail("%s links outside the folder" % rel)
            os.symlink(body.decode("utf-8"), dst)
        else:
            with open(dst, "wb") as f:
                f.write(body)
            if mode:
                os.chmod(dst, 0o755)
        n += 1


def unpack(data, folder):
    """A pack's tree into folder and each tool into folder/tools/<name>, checked; the tree's files"""
    if data[:8] != PACK_MAGIC:
        fail("not a pack of this format")
    (count,) = struct.unpack_from("<I", data, 8)
    at, n = 12, 0
    for _ in range(count):
        (length,) = struct.unpack_from("<H", data, at)
        name = data[at + 2:at + 2 + length].decode()
        at += 2 + length
        off, size = struct.unpack_from("<QQ", data, at)
        want, at = data[at + 16:at + 48], at + 48
        body = data[off:off + size]
        if hashlib.sha256(body).digest() != want:
            fail("%s is damaged" % name)
        if name.startswith("tree/"):
            n += unpack_member(decompress(body), folder)
        else:
            unpack_member(decompress(body), os.path.join(folder, "tools", name[len("tools/"):]))
    return n


def cmd_unpack(a):
    with open(a.archive, "rb") as f:
        n = unpack(f.read(), a.folder)
    print("longshot_builder: %d files into %s" % (n, a.folder))
    return 0


def cmd_llvm_mingw(a):
    import tools
    if a.host == "windows":
        t = tools.named(tools.load(), "llvm-mingw")
        name = "llvm-mingw-" + t.version   # (tools.lock's: the archive's files at its top, no folder of its own)
    else:
        version, name, sha256, url = linux_llvm_mingw()
        t = tools.Tool("llvm-mingw", version, "linux-x64", sha256, None, "-", name, [url])
    if a.name:
        print(name)
        return 0
    folder = os.path.join(a.folder, name)
    # (the archive, kept in <folder>/.cache, is checked by its size and SHA-256 each time; the unpacked folder is taken
    # only when its stamp names that SHA-256, written last: another pin, or an unpack cut short, unpacks it again. CI keeps
    # only .cache, never the unpacked folder, which nothing checks again)
    archive = tools.fetch(t, os.path.join(a.folder, ".cache"))
    stamp = os.path.join(folder, ".archive-sha256")
    try:
        with open(stamp, encoding="utf-8") as f:
            fresh = f.read().strip() != t.sha256
    except OSError:
        fresh = True
    if fresh:
        shutil.rmtree(folder, ignore_errors=True)
        helpers.extract(archive, a.folder if a.host == "linux" else folder)
        with open(stamp, "w", encoding="utf-8") as f:
            f.write(t.sha256 + "\n")
    print(folder)
    return 0


def full_name(version, platform):
    return NAME % (version, platform) + PLATFORMS[platform]


def channel_of(tag):
    return "nightly" if tag.startswith("nightly-") else "stable" if tag.startswith("v") else None


def read_json(url, tries=3, wait=10):
    """url's JSON, asked again up to tries times when the answer fails (OSError) or is not JSON (ValueError), which the
    last try raises"""
    import json
    import time
    import urllib.request
    for n in range(tries):
        try:
            with urllib.request.urlopen(url, timeout=120) as r:
                return json.load(r)
        except (OSError, ValueError):
            if n == tries - 1:
                raise
            time.sleep(wait * (n + 1))


def cmd_fetch_bases(a):
    """The last --keep releases of the channel (but --not) that published this platform's full file, into --out. A
    release whose manifest or full file cannot be had or checked is left out, and the next one taken; a release list
    that cannot be read leaves the bases found so far (none: the release has no deltas, and launchers take its full file)"""
    os.makedirs(a.out, exist_ok=True)
    got, page = [], 1
    while len(got) < a.keep and page < 20:
        url = "%s/repos/%s/releases?draft=false&limit=50&page=%d" % (a.api, a.repo, page)
        try:
            releases = read_json(url)
        except (OSError, ValueError) as e:
            print("longshot_builder: the release list (page %d) could not be read: %s" % (page, e), flush=True)
            break
        if not isinstance(releases, list) or not releases:
            break
        for rel in releases:
            if len(got) >= a.keep:
                break
            tag = rel.get("tag_name", "") if isinstance(rel, dict) else ""
            if tag == a.not_ or channel_of(tag) != a.channel:
                continue
            assets = {x.get("name"): x.get("browser_download_url") for x in rel.get("assets") or [] if isinstance(x, dict)}
            full, manifest = full_name(tag, a.platform), MANIFEST % (tag, a.platform)
            if not assets.get(full) or not assets.get(manifest):
                continue   # (a release from before longshot-builder shipped alone)
            dst = os.path.join(a.out, full)
            try:
                want = read_json(assets[manifest])["full"]
                if want["name"] != full:
                    raise ValueError("its manifest names %s" % want["name"])
                helpers.download([assets[full]], dst, want["sha256"], int(want["size"]), tries=3)
            except (OSError, ValueError, KeyError, TypeError) as e:
                print("longshot_builder: %s left out: %s" % (tag, e or type(e).__name__), flush=True)
                continue
            got.append(tag)
            print("longshot_builder: base %s" % tag, flush=True)
        page += 1
    print("longshot_builder: %d bases: %s" % (len(got), ", ".join(got) or "none"))
    return 0


def cmd_deltas(a):
    """A delta from each base in --bases (named as the release named its full file) to the full file, and the
    manifest"""
    import json
    zstd = zstd_program()
    full = os.path.abspath(a.full)
    os.makedirs(a.out, exist_ok=True)
    name = full_name(a.version, a.platform)
    if os.path.basename(full) != name:
        shutil.copyfile(full, os.path.join(a.out, name))
        full = os.path.join(a.out, name)
    pattern = re.compile(r"^longshot-builder-(.+)-%s%s$" % (re.escape(a.platform), re.escape(PLATFORMS[a.platform])))
    deltas = []
    for base in sorted(os.listdir(a.bases)) if a.bases and os.path.isdir(a.bases) else ():
        m = pattern.match(base)
        if not m or m.group(1) == a.version:
            continue
        frm, path = m.group(1), os.path.join(a.bases, base)
        delta = os.path.join(a.out, DELTA % (frm, a.version, a.platform))
        r = subprocess.run([zstd, "-q", "-f", "-19", "--long=%d" % LONG, "--patch-from=" + path, full, "-o", delta])
        if r.returncode:
            fail("zstd --patch-from %s failed" % base)
        back = delta + ".check"
        r = subprocess.run([zstd, "-q", "-f", "-d", "--long=%d" % LONG, "--patch-from=" + path, delta, "-o", back])
        if r.returncode or helpers.sha256_file(back) != helpers.sha256_file(full):
            fail("the delta from %s does not give the full file back" % frm)
        os.remove(back)
        deltas.append({"from": frm, "from_sha256": helpers.sha256_file(path), "name": os.path.basename(delta),
                       "size": os.path.getsize(delta), "sha256": helpers.sha256_file(delta), "long": LONG})
        print("longshot_builder: delta from %s: %d KB" % (frm, os.path.getsize(delta) >> 10), flush=True)
    stamps = {}
    if a.stamps:
        # (an object, or `longshot-builder stamps --json`'s JSON Lines: the last event with "stamps" in it)
        with open(a.stamps, encoding="utf-8") as f:
            text = f.read()
        try:
            found = [json.loads(text)]
        except ValueError:
            found = [json.loads(line) for line in text.splitlines() if line.strip().startswith("{")]
        found = [d.get("stamps", d) for d in found if isinstance(d, dict) and ("stamps" in d or len(found) == 1)]
        if not found or not isinstance(found[-1], dict):
            fail("%s holds no stamps" % a.stamps)
        stamps = found[-1]
    manifest = {"v": 1, "version": a.version, "channel": a.channel, "platform": a.platform,
                "full": {"name": name, "size": os.path.getsize(full), "sha256": helpers.sha256_file(full)},
                "deltas": sorted(deltas, key=lambda d: d["from"]), "stamps": stamps}
    out = os.path.join(a.out, MANIFEST % (a.version, a.platform))
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=1, sort_keys=True)
        f.write("\n")
    print("longshot_builder: %s: the full file and %d deltas" % (out, len(deltas)))
    return 0


def cmd_dry_run(a):
    """A player's build's dry run over a tree, with and without AMD FSR 4: every file it compiles there, no unit
    missing, and every third-party object taken from the tools' set (a file the release does not carry, or an object a
    player's build would compile, fails here). program: a release's longshot-builder (its own tree, from an empty cache:
    --clean, nothing of this environment but PATH and HOME), or one that carries nothing with --root"""
    env = dict(os.environ)
    if a.clean:
        env = {"PATH": "/usr/bin:/bin", "HOME": os.environ.get("HOME", "/tmp")}
    if a.cache:
        env["LONGSHOT_CACHE"] = os.path.abspath(a.cache)
    if a.clean and a.root is None:
        start = time.monotonic()
        r = subprocess.run([a.program, "sources"], env=env)
        if r.returncode:
            fail("%s sources failed" % a.program)
        print("longshot_builder: first start: %.1f s to unpack" % (time.monotonic() - start), flush=True)
    logs = {}
    for up in ("none", "fsr4"):
        cmd = [a.program, "compile", "--work", os.path.join(a.work, "dry-" + up), "--dry-run", "--upscaler", up]
        cmd += ["--root", a.root] if a.root else []
        r = subprocess.run(cmd, env=env, capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        if r.returncode:
            fail("the dry run (%s) failed" % up)
        logs[up] = r.stdout
        if not re.search(r"dry run: [1-9][0-9]* files to compile besides the lift's, 0 missing", r.stdout):
            fail("the dry run (%s): files missing, or none to compile" % up)
        m = re.search(r"dry run: the third-party objects: ([0-9]+) of ([0-9]+) in the tools' set", r.stdout)
        if not m or m.group(1) != m.group(2) or m.group(1) == "0":
            fail("the dry run (%s): a third-party object a player's build would compile" % up)
    if "with AMD FSR 4" not in logs["fsr4"] or "with AMD FSR 4" in logs["none"]:
        fail("the dry run: AMD FSR 4 not where it is asked for, or where it is not")
    print("longshot_builder: the dry runs passed")
    return 0


def cmd_release(a):
    """A release's files beside its full file, for its channel (nightly-* tags: nightly; vX.Y.Z: stable; anything else
    is on none, and makes none): the stamps (`longshot-builder stamps`, run with --runner, e.g. wine), the deltas from the
    channel's last KEEP releases (fetch-bases) and the manifest (deltas)"""
    channel = channel_of(a.version)
    if channel is None or not re.fullmatch(r"nightly-.+|v[0-9]+\.[0-9]+\.[0-9]+", a.version):
        print("longshot_builder: %s is on no channel: no deltas, no manifest" % a.version)
        return 0
    out = os.path.dirname(os.path.abspath(a.full))
    work = os.path.abspath(a.work)
    bases = os.path.join(work, "bases")
    cmd_fetch_bases(argparse.Namespace(platform=a.platform, channel=channel, not_=a.version, out=bases, api=a.api,
                                       repo=a.repo, keep=KEEP))
    stamps = os.path.join(work, "stamps.json")
    env = dict(os.environ, LONGSHOT_CACHE=os.path.join(work, "stamps-cache"))
    with open(stamps, "w", encoding="utf-8") as f:
        r = subprocess.run(([a.runner] if a.runner else []) + [os.path.abspath(a.full), "stamps", "--json"], stdout=f,
                           env=env)
    if r.returncode:
        fail("longshot-builder stamps failed")
    return cmd_deltas(argparse.Namespace(full=a.full, version=a.version, channel=channel, platform=a.platform,
                                         bases=bases, out=out, stamps=stamps))


RECOMPLAUNCHER = "longshot-builder-%s-%s-recomplauncher.zip"   # (version, platform)


def recomplauncher_zip(full, out):
    """RecompLauncher's release file for a platform: the full file as longshot-builder (.exe on Windows), the name
    recomplauncher.json's prepare runs, and recomplauncher.json beside it, where RecompLauncher reads it. Stored, not
    compressed (the program is compressed inside already), with fixed times and modes, so the same files make the same
    zip; the program in it is the full file byte for byte, which SHA256SUMS names too"""
    import zipfile
    exe = "longshot-builder.exe" if full.endswith(".exe") else "longshot-builder"
    with open(os.path.join(ROOT, "recomplauncher.json"), "rb") as f:
        manifest = f.read()
    with open(full, "rb") as f:
        program = f.read()
    with zipfile.ZipFile(out + ".new", "w", zipfile.ZIP_STORED) as z:
        for name, data, mode in ((exe, program, 0o755), ("recomplauncher.json", manifest, 0o644)):
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.external_attr = (0o100000 | mode) << 16
            info.create_system = 3
            z.writestr(info, data)
    os.replace(out + ".new", out)
    return out


def cmd_recomplauncher(a):
    m = re.fullmatch(r"longshot-builder-(.+)-(%s)(\.exe)?" % "|".join(map(re.escape, sorted(PLATFORMS))),
                     os.path.basename(a.full))
    if not m:
        fail("%s is not named as a release's full file (longshot-builder-<v>-<p>[.exe])" % a.full)
    out = os.path.join(a.out or os.path.dirname(os.path.abspath(a.full)), RECOMPLAUNCHER % (m.group(1), m.group(2)))
    print(recomplauncher_zip(a.full, out))
    return 0


def cmd_build(a):
    target = a.target or renhdrum.host()
    triple = TARGETS[target]
    exe = ".exe" if os.name == "nt" else ""
    if target == "windows":
        mingw = a.llvm_mingw or os.environ.get("LONGSHOT_MINGW", "")
        linker = os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe)
        if not mingw or not os.path.isfile(linker):
            fail("no llvm-mingw: pass --llvm-mingw <folder> or set LONGSHOT_MINGW (%s is not there)" % (linker or "its clang"))
    else:
        linker = shutil.which(a.linker or "cc")
        if not linker:
            fail("no %s to link with: pass --linker <cc>" % (a.linker or "cc"))
    cache = os.path.abspath(a.cache or os.path.join(ROOT, "build", "longshot-builder-rust"))
    bin_dir = renhdrum.toolchain(cache, STD[target])
    out = os.path.abspath(a.out or os.path.join(ROOT, "build-windows" if target == "windows" else "build-linux",
                                                NAMES[target]))
    # (the crates, offline: a cargo directory source in a cargo home of its own, made again each time from the checked
    # downloads. The work folder, the target folder in it, is kept apart from the cache (--work, default beside it): a
    # CI cache holds downloads only, and nothing compiled is ever restored from one. Kept between builds on one PC, so a
    # second build compiles only what changed)
    work = os.path.abspath(a.work or cache + "-work")
    shutil.rmtree(os.path.join(work, "cargo-home"), ignore_errors=True)
    shutil.rmtree(os.path.join(work, "crates"), ignore_errors=True)
    home = os.path.join(work, "cargo-home")
    renhdrum.vendor_crates(cache, os.path.join(work, "crates"), lock=os.path.join(ROOT, "Cargo.lock"))
    os.makedirs(home)
    with open(os.path.join(home, "config.toml"), "w", encoding="utf-8") as f:
        f.write('[source.crates-io]\nreplace-with = "pinned"\n\n[source.pinned]\ndirectory = "%s"\n'
                % os.path.join(work, "crates").replace("\\", "/"))
    # (no path of this machine in it: the tree's and the crates' folders by a name of their own. Windows: crt-static
    # links llvm-mingw's unwinder in, the C runtime staying Windows' UCRT; no time stamp in the PE header. Linux: musl's
    # own start files and C library, linked in; no build id)
    flags = "--remap-path-prefix=%s=rust --remap-path-prefix=%s=crates" % (RUST_DIR, os.path.join(work, "crates"))
    flags += (" -C target-feature=+crt-static -C link-arg=-Wl,--no-insert-timestamp" if target == "windows"
              else " -C target-feature=+crt-static -C link-arg=-Wl,--build-id=none")
    under = triple.replace("-", "_")
    env = dict(os.environ)
    env.update({
        "PATH": os.pathsep.join([bin_dir] + ([os.path.dirname(linker)] if target == "windows" else [])
                                + [env.get("PATH", "")]),
        "RUSTC": os.path.join(bin_dir, "rustc" + exe),
        "CARGO_HOME": home,
        "CARGO_TARGET_DIR": os.path.join(work, "target"),
        "CARGO_TARGET_%s_LINKER" % under.upper(): linker,
        "RUSTFLAGS": flags,
        # (the sources it carries: builder/crates/longshot-builder/build.rs; none, a program that builds from --root)
        "LONGSHOT_SOURCES": os.path.abspath(a.sources) if a.sources else "",
    })
    for k in ("RUSTUP_TOOLCHAIN", "CARGO_BUILD_TARGET", "CARGO_ENCODED_RUSTFLAGS", "CARGO_PROFILE_DIST_LTO"):
        env.pop(k, None)
    cmd = [os.path.join(bin_dir, "cargo" + exe), "build", "--profile", a.profile, "--locked", "--offline",
           "-p", "longshot-builder", "--target", triple] + (["--jobs", str(a.jobs)] if a.jobs else [])
    print("longshot_builder: %s (Rust %s, linker %s)" % (" ".join(cmd[1:]), renhdrum.RUST_VERSION, linker), flush=True)
    if subprocess.run(cmd, cwd=ROOT, env=env).returncode:
        fail("cargo build failed")
    built = os.path.join(work, "target", triple, a.profile, NAMES[target])
    if not os.path.isfile(built):
        fail("cargo made no %s" % built)
    with open(built, "rb") as f:
        data = f.read()
    bad = problems(data, target)
    if bad:
        fail("what was built is not usable: " + "; ".join(bad))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    shutil.copyfile(built, out + ".new")
    os.chmod(out + ".new", 0o755)
    os.replace(out + ".new", out)
    print("longshot_builder: %s, %d bytes, sha256 %s" % (out, len(data), hashlib.sha256(data).hexdigest()))
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(dest="what", required=True)
    b = s.add_parser("build", help="build longshot-builder from builder/ with the pinned Rust")
    b.add_argument("--target", choices=sorted(TARGETS), help="linux or windows (default: this system's)")
    b.add_argument("--profile", choices=PROFILES, default="dist", help="Cargo.toml's profile (default: dist)")
    b.add_argument("--llvm-mingw", help="windows: llvm-mingw's folder (default: LONGSHOT_MINGW)")
    b.add_argument("--linker", help="linux: the C compiler that links it (default: cc)")
    b.add_argument("--cache", help="where the pinned Rust's and the crates' downloads are kept (default: "
                                   "build/longshot-builder-rust)")
    b.add_argument("--work", help="where the build is made (default: <cache>-work, never inside the cache)")
    b.add_argument("--out", help="its path (default: build-linux/longshot-builder or build-windows/longshot-builder.exe)")
    b.add_argument("--jobs", type=int, help="cargo's jobs")
    b.add_argument("--sources", help="the archive it carries (`sources` makes it): a release's")
    b.set_defaults(fn=cmd_build)
    so = s.add_parser("sources", help="the archive of the sources a release's longshot-builder carries")
    so.add_argument("--out", required=True)
    so.add_argument("--version", required=True, help="the release's name (its VERSION)")
    so.add_argument("--third-party-objects", help="longshot-builder compile --third-party-objects's folder")
    so.add_argument("--add", action="append", help="<path in the tree>=<file>: a file built for the release")
    so.add_argument("--tool", action="append", help="<name>=<folder>: a build tool it carries, at tools/<name>")
    so.add_argument("--tools", action="append", help="a folder whose folders are the tools it carries (tools.py "
                                                     "install's <root>/tools)")
    so.set_defaults(fn=cmd_sources)
    u = s.add_parser("unpack", help="an archive's files into a folder, checked")
    u.add_argument("archive")
    u.add_argument("folder")
    u.set_defaults(fn=cmd_unpack)
    m = s.add_parser("llvm-mingw", help="llvm-mingw unpacked, its folder printed")
    m.add_argument("folder", nargs="?", default="")
    m.add_argument("--name", action="store_true")
    m.add_argument("--host", choices=("windows", "linux"), default="windows" if os.name == "nt" else "linux")
    m.set_defaults(fn=cmd_llvm_mingw)
    c = s.add_parser("check", help="check a longshot-builder program's headers: x86-64, and no library a player lacks")
    c.add_argument("file")
    c.add_argument("--target", choices=sorted(TARGETS), help="its system (default: by its name)")
    c.set_defaults(fn=cmd_check)
    fb = s.add_parser("fetch-bases", help="the last releases' full files of a channel, to make deltas from")
    fb.add_argument("--platform", choices=sorted(PLATFORMS), required=True)
    fb.add_argument("--channel", choices=("nightly", "stable"), required=True)
    fb.add_argument("--not", dest="not_", default="", help="this release's own tag")
    fb.add_argument("--out", required=True)
    fb.add_argument("--api", default=API)
    fb.add_argument("--repo", default=REPO)
    fb.add_argument("--keep", type=int, default=KEEP)
    fb.set_defaults(fn=cmd_fetch_bases)
    d = s.add_parser("deltas", help="the deltas from earlier full files, and the release's manifest")
    d.add_argument("full")
    d.add_argument("--version", required=True)
    d.add_argument("--channel", choices=("nightly", "stable"), required=True)
    d.add_argument("--platform", choices=sorted(PLATFORMS), required=True)
    d.add_argument("--bases", help="a folder of earlier full files, named as their releases named them")
    d.add_argument("--out", required=True)
    d.add_argument("--stamps", help="a JSON file: `longshot-builder stamps`' answer")
    d.set_defaults(fn=cmd_deltas)
    dr = s.add_parser("dry-run", help="a player's build's dry run over a tree, with and without AMD FSR 4, checked")
    dr.add_argument("program", help="longshot-builder")
    dr.add_argument("--root", help="the tree (default: what the program carries)")
    dr.add_argument("--work", required=True, help="a folder for the dry runs' work folders")
    dr.add_argument("--cache", help="its LONGSHOT_CACHE")
    dr.add_argument("--clean", action="store_true", help="nothing of this environment but PATH and HOME (a release's)")
    dr.set_defaults(fn=cmd_dry_run)
    rl = s.add_parser("release", help="a release's stamps, deltas and manifest beside its full file")
    rl.add_argument("full", help="the full file, named as the release names it (dist/longshot-builder-<v>-<p>[.exe])")
    rl.add_argument("--version", required=True)
    rl.add_argument("--platform", choices=sorted(PLATFORMS), required=True)
    rl.add_argument("--work", required=True, help="a folder for the bases and the stamps")
    rl.add_argument("--runner", help="what runs the full file (wine for Windows' on Linux)")
    rl.add_argument("--api", default=API)
    rl.add_argument("--repo", default=REPO)
    rl.set_defaults(fn=cmd_release)
    rc = s.add_parser("recomplauncher", help="RecompLauncher's release file: the full file and recomplauncher.json, zipped")
    rc.add_argument("full", help="the full file (dist/longshot-builder-<v>-<p>[.exe])")
    rc.add_argument("--out", help="the folder (default: the full file's)")
    rc.set_defaults(fn=cmd_recomplauncher)
    a = p.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
