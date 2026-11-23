"""tools.lock: the build tools longshot-builder carries, windows-x64 and linux-x64 (docs/dev/reference/releases.md,
"tools.lock" and "Bumping a tool"). Each is made from pinned sources and releases (scripts/linux/deps.sh tools,
scripts/windows/deps.sh), packed the same way every time, and kept in Longshot's store; the release unpacks each at its
dest in the builder's bundle (`install`), where longshot-builder takes it (build-driver's tools.rs). Python's standard
library, and the zstd program (the one scripts/linux/deps.sh builds from its pin: $ZSTD).

    tool <name> <version> <system> <sha256> <size> <dest> <prefix> <url> [<url> ...]      (a line of tools.lock)

    python -I scripts/tools.py check [--require [<name> ...]]
        reads tools.lock and refuses a bad line (name, SHA-256, size, a path that leaves the bundle, a link that is not
        https or not a .tar.zst, first URLs that are not Longshot's store's) and a lock without a tool a builder needs
        (REQUIRED). --require: also each line's copy in Longshot's store there with its size and SHA-256 (the release
        workflow, once tools-publish uploaded what was missing); --require <name>...: those tools
    python -I scripts/tools.py install <folder> [--system <s>] [--cache <folder>] [--only <name> ...]
        each tool of the system (or the ones named) unpacked at its dest under folder, its stamp in folder/.tools/<name>:
        the release's bundle (folder: the bundle's root), or a checkout (folder: the checkout: its tools/ is then the
        bundle's, and longshot-builder --root <checkout> finds them there)
    python -I scripts/tools.py add <name> <version> <archive> [--dest <folder>] [--prefix <folder>] [--system <s>]
                                  [--no-upload]
        an archive Longshot made, uploaded to Longshot's store and written into tools.lock in place of the tool's line
        (dest: tools/<name>). --no-upload: the line only (a pull request's: the release uploads it, `publish`)
    python -I scripts/tools.py missing
        each line whose copy in Longshot's store is not there, as "<name> <system>": what the release makes and publishes
    python -I scripts/tools.py publish <name> <archive> [--system <s>] [--check-only]
        an archive made again from the pins put in Longshot's store, only when its SHA-256 and size are the ones the
        tool's line names: the release workflow's, as BeanTools (PACKAGES_TOKEN_SEALED)
    python -I scripts/tools.py pack <folder> --out <archive.tar.zst>
        a folder as a tool's archive, its files at the top (prefix -): sorted, every time and owner fixed, each file 0755
        when it is executable else 0644, each relative link inside it a link; zstd -19 --long=27. The same files and the
        same zstd give the same bytes
    python -I scripts/tools.py repack <zip> --prefix <folder> --out <archive.tar.zst>
        an older tools.lock's zip (its <prefix>/ folder) packed as `pack` does: how the tools that were zips moved

Store: RELEASE_TOKEN (your token) to upload; FORGEJO_UPLOAD_API (<server>/api/v1) uploads past Cloudflare's 100 MB limit.
"""
import argparse
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import helpers  # noqa: E402
from helpers import ROOT, sha256_file  # noqa: E402,F401  (sha256_file: the tests)

LOCK = os.path.join(ROOT, "tools.lock")
CACHE = os.path.join(ROOT, "build-tools-cache")
OWNER = "MagicBeanDev"
SERVER = "https://git.magicbean.dev"
# (the same files from Cloudflare's edge: git-cdn serves git.magicbean.dev's package paths from its R2 store, cached)
CDN = "https://git-cdn.magicbean.dev"
SYSTEMS = ("windows-x64", "linux-x64")
# (the tools each builder needs: the release workflow refuses a lock without one of them; build-driver's tools.rs reads
# them at <bundle>/<dest>)
REQUIRED = {"windows-x64": ("llvm-mingw", "cpm", "sdl"),
            "linux-x64": ("llvm", "cpm", "ffmpeg", "sdl2", "sysroot")}
