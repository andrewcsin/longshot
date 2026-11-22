"""The romfs extraction's workers: the tree they write is the serial extraction's, file for file and byte for byte, and a
second extraction over the same output writes nothing again.

nx2/nup.py extract walks a title's tree and writes its members. With more than one member it hands them to a small thread
pool (nx2/nup.py extract_workers: LONGSHOT_NUP_WORKERS, else one per GB free, 4 at most, never the CPU count: a worker
holds a zstd frame's window and this PC freezes when a build opens many). Each worker opens the package for itself, so the
package's seeks are never shared; the output's folders are made before the workers start, and the progress counter and the
heads list are the main thread's. This is the game-free check that the result does not depend on the worker count: the
same file set and the same SHA-256 of every member as one worker's, and a second run over that output writes nothing.

python -I -B tests/test_nup_extract_parallel.py
"""
import hashlib
import importlib.util
import io
from contextlib import redirect_stdout
import os
from pathlib import Path
import struct
import sys
import tempfile

import zstandard

RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


nup = load("test_nup_extract", ROOT / "nx2" / "nup.py")
compressor = zstandard.ZstdCompressor(write_checksum=True)


def package(files):
    """One title whose root holds files and folders: files is [(relative path, logical bytes, codec)], the folders made
    from the paths. No game content."""
    dirs = [""]                      # (root first, then each folder the paths name, in first-seen order)
    children = [0]                   # (the node index of every child, per folder: a folder's index is below the files')
    rows = []
    for rel, logical, codec in files:
        parts = rel.split("/")
        parent = 0
        for depth in range(len(parts) - 1):
            path = "/".join(parts[:depth + 1])
            if path not in dirs:
                dirs.append(path)
                children.append(0)
            parent = dirs.index(path)
        rows.append((parent, parts[-1], logical, codec))
    titles, nd, nf = 1, len(dirs), len(rows)
    order = [list() for _ in dirs]
    for index, (parent, _, _, _) in enumerate(rows):
        order[parent].append(nd + index)
    for index in range(1, nd):       # (a folder is one of its parent's children, wherever its path first appeared)
        parent = 0
        parts = dirs[index].split("/")
        for depth in range(len(parts) - 1):
            parent = dirs.index("/".join(parts[:depth + 1]))
        order[parent].append(index)
    kids = [k for slot in order for k in slot]
    files_at = 0xb0 + 64 * titles + 24 * nd
    kids_at = files_at + 80 * nf
    strings = bytearray()
    dir_names = []
    for folder in dirs:
        base = folder.split("/")[-1] if folder else ""
        dir_names.append((len(strings), len(base.encode())))
        strings += base.encode()
    file_names = []
    for _, name, _, _ in rows:
        file_names.append((len(strings), len(name.encode())))
        strings += name.encode()
    strings_at = kids_at + 4 * len(kids)
    blob_at = (strings_at + len(strings) + 15) & ~15
    blob = bytearray(blob_at)
    blob[:4], blob[0x80:0x84] = b"NUP\x01", b"TOC\x01"
    struct.pack_into("<QQ", blob, 8, 0x80, blob_at - 0x80)
    struct.pack_into("<IQQQQ", blob, 0x84, titles, nd, nf, strings_at - 0x80, len(strings))
    struct.pack_into("<Q", blob, 0x38, blob_at)
    struct.pack_into("<QIIII", blob, 0xb0, 1, 0, 0xffffffff, 0, 1)
    first = 0
    for index in range(nd):
        no, nl = dir_names[index]
        struct.pack_into("<4I", blob, 0xb0 + 64 * titles + 24 * index, no, nl, first, len(order[index]))
        first += len(order[index])
    for i, child in enumerate(kids):
        struct.pack_into("<I", blob, kids_at + 4 * i, child)
    blob[strings_at:strings_at + len(strings)] = strings
    seen = {}
    for index, (_, name, logical, codec) in enumerate(rows):
        stored = compressor.compress(logical) if codec else logical
        if (stored, codec) not in seen:
            blob.extend(bytes((-len(blob)) % 16))
            seen[stored, codec] = len(blob)
            blob.extend(stored)
        at = files_at + 80 * index
        no, nl = file_names[index]
        struct.pack_into("<IIQQQ", blob, at, no, nl, len(logical), seen[stored, codec], len(stored))
        blob[at + 32:at + 64] = hashlib.sha256(logical).digest()
        blob[at + 64] = codec
    struct.pack_into("<Q", blob, 0x40, len(blob))
    blob[24:56] = hashlib.sha256(blob[0x80:blob_at]).digest()
    return blob


