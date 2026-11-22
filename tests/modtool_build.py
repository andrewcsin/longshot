"""Builds `longshot mod` without the game (tests/modtool_main.c with host/modtool/ over QuickJS-ng, miniz and the game's
SHA-256 and manifest reader and zstd's decoder, as nx2/build.py compiles them into the game), for tests/test_modtool_shim.py and
tests/test_modtool_cli.py. With the game's TypeScript compiler when scripts/longshot_ts.py build made it (LONGSHOT_TS).
Standard library only.

    from modtool_build import build
    exe = build(cc, out_folder)
"""
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
QJS = ROOT / "third_party/quickjs-ng"
MINIZ = ROOT / "third_party/miniz"
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SRCS = ("common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
             "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
             "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c")   # (nx2/build.py zstd_jobs's)
MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO", "-DMINIZ_NO_TIME"]   # (nx2/build.py's)
TS_LIB = ROOT / "host/ts/lib/linux/liblongshot_ts.a"
TS_NATIVE = ["-lgcc_s", "-lutil", "-lrt", "-lpthread", "-lm", "-ldl", "-lc"]   # (scripts/longshot_ts.py NATIVE_LIBS)


def build(cc, out, ts=True):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    exe = out / ("modtool_test" + (".exe" if os.name == "nt" else ""))
    objs = []
    for name in ("quickjs.c", "libregexp.c", "libunicode.c", "dtoa.c"):
        obj = out / ("qjs_" + name[:-2] + ".o")
        subprocess.run([cc, "-c", "-O1", "-w", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-funsigned-char", str(QJS / name),
                        "-o", str(obj)], check=True)
        objs.append(str(obj))
    obj = out / "miniz.o"
    subprocess.run([cc, "-c", "-O1", "-w"] + MINIZ_FLAGS + [str(MINIZ / "miniz.c"), "-o", str(obj)], check=True)
    objs.append(str(obj))
    for rel in ZSTD_SRCS:   # (zstd's decoder, as the game links it: zlib.zstdDecompressSync)
        obj = out / ("zstd_" + Path(rel).stem + ".o")
        subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0",
                        str(ZSTD / rel), "-o", str(obj)], check=True)
        objs.append(str(obj))
    with_ts = ts and TS_LIB.is_file() and os.name != "nt"
    for src in ("host/modtool/modtool.c", "host/modtool/natives.c", "host/mod_archive.c", "host/mod_json.c",
                "host/mod_manifest.c", "tests/modtool_main.c"):
        obj = out / (Path(src).stem + ".o")
        subprocess.run([cc, "-c", "-std=gnu23", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation",
                        "-Werror=implicit-function-declaration", "-D_GNU_SOURCE"] +
                       (["-DLONGSHOT_TS"] if with_ts and src.endswith("natives.c") else []) + MINIZ_FLAGS +
                       ["-I", str(ROOT / "host"), "-I", str(QJS), "-I", str(MINIZ), "-I", str(ZSTD), str(ROOT / src), "-o",
                        str(obj)],
                       check=True)
        objs.append(str(obj))
    subprocess.run([cc] + objs + ([str(TS_LIB)] + TS_NATIVE if with_ts else []) + ["-lm", "-lpthread", "-ldl", "-o", str(exe)],
                   check=True)
    return exe, with_ts