NAME = re.compile(r"^[a-z0-9][a-z0-9._-]{0,63}$")
VERSION = re.compile(r"^[0-9A-Za-z][0-9A-Za-z._+-]{0,63}$")
STAMPS = ".tools"
EXT = ".tar.zst"
ZSTD_ARGS = ("-19", "--long=27", "-T0", "-q")   # (-T0: zstd's output is the same with any number of threads)


class Tool(object):
    def __init__(self, name, version, system, sha256, size, dest, prefix, urls):
        self.name, self.version, self.system, self.sha256 = name, version, system, sha256
        self.size, self.dest, self.prefix, self.urls = size, dest, prefix, urls

    def line(self):
        return "tool %s %s %s %s %d %s %s %s" % (self.name, self.version, self.system, self.sha256, self.size, self.dest,
                                                self.prefix, " ".join(self.urls))

    def lead(self):
        """The archive's member names start so for what becomes dest"""
        return "" if self.prefix == "-" else self.prefix.rstrip("/") + "/"


def fail(message):
    raise SystemExit("tools.py: " + message)


# ---- tools.lock ----

def path_ok(p):
    """a relative path with / that stays inside the folder it is under"""
    parts = p.split("/")
    return bool(p) and not p.startswith("/") and "\\" not in p and ":" not in p and all(x not in ("", ".", "..") for x in parts) \
        and all(re.match(r"^[0-9A-Za-z._+-]+$", x) for x in parts)


def parse(text):
    tools = []
    for n, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        w = line.split()
        if w[0] != "tool" or len(w) < 9:
            fail("tools.lock line %d: not 'tool <name> <version> <system> <sha256> <size> <dest> <prefix> <url>...'" % n)
        name, version, system, sha, size, dest, prefix, urls = w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8:]
        problems = [why for ok, why in (
            (NAME.match(name), "name"), (VERSION.match(version), "version"), (system in SYSTEMS, "system"),
            (re.fullmatch(r"[0-9a-f]{64}", sha), "sha256"), (size.isdigit() and 0 < int(size) < (1 << 34), "size"),
            (path_ok(dest), "dest"), (prefix == "-" or path_ok(prefix), "prefix"),
            (all(u.startswith("https://") and u.endswith(EXT) for u in urls), "url")) if not ok]
        if problems:
            fail("tools.lock line %d (%s): bad %s" % (n, name, ", ".join(problems)))
        if any(t.name == name and t.system == system for t in tools):
            fail("tools.lock line %d: %s for %s twice" % (n, name, system))
        t = Tool(name, version, system, sha, int(size), dest, prefix, urls)
        # (every tool, the sysroot too, comes from Longshot's store first, its copy at the address its name, version and
        # SHA-256 give: a line whose first URLs lead anywhere else would put another file in a release (its SHA-256 still
        # checked, but what CI made and published is what a release must carry). Further URLs, after those, are mirrors)
        if urls[:2] != store_urls(t):
            fail("tools.lock line %d (%s): its first URLs are not Longshot's store's, %s" % (n, name, " ".join(store_urls(t))))
        tools.append(t)
    return tools


def load(path=LOCK):
    with open(path, encoding="utf-8") as f:
        return parse(f.read())


def named(tools, name, system="windows-x64"):
    for t in tools:
        if t.name == name and t.system == system:
            return t
    fail("no %s for %s in tools.lock" % (name, system))


def of_system(tools, system):
    return [t for t in tools if t.system == system]


def write_line(tool, path=LOCK):
    """tool's line in place of the one with its name and system, or added at the end; the comments stay"""
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    mine = [len(w) > 3 and w[0] == "tool" and w[1] == tool.name and w[3] == tool.system for w in map(str.split, lines)]
    out = [tool.line() if m else line for m, line in zip(mine, lines)] + ([] if any(mine) else [tool.line()])
    parse("\n".join(out))
    helpers.write_text(path, "\n".join(out) + "\n")


