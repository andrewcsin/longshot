"""A mod's package (.lsmod) or plain .zip: host/mod_archive.c, over third_party/miniz, takes what the Modding API spec's
section 5.5 allows and refuses the rest with its reason, before anything is unpacked; an unpack goes into a fresh folder and
is renamed to the package's SHA-256, and a failed one leaves nothing.

Every archive here is made by this test with Python's zipfile, or by hand where zipfile will not write what is refused
(names patched in place, overlapping entries, several disks). No game data.

    python -I tests/test_mod_archive.py [--cc gcc]
"""
import argparse
import hashlib
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import warnings
import zipfile
import zlib

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
               "-DMINIZ_NO_TIME"]


def build(cc, out):
    exe = out / ("mod_archive_test" + (".exe" if os.name == "nt" else ""))
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration",
                    "-I", str(ROOT / "host"), "-I", str(ROOT / "third_party/miniz"), *MINIZ_FLAGS,
                    str(ROOT / "tests/mod_archive_test.c"), str(ROOT / "host/mod_archive.c"),
                    str(ROOT / "third_party/miniz/miniz.c"), "-o", str(exe)], check=True)
    return exe


# ---- making archives ----

def make(entries):
    """entries: (name, data) or dicts {name (str or bytes), data, method, flags, attr, system, extra}. A bytes name, or one
    zipfile would change (a NUL, a backslash), is written as a placeholder and patched in place afterwards; so are the
    flags, which zipfile's writestr sets itself"""
    buf = io.BytesIO()
    raws = []
    flags = []
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")   # (zipfile warns of a duplicate name: some of these are on purpose)
        with zipfile.ZipFile(buf, "w") as z:
            for e in entries:
                if isinstance(e, tuple):
                    e = {"name": e[0], "data": e[1]}
                name = e["name"]
                raw = name if isinstance(name, bytes) else None
                if raw is None and ("\0" in name or "\\" in name):
                    raw = name.encode("utf-8")
                info = zipfile.ZipInfo("p" * len(raw) if raw is not None else name, date_time=(2026, 1, 1, 0, 0, 0))
                info.compress_type = e.get("method", zipfile.ZIP_DEFLATED)
                flags.append(e.get("flags", 0))
                if "system" in e:
                    info.create_system = e["system"]
                if "attr" in e:
                    info.external_attr = e["attr"]
                info.extra = e.get("extra", b"")
                z.writestr(info, e.get("data", b""))
                raws.append(raw)
    blob = bytearray(buf.getvalue())
    for i, raw in enumerate(raws):
        if raw is not None:
            patch_name(blob, i, raw)
    for i, bits in enumerate(flags):
        if bits:
            at = central(blob)[0][i]
            local_at = struct.unpack_from("<I", blob, at + 42)[0]
            for off in (at + 8, local_at + 6):
                struct.pack_into("<H", blob, off, struct.unpack_from("<H", blob, off)[0] | bits)
    return bytes(blob)


def central(blob):
    """[(offset of each central header)], the central directory's offset"""
    eocd = blob.rindex(b"PK\x05\x06")
    count, size, start = struct.unpack_from("<HII", blob, eocd + 10)
    out, at = [], start
    for _ in range(count):
        assert blob[at:at + 4] == b"PK\x01\x02"
        out.append(at)
        n, x, c = struct.unpack_from("<HHH", blob, at + 28)
        at += 46 + n + x + c
    return out, start


def patch_name(blob, index, raw, local=True, central_too=True):
    """Entry index's name bytes replaced (the same length) in its local header, its central one, or both"""
    at = central(blob)[0][index]
    n = struct.unpack_from("<H", blob, at + 28)[0]
    assert n == len(raw)
    local_at = struct.unpack_from("<I", blob, at + 42)[0]
    if central_too:
        blob[at + 46:at + 46 + n] = raw
    if local:
        blob[local_at + 30:local_at + 30 + n] = raw


def local_header(name, data):
    return struct.pack("<IHHHHHIIIHH", 0x04034b50, 20, 0, 0, 0, 0, zlib.crc32(data), len(data), len(data), len(name), 0) + name + data