def tree(root):
    """Every file under root, by its path there, with its SHA-256"""
    out = {}
    for folder, _, files in os.walk(root):
        for name in files:
            path = os.path.join(folder, name)
            with open(path, "rb") as f:
                out[os.path.relpath(path, root)] = hashlib.sha256(f.read()).hexdigest()
    return out


def stats(root):
    """Every file under root: its inode and modification time (what a second extraction must leave alone)"""
    out = {}
    for folder, _, files in os.walk(root):
        for name in files:
            path = os.path.join(folder, name)
            info = os.stat(path)
            out[os.path.relpath(path, root)] = (info.st_ino, info.st_mtime_ns)
    return out


def check(what, ok):
    if not ok:
        raise SystemExit("FAIL: " + what)


def main():
    game = compressor.compress(b"a game file's own zstd frame" * 300)
    files = [("plain.bin", b"first" * 3000, 0),
             ("packed.bin", b"second" * 9000, 1),
             ("model.zs", game, 0),
             ("packs/model.zs", game, 1),
             ("packs/more/z.txt", b"third" * 1000, 0),
             ("packs/more/z2.zs", compressor.compress(b"fourth" * 5000), 1),
             ("packs/other/empty.bin", b"", 0),
             ("tail.bin", bytes(range(256)) * 512, 0)]
    with tempfile.TemporaryDirectory(prefix="longshot-nup-parallel-") as d:
        path = Path(d) / "tree.nup"
        path.write_bytes(package(files))
        reader = nup.Nup(str(path))
        try:
            results = []
            for workers, name in (("1", "serial"), ("4", "parallel")):
                os.environ["LONGSHOT_NUP_WORKERS"] = workers
                out = Path(d) / name
                with redirect_stdout(io.StringIO()):
                    results.append(nup.extract(reader, reader.titles[0], str(out), only="romfs", quiet=True))
                check("%s extraction wrote every member" % name, results[-1][0] == len(files))
                check("%s extraction's bytes are the package's" % name,
                      results[-1][1] == sum(len(logical) for _, logical, _ in files))
            os.environ.pop("LONGSHOT_NUP_WORKERS", None)
            serial, parallel = Path(d) / "serial", Path(d) / "parallel"
            check("the parallel tree is the serial tree", tree(serial) == tree(parallel))
            expected = {rel: hashlib.sha256(logical).hexdigest() for rel, logical, _ in files}
            check("every member came out as the package holds it", tree(parallel / "romfs") == expected)

            # (the same output again: nothing is rewritten, whatever the worker count)
            os.environ["LONGSHOT_NUP_WORKERS"] = "4"
            before = {k: v for k, v in stats(parallel).items() if k != nup.HEADS_NAME}
            with redirect_stdout(io.StringIO()):
                again = nup.extract(reader, reader.titles[0], str(parallel), only="romfs", quiet=True)
            check("a second extraction writes no member again", again == (0, 0))
            check("a second extraction leaves every member's inode and time",
                  {k: v for k, v in stats(parallel).items() if k != nup.HEADS_NAME} == before)
        finally:
            reader.f.close()
            os.environ.pop("LONGSHOT_NUP_WORKERS", None)
    print("ok: the parallel extraction's tree is the serial one's, and a second run writes nothing")


if __name__ == "__main__":
    main()