# ---- fetching and unpacking ----

def zstd():
    return os.environ.get("ZSTD") or shutil.which("zstd") or fail("no zstd program (scripts/linux/deps.sh builds the pinned one)")


def fetch(tool, cache=CACHE, getter=None, progress=None):
    """The tool's archive in cache as <sha256>.tar.zst (one cache for every version), from its first URL that gives the
    right bytes. getter(url) -> bytes in place of the download (the tests); progress(bytes so far) while it downloads"""
    path = os.path.join(cache, tool.sha256 + EXT)
    opener = (lambda url, timeout: io.BytesIO(getter(url))) if getter else None
    try:
        helpers.download(tool.urls, path, tool.sha256, tool.size, opener=opener, progress=progress)
    except (OSError, ValueError) as e:
        fail("%s: %s" % (tool.name, e))
    return path


def link_ok(rel, target):
    """A link at rel (inside the folder) to target: relative, its ".." first, and landing inside the folder"""
    parts = target.split("/")
    ups = 0
    while ups < len(parts) and parts[ups] == "..":
        ups += 1
    if not target or target.startswith("/") or "\\" in target or ".." in parts[ups:]:
        return False
    return ups <= len(rel.split("/")) - 1


def unpack(archive, prefix, dest):
    """The archive's members under prefix ("-": all) into dest, which must not exist yet, through dest.part: nothing
    outside dest is written and nothing half unpacked is left. A file keeps whether it is executable, and a link stays a
    link, relative and inside dest. Returns the files and links unpacked"""
    if os.path.exists(dest):
        fail("%s is there already" % dest)
    tmp = dest + ".part"
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    try:
        n = _unpack_into(archive, "" if prefix == "-" else prefix.rstrip("/") + "/", tmp)
        if not n:
            fail("%s has nothing under %s" % (archive, prefix))
    except BaseException:
        shutil.rmtree(tmp, ignore_errors=True)
        raise
    os.makedirs(os.path.dirname(dest) or ".", exist_ok=True)
    os.replace(tmp, dest)
    return n


def _unpack_into(archive, lead, tmp):
    n = 0
    z = subprocess.Popen([zstd(), "-dc", "--long=27", archive], stdout=subprocess.PIPE)
    try:
        with tarfile.open(fileobj=z.stdout, mode="r|") as t:
            for m in t:
                if not m.name.startswith(lead) or m.isdir():
                    continue
                rel = m.name[len(lead):]
                if not path_ok(rel):
                    fail("%s: %s leaves the folder" % (archive, m.name))
                out = os.path.join(tmp, *rel.split("/"))
                if helpers.through_link(tmp, rel):
                    fail("%s: %s goes through the link %s" % (archive, m.name, helpers.through_link(tmp, rel)))
                if os.path.lexists(out):
                    fail("%s: %s is there twice" % (archive, m.name))
                os.makedirs(os.path.dirname(out), exist_ok=True)
                if m.issym():
                    if not link_ok(rel, m.linkname):
                        fail("%s: %s links outside the folder (%s)" % (archive, m.name, m.linkname))
                    os.symlink(m.linkname, out)
                elif m.isfile():
                    with open(out, "wb") as f:
                        shutil.copyfileobj(t.extractfile(m), f, 1 << 20)
                    os.chmod(out, 0o755 if m.mode & 0o111 else 0o644)
                else:
                    fail("%s: %s is neither a file, a folder nor a link" % (archive, m.name))
                n += 1
    finally:
        z.stdout.close()
        if z.wait() != 0:
            fail("%s: zstd could not read it" % archive)
    return n


def stamp_of(folder, name):
    """The SHA-256 of the archive the tool in folder was unpacked from (folder/.tools/<name>), or None"""
    try:
        with open(os.path.join(folder, STAMPS, name), encoding="utf-8") as f:
            return f.read().split()[0]
    except (OSError, IndexError):
        return None


