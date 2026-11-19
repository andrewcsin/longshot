"""What co-op says of a game's RomFS mods (docs/coop.md, "Mods"): the real host/mods.c finds the mods in a folder this test makes, and the real host/coop_mods.c hashes
them on a thread of its own and hands the digest to the session (tests/coop_mods_test.c prints what it is given). The expected digest is computed here, by another
implementation (Python's hashlib) of the recipe the documentation gives, so that the C code is checked against numbers it did not make: no mods, one mod, nested mods,
a file of more than one read, folders that are links, mods that are off. And the digest must change with every kind of change a player could make to a mod (a byte,
a file added, removed, renamed or moved, the folder renamed or moved into another folder) and with nothing a player did not change (the folder's case, where it lies on
the disk, the order the folders were made in).

    python -I -B tests/test_coop_mods.py [--cc gcc] [--mutations]

--mutations compiles copies of host/coop_mods.c with the hashing broken in one place each and requires every copy to fail one of the cases.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the fixture runs host/mods.c over the file functions of host/posix, with links and file permissions: Linux only"}

ROOT = Path(__file__).resolve().parents[1]
DOMAIN = b"longshot co-op mods 1"

# A copy of host/coop_mods.c with the hashing broken in one place each: (name, text that occurs once in host/coop_mods.c, what replaces it). Every copy must fail.
MUTATIONS = [
    ("bytes-not-hashed", "if (got) crypto_blake2b_update(&ctx, buf, got), total += got;", "if (got) total += got;"),
    ("size-not-hashed", "put64le(size, n);\n        crypto_blake2b_update(&ctx, size, 8);", "put64le(size, 0);\n        crypto_blake2b_update(&ctx, size, 8);"),
    ("path-not-hashed", "crypto_blake2b_update(&ctx, (const uint8_t *)list.v[i].key, kl);", "(void)kl;"),
    ("files-not-sorted", "if (list.n > 1) qsort(list.v, list.n, sizeof *list.v, rec_cmp);", ""),
    ("folder-links-followed", "if (is_dir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;", ""),
    ("case-of-a-path-counts", "*q = *q == '\\\\' ? '/' : (*q >= 'A' && *q <= 'Z') ? (char)(*q - 'A' + 'a') : *q;", "*q = *q == '\\\\' ? '/' : *q;"),
    ("mod-without-files-counts", "if (files == before) continue;", "(void)before;"),
    ("root-link-followed", "if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_REPARSE_POINT)) return;", "(void)at;"),
    ("junk-counts", "if (junk(fd.cFileName, is_dir)) continue;", ""),
    ("one-read-only", "if (got < READ_BYTES) break;", "break;"),
    ("unreadable-is-empty", "n = UINT64_MAX, memset(h, 0, sizeof h);", "n = 0, memset(h, 0, sizeof h);"),
    ("nothing-set", "    coop_set_mods(&digest);\n    free(j->name), free(j->dir);", "    free(j->name), free(j->dir);"),
]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def block(text, marker):
    """The source-extraction pattern of tests/test_coop_players_assets.py."""
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def compile_fixture(cc, folder, coop_mods=None):
    """The executable: host/mods.c unchanged, host/coop_mods.c (or a mutated copy), the wire format and the network layer's thread, over the file functions of
    host/posix/win32_posix.c that mods.c asks for (cut out of it by their text, as tests/test_coop_players_assets.py does)."""
    src = folder / "src"
    src.mkdir()
    shutil.copy(ROOT / "host" / "mods.c", src / "mods.c")
    (src / "hos.h").write_text('#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *, ...);\nint64_t hos_now_ns(void);\n', encoding="utf-8")
    (src / "hos_paths.h").write_text(
        '#pragma once\n#include <windows.h>\n#include <stdio.h>\n#include <stdlib.h>\n'
        'static inline DWORD hos_game_path_a(char *out, DWORD cap) {\n    return (DWORD)snprintf(out, cap, "%s", getenv("TEST_GAME_EXE"));\n}\n', encoding="utf-8")
    (src / "windows.h").write_text('#ifdef _WIN32\n#include_next <windows.h>\n#else\n#include "%s"\n#endif\n' % (ROOT / "host/posix/windows.h").as_posix(), encoding="utf-8")
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    pieces = [block(posix, "static DWORD error_of("), block(posix, "static BOOL fail_errno("), posix[posix.index("enum { H_THREAD"):posix.index("static int64_t now_ns(")],
              block(posix, "static void slashes("), block(posix, "DWORD GetFileAttributesA("), "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;"]
    pieces += [block(posix, marker) for marker in ("static BOOL find_next(", "HANDLE FindFirstFileA(", "BOOL FindNextFileA(", "BOOL FindClose(")]
    (src / "filesystem.c").write_text(
        "#ifndef _WIN32\n#include <windows.h>\n#include <dirent.h>\n#include <errno.h>\n#include <fnmatch.h>\n#include <limits.h>\n#include <stdint.h>\n#include <stdio.h>\n"
        "#include <stdlib.h>\n#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\nstatic DWORD last_error;\n" + "\n".join(pieces) + "\n#endif\n", encoding="utf-8")
    exe = folder / "coop_mods_test"
    for extra in (["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []):   # (with the sanitizers where this compiler links them)
        mono = folder / "monocypher.o"
        r = run([cc, "-std=c99", "-O2", "-w", "-c", str(ROOT / "third_party/monocypher/monocypher.c"), "-o", str(mono)] + extra)
        if r.returncode:
            raise SystemExit("FAIL: monocypher does not compile\n" + r.stdout + r.stderr)
        flags = [cc, "-std=gnu11", "-D_GNU_SOURCE", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-I", str(src), "-I", str(ROOT / "host")] + extra
        objects, failed = [], None
        (src / "more.c").write_text('#include <windows.h>\n#ifndef _WIN32\nvoid Sleep(DWORD ms) { (void)ms; }\n'
                                    'BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) { (void)from; (void)to; (void)flags; return 0; }\n'
                                    'BOOL CreateDirectoryA(LPCSTR path, void *attr) { (void)path; (void)attr; return 0; }\n'
                                    'const char *hos_options_file(void) { return "/nonexistent/longshot_options.ini"; }\n#endif\n', encoding="utf-8")   # (main\'s mods.c writes mods.json and the merged size table: none of it here)
        for name, path, strict in (("mods", src / "mods.c", False), ("mods_list", ROOT / "host/mods_list.c", False), ("restbl", ROOT / "host/restbl.c", False),
                                   ("more", src / "more.c", False), ("filesystem", src / "filesystem.c", False), ("coop_mods", coop_mods or ROOT / "host/coop_mods.c", True),
                                   ("coop_net", ROOT / "host/coop_net.c", False), ("coop_proto", ROOT / "host/coop_proto.c", True), ("fixture", ROOT / "tests/coop_mods_test.c", True)):
            obj = folder / (name + ".o")
            r = run(flags + (["-Werror"] if strict else []) + ["-c", str(path), "-o", str(obj)])   # (mods.c is the game's, built there with its warnings off: only ours must be clean)
            if r.returncode:
                failed = (name, r)
                break
            objects.append(str(obj))
        if not failed:
            r = run([cc, "-pthread"] + objects + [str(mono), "-o", str(exe)] + extra)
            if r.returncode:
                failed = ("link", r)
        if not failed:
            break
        if extra == []:
            print(failed[1].stdout + failed[1].stderr)
            raise SystemExit("FAIL: %s does not compile" % failed[0])
    return exe


# ---- the recipe of docs/coop.md, written again

def blake(data):
    return hashlib.blake2b(data, digest_size=16).digest()


def le(n, size):
    return n.to_bytes(size, "little")


JUNK_FILES = ("thumbs.db", "ehthumbs.db", "desktop.ini", ".ds_store")


def junk(name, is_dir):
    """What a file manager leaves in a folder and no game asks for: left out of the digest (docs/coop.md, "Mods")."""
    n = name.lower()
    return n == "__macosx" if is_dir else n in JUNK_FILES or n.startswith("._")


def clean(name):
    """A name as the wire says it: every run of bytes that is not printable ASCII is one ?, a double quote is '."""
    out, run_open = "", False
    for b in name.encode("utf-8", "surrogateescape"):
        if 0x20 <= b < 0x7F and b != 0x22:
            out += chr(b)
            run_open = False
        elif b == 0x22:
            out += "'"
            run_open = False
        elif not run_open:
            out += "?"
            run_open = True
    return out


