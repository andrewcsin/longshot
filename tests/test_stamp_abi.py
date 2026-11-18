"""The shader caches' key holds no struct size that the program cache does not write as it lies in memory, and the C++ library's version.

longshot_programs.bin, the pipeline cache files, the pipeline notes and the prepare marker are all good for one key,
program_cache_stamp: translator_stamp (gpu/vk/vk_shader.cpp) and kProgramCacheFormat (gpu/vk/vk_progcache.cpp). A word in that key
that moves throws all of them away, and every player prepares every shader again at the next start (251.6 s on a Steam Deck, about
5 minutes on a Ryzen 9 7900X with an RTX 3090). sizeof(Program) was one such word: a Program is written member by member
(put_head and program_cache_save), never as one block, so its size measured members nobody stores, and a member added to it that
changed its size moved the key (#223's four did: the 251.6 s above). What a record holds is the cache's own format:
kProgramCacheFormat and the static_asserts beside it.

Checked here, from the source, without a Vulkan device or a game:
- every sizeof of a type in translator_stamp is of a type the cache writes as one block (put_bytes(o, &x, sizeof x) in a function
  of vk_progcache.cpp that takes the record's bytes and one const T&: today Shader::Info), or of the standard library's own
  vector (the library's layout), or of a fundamental type; and each type the cache writes as a block has its size in the key;
- the C++ library words (abi[]) have a branch for each of the three libraries the project builds with, libc++, Microsoft's and
  libstdc++, and each puts that library's version macro after its number (libstdc++ had `3u, 0u`: no version);
- the words really are what this toolchain's library makes of them: the abi[] initializer is cut out of the source, compiled
  with the C++ compiler (--cxx, the library it uses) and run; its last two words must be the number of the library the compiler
  has and that library's version macro, which must not be 0.

python -I -B tests/test_stamp_abi.py [--cxx g++] [--source <checkout>]   (--source: another tree's gpu/vk, main's for the red run)
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (the standard library's own types whose size tells the library's layout apart: not a struct of ours)
LIBRARY_TYPES = {"std::vector<uint32_t>"}
FUNDAMENTAL = re.compile(r"(?:unsigned\s+)?(?:u?int(?:8|16|32|64)_t|size_t|int|long|short|char|bool|float|double)")
# (the three libraries: the macro each defines, its number in abi[], the number's name in the messages)
LIBRARIES = (("_LIBCPP_VERSION", 1, "libc++"), ("_MSVC_STL_VERSION", 2, "Microsoft's library"), ("_GLIBCXX_RELEASE", 3, "libstdc++"))


def written_as_block(cache):
    """The types program_cache_save writes as one block: a function of vk_progcache.cpp that takes the record's bytes (o) and one
    const T& and calls put_bytes(o, &x, sizeof x) with it (put_info: Shader::Info). {type: the function that writes it}"""
    types = {}
    for m in re.finditer(r"void (\w+)\(std::vector<uint8_t>& o, const ([\w:]+)& (\w+)\)\s*\{", cache):
        if re.search(r"template\s*<[^>]*>\s*$", cache[:m.start()]):   # (put<T>: whatever type its caller gives, not one the cache names)
            continue
        fn, kind, name = m.groups()
        if re.search(r"put_bytes\(o, &%s, sizeof %s\)" % (name, name), block(cache, "void %s(" % fn)):
            types[kind] = fn
    return types


def sizeofs(text):
    """Every sizeof in text as (operand, parenthesised): sizeof(T) and sizeof(T) * n, and sizeof x of an object"""
    found = [(m.group(1).strip(), True) for m in re.finditer(r"\bsizeof\s*\(([^()]+)\)", text)]
    found += [(m.group(1), False) for m in re.finditer(r"\bsizeof\s+([A-Za-z_]\w*)", text)]
    return found


def declared(name, text):
    """name is a variable of the function (const T name = / name[] = / name{), not a type"""
    return re.fullmatch(r"[a-z_]\w*", name) and re.search(r"\b%s\s*(?:\[[^\]]*\])?\s*(?:=|\{)" % name, text) is not None


def check_sizes(stamp, cache, failures):
    blocks = written_as_block(cache)
    if not blocks:
        failures.append("vk_progcache.cpp: no function writes a record's type as one block (put_bytes(o, &x, sizeof x)) any more: "
                        "put_info did; update this check with the cache, and the key's sizes with it")
    for operand, parenthesised in sizeofs(stamp):
        if not parenthesised or FUNDAMENTAL.fullmatch(operand) or operand in LIBRARY_TYPES or operand in blocks:
            continue
        if declared(operand, stamp):
            continue
        failures.append("vk_shader.cpp: translator_stamp holds sizeof(%s), and the program cache does not write a %s as one block "
                        "(as one it writes: %s): the size measures members nobody stores, and a member added to it makes every "
                        "player prepare every shader again. What a record holds is kProgramCacheFormat's, with the static_asserts "
                        "beside it in vk_progcache.cpp; if the cache does write %s as one block, put_bytes(o, &x, sizeof x) it "
                        "there and this check follows" % (operand, operand, ", ".join(sorted(blocks)) or "nothing", operand))
    held = {operand for operand, parenthesised in sizeofs(stamp) if parenthesised}
    for kind, fn in sorted(blocks.items()):
        if kind not in held:
            failures.append("vk_shader.cpp: %s writes %s as it lies in memory and translator_stamp does not hold sizeof(%s): a cache "
                            "made with another layout would be read" % (fn, kind, kind))


def abi_initializer(stamp):
    return between(stamp, "const uint32_t abi[] = {", "};") + "};"


def check_words(abi, failures):
    for macro, number, name in LIBRARIES:
        m = re.search(r"#(?:el)?if\s+defined\(%s\)\s*\n\s*(\d+)u,\s*([^\n]+?)\s*\n" % macro, abi)
        if not m:
            failures.append("vk_shader.cpp: translator_stamp's abi[] has no branch for %s (%s): a cache made with another version of "
                            "it is read, and its layouts may differ" % (name, macro))
        elif int(m.group(1)) != number or m.group(2) != "(uint32_t)" + macro:
            failures.append("vk_shader.cpp: translator_stamp's abi[] words for %s are `%su, %s`: expected `%du, (uint32_t)%s`"
                            % (name, m.group(1), m.group(2), number, macro))


def check_compiled(abi, cxx, failures):
    """The cut abi[] initializer, compiled and run with the C++ library this compiler has"""
    lines = [
        "#include <cstddef>", "#include <cstdint>", "#include <cstdio>", "#include <vector>",
        "namespace Shader { struct Info { char bytes[8]; }; }   // (stand-ins for the types the cut names: only their sizes differ)",
        "struct Program { char member; };",
        "int main() {",
        abi,
        "    unsigned family = 0, version = 0;",
    ]
    for i, (macro, number, _) in enumerate(LIBRARIES):
        lines += ["#%s defined(%s)" % ("if" if i == 0 else "elif", macro),
                  "    family = %d, version = (unsigned)%s;" % (number, macro)]
    lines += [
        "#endif",
        "    const size_t n = sizeof abi / sizeof abi[0];",
        '    std::printf("%u %u %u %u\\n", (unsigned)abi[n - 2], (unsigned)abi[n - 1], family, version);',
        "    return 0;",
        "}", ""]
    with tempfile.TemporaryDirectory(prefix="stamp-abi-") as tmp:
        folder = Path(tmp).resolve()
        (folder / "abi.cpp").write_text("\n".join(lines), encoding="utf-8")
        exe = folder / "abi.exe"
        r = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                            str(folder / "abi.cpp"), "-o", str(exe)], capture_output=True, text=True, cwd=folder)
        if r.returncode:
            failures.append("the abi[] initializer does not compile with %s:\n%s" % (cxx, r.stderr))
            return None
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, check=True).stdout.split()
    word_family, word_version, family, version = (int(w) for w in out)
    if not family or not version:
        failures.append("%s's C++ library is none of the three abi[] knows (no version macro): update this check with the key" % cxx)
    elif (word_family, word_version) != (family, version):
        failures.append("with %s's library (number %d, version %d) abi[]'s last two words are %d and %d: the library's version is not "
                        "in the key, and a cache made with another version of it is read" % (cxx, family, version, word_family, word_version))
    return (word_family, word_version, family, version)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    vk = args.source / "gpu" / "vk"
    shader = (vk / "vk_shader.cpp").read_text(encoding="utf-8")
    cache = (vk / "vk_progcache.cpp").read_text(encoding="utf-8")
    stamp = block(shader, "uint64_t translator_stamp() {")
    abi = abi_initializer(stamp)

    failures = []
    check_sizes(stamp, cache, failures)
    check_words(abi, failures)
    words = check_compiled(abi, args.cxx, failures)
    if failures:
        for text in failures:
            print("FAIL: " + text)
        return 1
    print("PASS: translator_stamp holds only sizes the cache writes as they lie (%s) and the library's version (%s, %d)"
          % (", ".join(sorted(written_as_block(cache))), "number %d" % words[0], words[1]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