def write_stamp(folder, tool):
    os.makedirs(os.path.join(folder, STAMPS), exist_ok=True)
    with open(os.path.join(folder, STAMPS, tool.name), "w", encoding="utf-8", newline="\n") as f:
        f.write("%s %s %s\n" % (tool.sha256, tool.prefix, tool.dest))


def install(folder, tools, cache=CACHE, getter=None):
    """Each tool's archive unpacked at its dest under folder, its stamp beside (folder/.tools/<name>). A tool there with
    another stamp (tools.lock changed), or none, is unpacked again"""
    for t in tools:
        dest = os.path.join(folder, *t.dest.split("/"))
        if os.path.isdir(dest):
            if stamp_of(folder, t.name) == t.sha256:
                print("%-12s there already" % t.name)
                continue
            print("%-12s %s: not tools.lock's archive, unpacked again" % (t.name, t.version))
            shutil.rmtree(dest)
        n = unpack(fetch(t, cache, getter), t.prefix, dest)
        write_stamp(folder, t)
        print("%-12s %s: %d files into %s" % (t.name, t.version, n, t.dest))


# ---- making archives ----

def members(folder):
    """(relative path, full path) of every folder, file and link under folder, sorted by path (a link to a folder is a
    link, not walked)"""
    out = []
    for d, dirs, files in os.walk(folder):
        links = [n for n in dirs if os.path.islink(os.path.join(d, n))]
        dirs[:] = [n for n in dirs if n not in links]
        for n in dirs + files + links:
            full = os.path.join(d, n)
            out.append((os.path.relpath(full, folder).replace(os.sep, "/"), full))
    return sorted(out)


def pack(folder, out):
    """folder as a tool's archive (the module's docstring): its files at the top. Returns (SHA-256, size)"""
    folder = os.path.abspath(folder)
    entries = members(folder)
    if not any(os.path.isfile(f) or os.path.islink(f) for _, f in entries):
        fail("%s is empty" % folder)
    tar_path = out + ".tar.part"
    with tarfile.open(tar_path, "w", format=tarfile.GNU_FORMAT) as t:
        for rel, full in entries:
            info = tarfile.TarInfo(rel)
            info.mtime, info.uid, info.gid, info.uname, info.gname = 0, 0, 0, "", ""
            if os.path.islink(full):
                target = os.readlink(full)
                if not link_ok(rel, target):
                    fail("%s: %s links outside the folder (%s)" % (folder, rel, target))
                info.type, info.linkname, info.mode = tarfile.SYMTYPE, target, 0o777
                t.addfile(info)
            elif os.path.isdir(full):
                info.type, info.mode = tarfile.DIRTYPE, 0o755
                t.addfile(info)
            elif os.path.isfile(full):
                info.size = os.path.getsize(full)
                info.mode = 0o755 if os.access(full, os.X_OK) else 0o644
                with open(full, "rb") as f:
                    t.addfile(info, f)
            else:
                fail("%s: %s is not a file" % (folder, rel))
    try:
        subprocess.run([zstd(), *ZSTD_ARGS, "-f", "-o", out, tar_path], check=True)
    finally:
        os.remove(tar_path)
    sha, size = sha256_file(out), os.path.getsize(out)
    print("%s: %d entries, %d bytes, sha256 %s (prefix -)" % (out, len(entries), size, sha))
    return sha, size


def repack(zip_path, prefix, out):
    """an older tools.lock zip's prefix/ folder (its modes, its relative links) packed as `pack` does"""
    lead = prefix.rstrip("/") + "/"
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(out))) as tmp:
        with zipfile.ZipFile(zip_path) as z:
            for m in z.infolist():
                if m.is_dir() or not m.filename.startswith(lead):
                    continue
                rel = m.filename[len(lead):]
                if not path_ok(rel):
                    fail("%s: %s leaves the folder" % (zip_path, m.filename))
                dest = os.path.join(tmp, *rel.split("/"))
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                mode = m.external_attr >> 16
                if (mode & 0o170000) == 0o120000:
                    os.symlink(z.read(m).decode("utf-8"), dest)
                else:
                    with open(dest, "wb") as f:
                        f.write(z.read(m))
                    os.chmod(dest, 0o755 if mode & 0o111 else 0o644)
        return pack(tmp, out)