def mod_hash(romfs):
    """For each file below romfs (links to folders left out, and a romfs that is itself a link: nothing) by its lower case path: the path, the size and the hash of the bytes."""
    if Path(romfs).is_symlink():
        return blake(b""), 0
    files = []
    for top, dirs, names in os.walk(romfs, followlinks=False):
        dirs[:] = [d for d in dirs if not junk(d, True)]
        for name in names:
            if junk(name, False):
                continue
            path = Path(top) / name
            files.append((path.relative_to(romfs).as_posix().lower(), str(path)))
    files.sort()
    data = b""
    count = 0
    for key, path in files:
        try:
            content = Path(path).read_bytes()
            size, h = len(content), blake(content)
        except OSError:
            size, h = 2 ** 64 - 1, bytes(16)
        data += le(len(key.encode()), 2) + key.encode() + le(size, 8) + h
        count += 1
    return blake(data), count


def find_mods(root):
    """host/mods.c's find_mods: a folder with a romfs or exefs folder below it (not the root), not one whose name starts with - or _, four folders deep at most."""
    found = []

    def visit(d, name, depth):
        if depth > 0 and ((d / "romfs").exists() or (d / "exefs").exists()):
            found.append((name, d))
            return
        if depth >= 4:
            return
        for sub in sorted(d.iterdir()):
            if sub.is_dir() and not sub.name.startswith((".", "-", "_")):
                visit(sub, (name + "/" if name else "") + sub.name, depth + 1)

    if root.exists():
        visit(root, "", 0)
    return found