def central_header(name, data, offset, size=None):
    size = len(data) if size is None else size
    return struct.pack("<IHHHHHHIIIHHHHHII", 0x02014b50, 20, 20, 0, 0, 0, 0, zlib.crc32(data), size, size, len(name), 0, 0,
                       0, 0, 0, offset) + name


def end_record(count, size, start, disk=0, cdisk=0):
    return struct.pack("<IHHHHIIH", 0x06054b50, disk, cdisk, count, count, size, start, 0)


def overlapping():
    """b.txt's local header and data sit inside a.txt's stored data: two entries, one set of bytes"""
    inner = local_header(b"b.txt", b"hello")
    outer = local_header(b"a.txt", inner)
    cd = central_header(b"a.txt", inner, 0) + central_header(b"b.txt", b"hello", 30 + 5)
    return outer + cd + end_record(2, len(cd), len(outer))


def into_central():
    """a.txt claims more stored bytes than there are before the central directory (there are that many in the file)"""
    body = local_header(b"a.txt", b"hello")
    cd = central_header(b"a.txt", b"hello", 0, size=20)
    return body + cd + end_record(1, len(cd), len(body))


def zip64_huge():
    """a.txt's central header says, in a Zip64 extra field, that it holds 2^64-1 compressed bytes: the end of its data
    wraps around past zero unless the sum is checked"""
    body = local_header(b"a.txt", b"hello")
    extra = struct.pack("<HHQQ", 0x0001, 16, 5, 0xFFFFFFFFFFFFFFFF)   # (uncompressed, then compressed)
    cd = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014b50, 45, 45, 0, 0, 0, 0, zlib.crc32(b"hello"), 0xFFFFFFFF, 0xFFFFFFFF,
                     5, len(extra), 0, 0, 0, 0, 0) + b"a.txt" + extra
    return body + cd + end_record(1, len(cd), len(body))


def two_end_records():
    """the end record's comment is a second end record, whose own (empty) comment also ends the file"""
    blob = bytearray(make([("a.txt", b"x")]))
    eocd = blob.rindex(b"PK\x05\x06")
    fake = bytes(blob[eocd:eocd + 22])
    struct.pack_into("<H", blob, eocd + 20, 22)
    return bytes(blob) + fake


def fake_end_record():
    """the end record's comment holds a fake one (not at the comment's end, so not a second real one) whose central
    directory runs on through the real end record: miniz, which takes the last signature, would read that one"""
    blob = bytearray(make([("a.txt", b"x"), ("b.txt", b"y")]))
    heads, start = central(blob)
    eocd = blob.rindex(b"PK\x05\x06")
    fake = end_record(2, len(blob) - start, start)   # (its directory runs up to it, through the real record: no gap)
    tail = fake + b"xxxxx"
    struct.pack_into("<H", blob, eocd + 20, len(tail))
    return bytes(blob) + tail


def gap_before_end():
    """four bytes between the central directory and its end record: miniz would move every offset by them"""
    blob = make([("a.txt", b"x")])
    eocd = blob.rindex(b"PK\x05\x06")
    return blob[:eocd] + b"JUNK" + blob[eocd:]


def many_entries(n):
    return make([{"name": "f%d" % i, "data": b"", "method": zipfile.ZIP_STORED} for i in range(n)])


def multi_disk():
    blob = bytearray(make([("a.txt", b"x")]))
    eocd = blob.rindex(b"PK\x05\x06")
    struct.pack_into("<HH", blob, eocd + 4, 1, 1)
    return bytes(blob)


def unicode_path_extra(raw, text):
    data = b"\x01" + struct.pack("<I", zlib.crc32(raw)) + text.encode("utf-8")
    return struct.pack("<HH", 0x7075, len(data)) + data


def zeros_zip(n):
    return make([("zeros.bin", b"\0" * n)])