# ---- Longshot's store: Forgejo's generic package registry ----
# Each archive is a file of a generic package of the MagicBeanDev organization (its Packages tab): the package
# <name>-<system>, its version the tool's, the file <sha256>-<name>.tar.zst. A package version's files never change
# (Forgejo refuses a second upload of a name, HTTP 409) and nothing prunes them. Anyone downloads them with no account.

def store_url(tool, server=SERVER):
    """The tool's copy in Longshot's store (server: the address it is reached by)"""
    return "%s/api/packages/%s/generic/%s-%s/%s/%s-%s%s" % (server, OWNER, tool.name, tool.system, tool.version,
                                                            tool.sha256, tool.name, EXT)


def store_urls(tool):
    """tools.lock's URLs for a tool in Longshot's store: the edge's copy, then the store's own address"""
    return [store_url(tool, CDN), store_url(tool)]


def exists(url, timeout=60):
    """(there, size, sha256) of a file in the store, from the package API's list of its version's files (anonymous; a
    HEAD through Cloudflare gives no size). (False, None, None) when it is not there"""
    package, version, name = url[len("%s/api/packages/%s/generic/" % (SERVER, OWNER)):].split("/")
    req = urllib.request.Request("%s/api/v1/packages/%s/generic/%s/%s/files" % (SERVER, OWNER, package, version),
                                 headers={"User-Agent": "longshot-tools", "Accept": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            files = json.load(r)
    except (urllib.error.URLError, OSError, ValueError):
        return False, None, None
    for f in files if isinstance(files, list) else ():
        if isinstance(f, dict) and f.get("name") == name:
            return True, f.get("Size", f.get("size")), f.get("sha256")
    return False, None, None


def store(path, tool):
    """The archive at path, put in Longshot's store as the tool's copy (PUT; a copy there already, 409, is kept when it is
    the same: its bytes cannot change). Returns the copy's URL"""
    url = store_url(tool)
    base = (os.environ.get("FORGEJO_UPLOAD_API") or "").rstrip("/")
    put = store_url(tool, base[:-len("/api/v1")] if base.endswith("/api/v1") else SERVER)
    token = os.environ.get("RELEASE_TOKEN") or fail("RELEASE_TOKEN is needed (a token with write access to %s's packages)" % OWNER)
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        req = urllib.request.Request(put, data=f, method="PUT", headers={
            "Authorization": "token " + token, "User-Agent": "longshot-tools", "Content-Type": "application/zstd",
            "Content-Length": str(size)})
        try:
            with urllib.request.urlopen(req, timeout=1800):
                pass
            print("uploaded %s" % url)
        except urllib.error.HTTPError as e:
            if e.code != 409:
                fail("PUT %s: HTTP %d %s" % (url, e.code, e.read().decode("utf-8", "replace")[:300]))
            there, got, sha = exists(url)
            if not there or got != size or sha != tool.sha256:
                fail("%s is in the package registry already with other bytes (%s bytes, SHA-256 %s): a new version, then"
                     % (url, got, sha))
            print("%s is in the package registry already" % url)
    return url


# ---- commands ----

def check(tools, require):
    """0, or 1 with what is wrong: the tools require names (all of REQUIRED when it is []), and with require given at
    all, each line's copy in the store there as tools.lock names it"""
    have = {(t.name, t.system) for t in tools}
    if not require:   # (check, and check --require alone: every tool a builder needs)
        missing = ["%s (%s)" % (n, s) for s in SYSTEMS for n in REQUIRED[s] if (n, s) not in have]
    else:
        missing = [n for n in require or () if n not in {t.name for t in tools}]
    for t in tools:
        print("%-12s %-36s %s %6d MB  %s" % (t.name, t.version, t.system, t.size >> 20, t.urls[0]))
    if missing:
        print("error: tools.lock is missing: %s (a builder needs them); docs/dev/reference/releases.md, Bumping a tool"
              % ", ".join(missing), file=sys.stderr)
        return 1
    if require is None:
        return 0
    gone = []
    for t in tools:
        if t.urls[:2] != store_urls(t):
            gone.append("%s (%s): its first URLs are not %s" % (t.name, t.system, " ".join(store_urls(t))))
            continue
        there, size, sha = exists(store_url(t))
        if not there or size != t.size or sha != t.sha256:
            gone.append("%s (%s): %s" % (t.name, t.system, "%s bytes, SHA-256 %s" % (size, sha) if there else "not there"))
    if gone:
        print("error: not in Longshot's store as tools.lock names them: %s; docs/dev/reference/releases.md, Bumping a tool"
              % "; ".join(gone), file=sys.stderr)
        return 1
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--lock", default=LOCK)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("check")
    s.add_argument("--require", nargs="*")
    s = sub.add_parser("install")
    s.add_argument("folder")
    s.add_argument("--only", nargs="*")
    s.add_argument("--cache", default=CACHE)
    s = sub.add_parser("add")
    s.add_argument("name")
    s.add_argument("version")
    s.add_argument("archive")
    s.add_argument("--dest")
    s.add_argument("--prefix", default="-")
    s.add_argument("--no-upload", action="store_true")
    sub.add_parser("missing")
    s = sub.add_parser("publish")
    s.add_argument("name")
    s.add_argument("archive")
    s.add_argument("--check-only", action="store_true")
    s = sub.add_parser("pack")
    s.add_argument("folder")
    s.add_argument("--out", required=True)
    s = sub.add_parser("repack")
    s.add_argument("zip")
    s.add_argument("--prefix", required=True)
    s.add_argument("--out", required=True)
    for name in ("install", "add", "publish"):
        sub.choices[name].add_argument("--system", choices=SYSTEMS, default="windows-x64")
    a = p.parse_args(argv)
    if a.cmd == "pack":
        pack(a.folder, a.out)
        return 0
    if a.cmd == "repack":
        repack(a.zip, a.prefix, a.out)
        return 0
    tools = load(a.lock)
    if a.cmd == "check":
        return check(tools, a.require)
    if a.cmd == "install":
        install(a.folder, [t for t in of_system(tools, a.system) if not a.only or t.name in a.only], a.cache)
    elif a.cmd == "missing":
        for t in tools:
            if t.urls[:2] == store_urls(t) and not exists(store_url(t))[0]:
                print(t.name, t.system)
    elif a.cmd == "publish":
        t = named(tools, a.name, a.system)
        sha, size = sha256_file(a.archive), os.path.getsize(a.archive)
        if (sha, size) != (t.sha256, t.size):
            fail("%s (%s): the archive made from its pins is %d bytes, SHA-256 %s; tools.lock names %d bytes, %s. Its "
                 "sources or pins differ from the ones its line was made with, or it is not made the same twice"
                 % (t.name, t.system, size, sha, t.size, t.sha256))
        if a.check_only:
            print("%s (%s): the archive tools.lock names" % (t.name, t.system))
        else:
            store(a.archive, t)
    elif a.cmd == "add":
        t = Tool(a.name, a.version, a.system, sha256_file(a.archive), os.path.getsize(a.archive),
                 a.dest or "tools/" + a.name, a.prefix, [])
        if not a.no_upload:
            store(a.archive, t)
        t.urls = store_urls(t)
        write_line(t, a.lock)
        print("tools.lock: %s %s %s %s" % (a.name, a.version, a.system, t.sha256))
    return 0


if __name__ == "__main__":
    sys.exit(main())