def expected(root):
    """(count, shown names and their 32-bit hashes, whole) as the documentation's recipe gives them."""
    sums = []
    for name, d in find_mods(root):
        h, files = mod_hash(d / "romfs") if (d / "romfs").exists() else (blake(b""), 0)
        if files:
            sums.append((name, h))
    sums = [(clean(name), h) for name, h in sums]
    sums.sort(key=lambda s: (s[0].lower(), s[1]))
    data = DOMAIN
    for name, h in sums:
        data += bytes([len(name[:255])]) + name[:255].lower().encode() + h
    whole = int.from_bytes(blake(data)[:8], "little")
    shown = [(name.rsplit("/", 1)[-1][:23], int.from_bytes(h[:4], "little")) for name, h in sums[:12]]
    return len(sums), shown, whole


def digest_of(exe, root, extra_env=None):
    env = dict(os.environ, HOS_MODS=str(root), TEST_GAME_EXE=str(root.parent / "longshot.exe"), ASAN_OPTIONS="detect_leaks=0")   # (the job of the hashing thread is never freed: it runs once)
    env.pop("HOS_COOP", None)
    env.update(extra_env or {})
    r = run([str(exe)], env=env)
    out = r.stdout
    m = re.search(r"^DIGEST (\d+) (\d+) (\d+) ([0-9a-f]{16})$", out, re.M)
    if r.returncode or not m:
        raise AssertionError("no digest (exit %d):\n%s%s" % (r.returncode, out, r.stderr))
    entries = [(n, int(h, 16)) for n, h in re.findall(r"^ENTRY (.*) ([0-9a-f]{8})$", out, re.M)]
    logs = re.findall(r"^LOG (.*)$", out, re.M)
    return dict(known=int(m.group(1)), count=int(m.group(2)), shown=int(m.group(3)), whole=int(m.group(4), 16), entries=entries, logs=logs)


def make(root, mods):
    for rel, content in mods.items():
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)


def check(cond, what):
    if not cond:
        raise AssertionError(what)


def agrees(exe, root, what):
    got = digest_of(exe, root)
    count, shown, whole = expected(root)
    check(got["known"] == 1 and got["count"] == count and got["shown"] == len(shown) and got["entries"] == shown and got["whole"] == whole,
          "%s: the game says %s and the recipe gives (count %d, %s, whole %016x)" % (what, got, count, shown, whole))
    return got