ACCEPTED = {
    "a package": [("mod.json", b'{"id": "local/x"}'), ("scripts/", b""), ("scripts/main.js", b"export {};")],
    "an emulator mod in a folder": [("My Mod/romfs/Data/thing.bin", b"abc")],
    "a UTF-8 name, marked": [("café/ゲーム.txt", b"x")],
    "a UTF-8 name, by the Unicode Path extra field": [
        {"name": b"caf\x82.txt", "data": b"x", "extra": unicode_path_extra(b"caf\x82.txt", "café.txt")}],
    "a stored entry": [{"name": "a.png", "data": b"\x89PNG....", "method": zipfile.ZIP_STORED}],
    "zeros, small enough to be held to no ratio": [("zeros.bin", b"\0" * (1 << 20))],
    "a zstd stream (the game's .zs files are allowed)": [("romfs/a.zs", b"\x28\xb5\x2f\xfd" + b"\0" * 300)],
    "a ~ that is no short name": [("a~b.txt", b"x"), ("~1x/y.txt", b"y"), ("x~.txt", b"z")],
}

REFUSED = [
    ("absolute", [("/etc/x", b"x")], "an absolute name: /etc/x"),
    ("drive", [{"name": "C:x", "data": b"x"}], "a ':' (a drive or a stream) in C:x"),
    ("stream", [("a.txt:hidden", b"x")], "a ':' (a drive or a stream) in a.txt:hidden"),
    ("backslash", [{"name": "a\\b.txt", "data": b"x"}], "a backslash in a\\b.txt"),
    ("dot dot", [("a/../b.txt", b"x")], "a \".\" or \"..\" part in a/../b.txt"),
    ("dot", [("./b.txt", b"x")], "a \".\" or \"..\" part in ./b.txt"),
    ("empty part", [("a//b.txt", b"x")], "an empty part in a//b.txt"),
    ("NUL", [{"name": "a\0b.txt", "data": b"x"}], "a NUL in a name"),
    ("control", [{"name": b"a\x01b.txt", "data": b"x"}], "a control character in a name"),
    ("device", [("sub/con.txt", b"x")], "a Windows device name in sub/con.txt"),
    ("device with a number", [("LPT1", b"x")], "a Windows device name in LPT1"),
    ("trailing dot", [("a./b.txt", b"x")], "a part that ends with a dot or a space in a./b.txt"),
    ("trailing space", [("b.txt ", b"x")], "a part that ends with a dot or a space in b.txt "),
    ("windows character", [("a?.txt", b"x")], "a character Windows refuses in a?.txt"),
    ("combining mark (NFD)", [("café.txt", b"x")], "a combining mark or an invisible character in"),
    ("not marked as UTF-8", [{"name": b"caf\x82.txt", "data": b"x"}], "a name that is not UTF-8"),
    ("marked, not UTF-8", [{"name": b"caf\xc3.txt", "data": b"x", "flags": 0x800}], "a name that is not UTF-8"),
    ("UTF-8, not marked", [{"name": "café.txt".encode("utf-8"), "data": b"x"}],
     "a name that is not ASCII and not marked as UTF-8"),
    ("symlink", [{"name": "link", "data": b"/etc/passwd", "system": 3, "attr": (0o120777 << 16)}],
     "link: a link or a special file"),
    ("fifo", [{"name": "pipe", "data": b"", "system": 3, "attr": (0o010644 << 16)}], "pipe: a link or a special file"),
    ("reparse point", [{"name": "r", "data": b"x", "attr": 0x400}], "r: a reparse point (a link)"),
    ("folder attribute on a file", [{"name": "d", "data": b"x", "attr": 0x10}], "d: a folder's attribute on a file"),
    ("duplicate", [("a.txt", b"1"), ("a.txt", b"2")], "two entries named a.txt"),
    ("duplicate by case", [("Dir/A.txt", b"1"), ("dir/a.TXT", b"2")], "two entries named"),
    ("duplicate by case, Latin-1", [("É.txt", b"1"), ("é.txt", b"2")], "two entries named"),
    ("duplicate by case, Cyrillic", [("Д.txt", b"1"), ("д.txt", b"2")], "two entries named"),
    ("file and folder", [("a", b"1"), ("A/b.txt", b"2")], "a is a file and a folder"),
    ("encrypted", [{"name": "a.txt", "data": b"x", "flags": 0x1}], "a.txt: encrypted or a patch"),
    ("bzip2", [{"name": "a.txt", "data": b"x" * 100, "method": zipfile.ZIP_BZIP2}],
     "a.txt: compressed with method 12 (only stored and deflate)"),
    ("lzma", [{"name": "a.txt", "data": b"x" * 100, "method": zipfile.ZIP_LZMA}],
     "a.txt: compressed with method 14 (only stored and deflate)"),
    ("ratio", None, "zeros.bin: compressed more than 200 to 1"),
    ("archive by name", [("romfs/inner.zip", b"not really")], "an archive inside the archive: romfs/inner.zip"),
    ("archive by name, .lsmod", [("x.LSMOD", b"not really")], "an archive inside the archive: x.LSMOD"),
    ("archive by name, .tar.gz", [("x.tar.gz", b"not really")], "an archive inside the archive: x.tar.gz"),
    ("a short name", [("PROGRA~1/x.txt", b"x")], "a part like a Windows short name (~1) in PROGRA~1/x.txt"),
    ("a short name with an extension", [("readme~12.txt", b"x")], "a part like a Windows short name (~1) in readme~12.txt"),
    ("a Unicode Path field with the wrong CRC", [
        {"name": b"caf\x82.txt", "data": b"x", "extra": unicode_path_extra(b"cafe.txt", "café.txt")}],
     "a name that is not UTF-8"),
    ("a name past 1024 bytes", [("/".join(["d" * 200] * 5) + "/xxxxxxxxxxxxxxxxxxxxxxxxxxx", b"x")],
     "a name longer than 1024 bytes"),
    ("a part past 255 bytes", [("d/" + "x" * 256, b"x")], "a part longer than 255 bytes in"),
]


