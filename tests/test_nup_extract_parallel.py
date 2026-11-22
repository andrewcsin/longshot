"""The romfs extraction's workers: the tree they write is the serial extraction's, file for file and byte for byte, a second
extraction over the same output writes nothing again, and stale `.part` temporaries go wherever their member is.

nx2/nup.py extract walks a title's tree and writes its members. With more than one member it hands them to a small thread
pool (nx2/nup.py extract_workers: LONGSHOT_NUP_WORKERS, else one per GiB free, 4 at most, never the CPU count: a worker
holds a zstd frame's window and this PC freezes when a build opens many). Each worker opens the package for itself, so the
package's seeks are never shared; the output's folders are made before the workers start, and the progress counter and the
heads list are the main thread's.

This is the game-free check: it drives nup.extract_one from two threads at once (a barrier) and requires that two workers
are seen, so a fall-back to one worker fails here; it compares the same file set and SHA-256 of every member against one
worker's; it plants a `.part` beside every member and requires every one gone (the old first-write-only clean-up left most
of them); and it requires a second run, where every member is already there, to write nothing and still remove a planted
`.part`.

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
import threading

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


def stale_parts(root):
    """Every *.part under root (the temporaries an interrupted extraction leaves)"""
    return [os.path.join(folder, name) for folder, _, names in os.walk(root) for name in names if name.endswith(".part")]


def check(what, ok):
    if not ok:
        raise SystemExit("FAIL: " + what)


def test_worker_defaults():
    """The worker count follows memory (the cgroup limit included) and the build's own worker count, not the CPUs alone."""
    real_avail, real_limit = nup.available_mb, nup.cgroup_limit_mb
    saved = {name: os.environ.pop(name, None) for name in ("LONGSHOT_NUP_WORKERS", "LONGSHOT_JOBS")}
    try:
        def seen(avail, limit):
            nup.available_mb = lambda: avail
            nup.cgroup_limit_mb = lambda: limit
            return nup.extract_workers(8)

        check("2 GiB free picks 2 workers", seen(2048, None) == 2)
        check("1 GiB free picks 1 worker", seen(1024, None) == 1)
        check("a 1 GiB cgroup limits 8 GiB free to 1 worker", seen(8192, 1024) == 1)
        check("a 3 GiB cgroup limits 30 GiB free to 3 workers", seen(30720, 3072) == 3)
        check("30 GiB free, no cgroup, is the 4 cap", seen(30720, None) == 4)
        check("no memory reading falls back to 2", seen(None, None) == 2)
        check("one member is one worker", nup.extract_workers(1) == 1)
        seen(8192, None)
        os.environ["LONGSHOT_JOBS"] = "2"
        check("LONGSHOT_JOBS caps the workers", nup.extract_workers(8) == 2)
        os.environ["LONGSHOT_JOBS"] = "0"   # (automatic, as make_game.py reads it)
        check("LONGSHOT_JOBS=0 is automatic", nup.extract_workers(8) == 4)
        os.environ["LONGSHOT_NUP_WORKERS"] = "3"
        check("LONGSHOT_NUP_WORKERS is the explicit override", nup.extract_workers(8) == 3)
    finally:
        nup.available_mb, nup.cgroup_limit_mb = real_avail, real_limit
        for name, value in saved.items():
            os.environ.pop(name, None)
            if value is not None:
                os.environ[name] = value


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
            check("the extraction has a worker path (nup.extract_one/extract_workers)",
                  hasattr(nup, "extract_one") and hasattr(nup, "extract_workers"))
            os.environ["LONGSHOT_NUP_WORKERS"] = "4"
            check("LONGSHOT_NUP_WORKERS sets the worker count", nup.extract_workers(8) == 4)
            os.environ["LONGSHOT_NUP_WORKERS"] = "1"
            check("one worker is one", nup.extract_workers(8) == 1)

            results, out = [], Path(d) / "serial"
            os.environ["LONGSHOT_NUP_WORKERS"] = "1"
            with redirect_stdout(io.StringIO()):
                results.append(nup.extract(reader, reader.titles[0], str(out), only="romfs", quiet=True))
            check("the serial extraction wrote every member", results[-1][0] == len(files))
            check("the serial extraction's bytes are the package's",
                  results[-1][1] == sum(len(logical) for _, logical, _ in files))

            # (a `.part` beside every member: an interrupted builder's. The workers start in any order, so a clean-up that
            # takes only the first written member's leaves the rest.)
            parallel = Path(d) / "parallel"
            for rel, _, _ in files:
                stale = parallel / "romfs" / rel
                stale.parent.mkdir(parents=True, exist_ok=True)
                Path(str(stale) + ".part").write_bytes(b"stale")

            # (two threads inside extract_one at once: a fall-back to one worker waits here and fails the count below)
            seen, real = set(), nup.extract_one
            barrier = threading.Barrier(2, timeout=10)

            def recorded(*args, **kwargs):
                seen.add(threading.get_ident())
                try:
                    barrier.wait()
                except threading.BrokenBarrierError:
                    pass
                return real(*args, **kwargs)

            os.environ["LONGSHOT_NUP_WORKERS"] = "4"
            nup.extract_one = recorded
            try:
                with redirect_stdout(io.StringIO()):
                    results.append(nup.extract(reader, reader.titles[0], str(parallel), only="romfs", quiet=True))
            finally:
                nup.extract_one = real
            check("four workers extract at once (more than one thread seen)", len(seen) > 1)
            check("the parallel extraction wrote every member", results[-1][0] == len(files))
            check("the parallel extraction's bytes are the package's",
                  results[-1][1] == sum(len(logical) for _, logical, _ in files))
            check("every stale .part is removed, not just the first member's", stale_parts(parallel) == [])
            check("the parallel tree is the serial tree", tree(parallel) == tree(Path(d) / "serial"))
            expected = {rel: hashlib.sha256(logical).hexdigest() for rel, logical, _ in files}
            check("every member came out as the package holds it", tree(parallel / "romfs") == expected)

            # (the same output again: nothing is rewritten, whatever the worker count, and a `.part` beside a member that is
            # already there still goes)
            before = {k: v for k, v in stats(parallel).items() if k != nup.HEADS_NAME}
            Path(str(parallel / "romfs" / "packed.bin") + ".part").write_bytes(b"stale")
            with redirect_stdout(io.StringIO()):
                again = nup.extract(reader, reader.titles[0], str(parallel), only="romfs", quiet=True)
            check("a second extraction writes no member again", again == (0, 0))
            check("a second extraction removes a stale .part beside a member already there", stale_parts(parallel) == [])
            check("a second extraction leaves every member's inode and time",
                  {k: v for k, v in stats(parallel).items() if k != nup.HEADS_NAME} == before)

            # (after the worker and `.part` checks, so an old head fails on those first: the default's cgroup reader is
            # newer than the worker pool and the review fix, and its absence must not hide them)
            test_worker_defaults()
        finally:
            reader.f.close()
            os.environ.pop("LONGSHOT_NUP_WORKERS", None)
    print("ok: four workers extract at once, their tree is the serial one's, stale .parts go, and a second run writes nothing")


if __name__ == "__main__":
    main()