def cases(exe, tmp):
    n = [0]

    def fresh():
        n[0] += 1
        d = tmp / ("case%d" % n[0]) / "mods"
        d.mkdir(parents=True)
        return d

    # no mods folder, an empty one, and one with nothing in it a mod is made of: the digest of no mods, at once
    empty_whole = int.from_bytes(blake(DOMAIN)[:8], "little")
    root = tmp / "nomods" / "mods"
    root.parent.mkdir()
    got = digest_of(exe, root)
    check(got["whole"] == empty_whole and got["count"] == 0 and got["shown"] == 0, "no mods folder is not the digest of no mods: %s" % got)
    check(any(l.startswith("mods: co-op digest: 0 mods, whole %016x" % empty_whole) for l in got["logs"]), "no log line for no mods: %s" % got["logs"])
    root = fresh()
    make(root, {"notes/readme.txt": b"not a mod"})
    check(agrees(exe, root, "a folder with no mod")["whole"] == empty_whole, "a folder with no mod is not no mods")
    # a mod whose romfs holds nothing, one with only an exefs folder, and mods that are off: none of them is one of the mods
    root = fresh()
    (root / "Hollow" / "romfs").mkdir(parents=True)
    make(root, {"PatchOnly/exefs/main.ips": b"x", "_off/romfs/a.bin": b"a", "-off/romfs/a.bin": b"a"})
    check(agrees(exe, root, "mods that load nothing")["whole"] == empty_whole, "a mod that loads nothing, or one that is off, counts")

    # one mod: the digest is the recipe's, with the log line's numbers
    root = fresh()
    seed = {"Clawshot-seed-16/romfs/Banc/KokiriForest/KokiriForest_Child_Dynamic.bcett.byml.zs": b"\x28\xb5\x2f\xfd chest",
            "Clawshot-seed-16/romfs/Event/EventFlow/Dm_SY_Treasurebox.bfevfl.zs": bytes(range(256)) * 17,
            "Clawshot-seed-16/romfs/GameData/GameDataList.Product.100.byml.zs": b"flags"}
    make(root, seed)
    one = agrees(exe, root, "one mod")
    check(one["count"] == 1 and one["entries"][0][0] == "Clawshot-seed-16", "one mod is not listed by its folder's name: %s" % one["entries"])
    total = sum(len(v) for v in seed.values())
    line = [l for l in one["logs"] if l.startswith("mods: co-op digest: ")]
    check(len(line) == 1 and re.fullmatch(r"mods: co-op digest: 1 mods, 3 files, %d bytes hashed in \d+\.\d{3} s, whole %016x" % (total, one["whole"]), line[0]), "the log line: %s" % line)

    # the same mod somewhere else on the disk, made in another order, in other capitals: the same digest (nothing of this PC's, nothing of the order or the case of a folder)
    other = fresh()
    for rel in reversed(list(seed)):
        make(other, {rel.replace("Clawshot-seed-16", "clawshot-SEED-16"): seed[rel]})
    again = agrees(exe, other, "the same mod elsewhere")
    check(again["whole"] == one["whole"], "the same files in another place, order and case have another digest")
    check(again["entries"][0][0] == "clawshot-SEED-16" and again["entries"][0][1] == one["entries"][0][1], "the listed name is not the folder's own, or its hash moved")

    # every kind of change to the mod changes the digest
    base = one["whole"]
    kinds = {}

    def variant(name, change):
        root = fresh()
        make(root, seed)
        change(root / "Clawshot-seed-16" / "romfs")
        got = agrees(exe, root, name)
        check(got["whole"] != base, "%s: the digest did not change" % name)
        kinds[name] = got["whole"]
        return got

    def flip(romfs):
        p = romfs / "GameData/GameDataList.Product.100.byml.zs"
        p.write_bytes(b"flagz")
    flipped = variant("a byte changed", flip)
    check(flipped["entries"][0][1] != one["entries"][0][1], "a changed byte did not change the mod's own hash")
    variant("a file added", lambda r: (r / "Extra.bin").write_bytes(b"1"))
    variant("a file removed", lambda r: (r / "GameData/GameDataList.Product.100.byml.zs").unlink())
    variant("a file renamed", lambda r: (r / "GameData/GameDataList.Product.100.byml.zs").rename(r / "GameData/GameDataList.Product.101.byml.zs"))
    variant("a file moved", lambda r: ((r / "Moved").mkdir(), (r / "GameData/GameDataList.Product.100.byml.zs").rename(r / "Moved/GameDataList.Product.100.byml.zs")))
    variant("a file made longer", lambda r: (r / "GameData/GameDataList.Product.100.byml.zs").write_bytes(b"flags" + bytes(300 * 1024)))
    check(len(set(kinds.values())) == len(kinds), "two kinds of change gave one digest: %s" % kinds)
    # a change in the last byte of a file longer than one read (the digest reads a file in pieces)
    big = bytes((i * 7 + i // 251) % 256 for i in range(1024 * 1024 + 13))
    root = fresh()
    make(root, {"Big/romfs/Pack/Big.pack.zs": big})
    bigger = agrees(exe, root, "a file of more than one read")
    root = fresh()
    make(root, {"Big/romfs/Pack/Big.pack.zs": big[:-1] + bytes([big[-1] ^ 1])})
    check(agrees(exe, root, "its last byte changed")["whole"] != bigger["whole"], "the last byte of a long file is not in the digest")

    # the folder renamed, moved into another folder, a second mod added: all other digests
    root = fresh()
    make(root, {"seed16/" + rel.split("/", 1)[1]: v for rel, v in seed.items()})
    check(agrees(exe, root, "the folder renamed")["whole"] != base, "a folder with another name has the digest of the first")
    root = fresh()
    make(root, {"contents/0100/" + rel: v for rel, v in seed.items()})
    nested = agrees(exe, root, "the folder in another folder")
    check(nested["whole"] != base and nested["entries"][0][0] == "Clawshot-seed-16", "a mod in another folder: %s" % nested["entries"])
    root = fresh()
    make(root, seed)
    make(root, {"Zeta/romfs/a.bin": b"a"})
    two = agrees(exe, root, "two mods")
    check(two["count"] == 2 and [e[0] for e in two["entries"]] == ["Clawshot-seed-16", "Zeta"], "two mods are not listed by name: %s" % two["entries"])
    check(two["whole"] != base, "a second mod did not change the digest")
    # nothing of the order the folders were made in: a mod named before the first, made after it
    root = fresh()
    make(root, {"Alpha/romfs/a.bin": b"a"})
    make(root, seed)
    ordered = agrees(exe, root, "mods made in the other order")
    root = fresh()
    make(root, seed)
    make(root, {"Alpha/romfs/a.bin": b"a"})
    check(agrees(exe, root, "mods made in the first order")["whole"] == ordered["whole"], "the order the folders were made in changes the digest")

    # folders that are links are not followed, links to files are read
    root = fresh()
    make(root, seed)
    os.symlink("..", root / "Clawshot-seed-16" / "romfs" / "up")
    os.symlink(".", root / "Clawshot-seed-16" / "romfs" / "here")
    linked = agrees(exe, root, "folder links")
    check(linked["whole"] == base, "a link to a folder was followed, or counted")
    root = fresh()
    make(root, seed)
    make(root, {"Elsewhere/target.bin": b"linked bytes"})
    os.symlink(root / "Elsewhere" / "target.bin", root / "Clawshot-seed-16" / "romfs" / "Linked.bin")
    filelinked = agrees(exe, root, "a link to a file")
    check(filelinked["whole"] != base, "a link to a file was not read")

    # a mod whose romfs folder is itself a link (to a folder of the disk, a whole disk in the worst case) is left out, as host/mods.c leaves it out: the walk must not cover its target
    root = fresh()
    make(root, seed)
    make(root, {"Elsewhere/romfs/Banc/x.bin": b"a target that is not a mod of this game", "Elsewhere/romfs/y.bin": b"y"})
    (root / "Linked").mkdir()
    os.symlink(root / "Elsewhere" / "romfs", root / "Linked" / "romfs")
    check(find_mods(root) and "Linked" in [n for n, _ in find_mods(root)], "the fixture has no mod whose romfs is a link")
    two_links = agrees(exe, root, "a mod whose romfs is a link")
    root = fresh()
    make(root, seed)
    make(root, {"Elsewhere/romfs/Banc/x.bin": b"a target that is not a mod of this game", "Elsewhere/romfs/y.bin": b"y"})
    check(two_links["count"] == 2 and [e[0] for e in two_links["entries"]] == ["Clawshot-seed-16", "Elsewhere"], "the link's target is not a mod of its own beside the first: %s" % two_links["entries"])
    check(agrees(exe, root, "the same without the link")["whole"] == two_links["whole"], "a mod whose romfs is a link counted in the digest")

    # a file that cannot be read makes a mod no whole mod is taken for (not as root, which reads everything)
    if os.geteuid() != 0:
        root = fresh()
        make(root, seed)
        target = root / "Clawshot-seed-16" / "romfs" / "GameData/GameDataList.Product.100.byml.zs"
        target.chmod(0)
        try:
            broken = agrees(exe, root, "an unreadable file")
        finally:
            target.chmod(0o644)
        check(broken["whole"] != base and any("cannot be read" in l for l in broken["logs"]), "an unreadable file is not told or counted: %s" % broken["logs"])
    # more mods than are listed: the count and the first twelve by name
    root = fresh()
    make(root, {"mod%02d/romfs/f.bin" % i: bytes([i]) for i in range(15)})
    many = agrees(exe, root, "fifteen mods")
    check(many["count"] == 15 and many["shown"] == 12 and many["entries"][0][0] == "mod00" and many["entries"][11][0] == "mod11", "fifteen mods: %s" % many["entries"])
    # a mod's name with characters a screen is not given
    root = fresh()
    make(root, {"caf\u00e9 \"x\"/romfs/f.bin": b"1"})
    odd = digest_of(exe, root)
    check(odd["entries"][0][0] == "caf? 'x'", "a name with other characters is listed as %r" % odd["entries"])
    agrees(exe, root, "a name with other characters")
    # what a file manager leaves in a folder is not a change: Windows' Thumbs.db and desktop.ini, macOS's .DS_Store and ._ files and __MACOSX; a file of another name is
    root = fresh()
    make(root, seed)
    make(root, {"Clawshot-seed-16/Thumbs.db": b"t", "Clawshot-seed-16/desktop.ini": b"d", "Clawshot-seed-16/romfs/Banc/.DS_Store": b"s", "Clawshot-seed-16/romfs/Banc/._x.bin": b"a",
                "Clawshot-seed-16/romfs/__MACOSX/a.bin": b"m", "Clawshot-seed-16/romfs/THUMBS.DB": b"t", "Clawshot-seed-16/romfs/Desktop.ini": b"d"})
    check(agrees(exe, root, "files a file manager leaves")["whole"] == base, "a file a file manager leaves changed the digest")
    root = fresh()
    make(root, seed)
    make(root, {"Clawshot-seed-16/romfs/thumbs.db.bin": b"t"})
    check(agrees(exe, root, "a file named like one a file manager leaves")["whole"] != base, "a file whose name only starts like a junk file was left out")
    return n[0]


def wiring():
    """host/hos_main.c: the digest is marked pending before co-op starts and hashing starts once the loader has found the mods."""
    text = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    pending, init, loader, start = (text.find(s) for s in ("coop_set_mods_pending();", "        coop_init();", "hos_mods_init(image);", "hos_coop_mods_start();"))
    check(min(pending, init, loader, start) >= 0 and pending < init, "host/hos_main.c does not mark the mods pending before co-op starts")
    check(start > loader and text.count("hos_coop_mods_start();") == 1, "host/hos_main.c does not start hashing the mods right after the loader found them")
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    check('f.endswith(".c")' in build, "nx2/build.py no longer builds every host/*.c: host/coop_mods.c would not be linked")
    print("coop_mods: wired in host/hos_main.c (pending before co-op starts, hashing after the loader), built with every host/*.c")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--mutations", action="store_true")
    a = p.parse_args()
    try:
        wiring()
    except AssertionError as e:
        print("FAIL coop_mods: %s" % e)
        return 1
    with tempfile.TemporaryDirectory(prefix="longshot-coop-mods-") as temp:
        folder = Path(temp)
        (folder / "build").mkdir()
        exe = compile_fixture(a.cc, folder / "build")
        (folder / "run").mkdir()
        try:
            count = cases(exe, folder / "run")
        except AssertionError as e:
            print("FAIL coop_mods: %s" % e)
            return 1
        print("coop_mods: %d mods folders hashed by the game and by the recipe, and every kind of change changed the digest" % count)
        if a.mutations:
            source = (ROOT / "host" / "coop_mods.c").read_text(encoding="utf-8")
            survived = []
            for name, old, new in MUTATIONS:
                if source.count(old) != 1:
                    raise SystemExit("FAIL: mutation target must occur once in host/coop_mods.c: %r (%d)" % (old, source.count(old)))
                work = folder / ("mutation-" + name)
                work.mkdir()
                (work / "coop_mods.c").write_text(source.replace(old, new), encoding="utf-8")
                mexe = compile_fixture(a.cc, work, work / "coop_mods.c")
                (work / "run").mkdir()
                try:
                    cases(mexe, work / "run")
                except AssertionError:
                    print("coop_mods: mutation %r is caught" % name)
                    continue
                survived.append(name)
                print("FAIL: mutation %r passed every case" % name)
            if survived:
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