def check_refusals(exe, tmp):
    failures = []
    archives = [(n, make(e) if e is not None else zeros_zip(4 << 20), w) for n, e, w in REFUSED]
    local = bytearray(make([("good.txt", b"x")]))
    patch_name(local, 0, b"evil.txt"[:8], local=True, central_too=False)
    archives += [
        ("local name differs", bytes(local), "good.txt: its local header names another file"),
        ("overlap", overlapping(), "a.txt and b.txt overlap"),
        ("into the central directory", into_central(), "a.txt: its data runs into the central directory"),
        ("several disks", multi_disk(), "an archive on several disks"),
        ("not a zip", b"just some text", "not a zip archive (no end of central directory)"),
        ("a Zip64 size of 2^64-1", zip64_huge(), "a.txt: claims more data than the archive holds"),
        ("two end records", two_end_records(), "two end of central directory records"),
        ("a fake end record in the comment", fake_end_record(), "the central directory is not where the end record says"),
        ("more than 50000 entries", many_entries(50001), "more than 50000 entries"),
        ("bytes before the end record", gap_before_end(), "something between the central directory and its end record"),
    ]
    for name, blob, want in archives:
        path = tmp / "case.zip"
        path.write_bytes(blob)
        for mode in ("open", "memory"):
            out = subprocess.run([str(exe), mode, str(path)], capture_output=True, check=True).stdout.decode("utf-8", "replace")
            if not out.startswith("refused ") or want not in out:
                failures.append("%s (%s): want refused with %r, got %r" % (name, mode, want, out.strip()))
    return failures


def check_limits(exe, tmp):
    """The caps, at small limits given to the reader (the defaults are 50000 entries, 16 GiB, 4 GiB a file, 1024 bytes)"""
    failures = []
    path = tmp / "limits.zip"
    path.write_bytes(make([("a.bin", b"12345678"), ("b.bin", b"12345678"), ("c/d.bin", b"")]))
    for limits, want in ((("2", "100", "100", "100"), "more than 2 entries"),
                         (("3", "10", "100", "100"), "unpacks to more than the limit for a mod"),
                         (("3", "100", "5", "100"), "a.bin: unpacks to more than the limit for one file"),
                         (("3", "100", "100", "6"), "a name longer than 6 bytes"),
                         (("3", "16", "8", "7"), None)):
        out = subprocess.run([str(exe), "limits", *limits, str(path)], capture_output=True, check=True).stdout.decode("utf-8")
        if want is None and not out.startswith("ok 3 "):
            failures.append("limits %s: want ok, got %r" % (limits, out.strip()))
        elif want is not None and (not out.startswith("refused ") or want not in out):
            failures.append("limits %s: want refused with %r, got %r" % (limits, want, out.strip()))
    path.write_bytes(many_entries(50000))
    out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
    if not out.startswith("ok 50000 "):
        failures.append("50000 entries are allowed: %r" % out.splitlines()[0])
    return failures


