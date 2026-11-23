"""Compile and run the prepared-texture cache's rules (gpu/vk/tex_cache.h: the key, the producer stamp, the file's header, the
payload's layout and copy regions, eviction, the size rules and the cost model; no game, no GPU), then its store
(gpu/vk/tex_cache.cpp, tests/tex_cache_store_test.cpp) on a temporary folder: files written whole and named by their key, listed
at a later start, read back byte for byte, a bad file refused and deleted, the eviction at the start, stale temporary files, the cap.

python -I -B tests/test_tex_cache.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="tex-cache-") as tmp:
        exe = Path(tmp) / "tex-cache"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_tex_cache.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        store = Path(tmp) / "tex-cache-store"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread",
                        str(ROOT / "tests/tex_cache_store_test.cpp"), str(ROOT / "gpu/vk/tex_cache.cpp"), "-o", str(store)],
                       check=True)
        folder = Path(tmp) / "folder"
        folder.mkdir()
        subprocess.run([str(store), str(folder)], check=True, timeout=120)


if __name__ == "__main__":
    main()