def check_accepted(exe, tmp):
    failures = []
    for name, entries in ACCEPTED.items():
        path = tmp / "case.zip"
        path.write_bytes(make(entries))
        out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
        if not out.startswith("ok "):
            failures.append("%s: want ok, got %r" % (name, out.strip()))
    # (what the listing says)
    path = tmp / "pkg.lsmod"
    path.write_bytes(make(ACCEPTED["a package"]))
    out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8").splitlines()
    if out[0] != "ok 3 1 0" or "entry 1 0 scripts" not in out or "entry 0 10 scripts/main.js" not in out:
        failures.append("the package's listing: %r" % out)
    path.write_bytes(make(ACCEPTED["an emulator mod in a folder"]))
    out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
    if not out.startswith("ok 1 0 1"):
        failures.append("an emulator mod is not recognised: %r" % out)
    path.write_bytes(make([("a/b/c/d/romfs/x", b"x")]))   # (five levels down: too deep)
    out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
    if not out.startswith("ok 1 0 0"):
        failures.append("romfs five levels down is taken as an emulator mod: %r" % out)
    path.write_bytes(make(ACCEPTED["a UTF-8 name, by the Unicode Path extra field"]))
    out = subprocess.run([str(exe), "open", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
    if "entry 0 1 café.txt" not in out:
        failures.append("the Unicode Path extra field's name is not used: %r" % out)
    return failures


def check_unpack(exe, tmp):
    failures = []
    cache = tmp / "cache"
    cache.mkdir()
    entries = [("mod.json", b'{"id": "local/x"}'), ("scripts/main.js", b"export {};"), ("empty/", b""),
               ("Zélda/ゲーム.txt", "ゲーム".encode("utf-8"))]
    pkg = tmp / "mod.lsmod"
    pkg.write_bytes(make(entries))
    digest = hashlib.sha256(pkg.read_bytes()).hexdigest()
    run = lambda: subprocess.run([str(exe), "unpack", str(pkg), str(cache)], capture_output=True, check=True).stdout.decode("utf-8")
    out = run()
    folder = cache / digest
    if out.strip() != "unpacked %s/%s" % (cache, digest):
        failures.append("unpack: %r (want the folder named by SHA-256 %s)" % (out.strip(), digest))
    elif (folder / "scripts/main.js").read_bytes() != b"export {};" or not (folder / "empty").is_dir() or \
            (folder / "Zélda/ゲーム.txt").read_text(encoding="utf-8") != "ゲーム":
        failures.append("unpack: the files are not what the archive holds")
    if run().strip() != out.strip():
        failures.append("a second unpack of the same package does not find the first")
    leftovers = [p.name for p in cache.iterdir() if p.name.startswith(".unpack-")]
    if leftovers:
        failures.append("unpack left its fresh folders behind: %s" % leftovers)
    # (an archive whose entry turns out to be an archive: refused while unpacking, and nothing left)
    inner = make([("x.txt", b"x")])
    bad = tmp / "nested.zip"
    bad.write_bytes(make([("a.txt", b"a"), ("data.bin", inner)]))
    out = subprocess.run([str(exe), "unpack", str(bad), str(cache)], capture_output=True, check=True).stdout.decode("utf-8")
    if out.strip() != "refused an archive inside the archive: data.bin":
        failures.append("an archive by its bytes: %r" % out.strip())
    if sorted(p.name for p in cache.iterdir()) != [digest]:
        failures.append("a refused unpack left something in the cache: %s" % sorted(p.name for p in cache.iterdir()))
    out = subprocess.run([str(exe), "read", str(pkg), "mod.json"], capture_output=True, check=True).stdout
    if out != b'{"id": "local/x"}':
        failures.append("read mod.json: %r" % out)
    return failures


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if not shutil.which(a.cc):
        print("skipped: no %s" % a.cc)
        return 0
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        exe = build(a.cc, tmp)
        failures = check_refusals(exe, tmp) + check_limits(exe, tmp) + check_accepted(exe, tmp) + check_unpack(exe, tmp)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("mod archives: %d refused as they should be, %d taken, the limits held, unpacked by hash" % (len(REFUSED) + 10, len(ACCEPTED)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
