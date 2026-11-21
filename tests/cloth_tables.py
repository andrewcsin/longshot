"""(the cloth tests' helper) The tables nx2/cloth_gen.py makes from the game's image, made into a test's folder: no test
carries anything made from the game. A test copies host/ into its folder (or adds -I <folder>) and calls make(folder):
the files land in <folder>/cloth, as a build puts them in <gen>/cloth.

The image: LONGSHOT_CLOTH_IMAGE, else the lift's <work>/sa/image/image.bin (OOT_WORK, else work/ in this tree). Without
one (or without capstone) the files say "not made" (CLOTH_GEN_LASTREC / CLOTH_GEN_PM 0), as in a build without a game:
the tests that need the tables print SKIP and the reason.
"""
import os
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def supports_x86_64_v2(cxx, tmp):
    """Probe CPUID in a baseline executable; a compiler accepting -march does not imply CPU support."""
    source = Path(tmp) / "cloth_cpu.cpp"
    exe = Path(tmp) / ("cloth_cpu.exe" if os.name == "nt" else "cloth_cpu")
    source.write_text('''#include <cpuid.h>
int main() {
    unsigned a, b, c, d;
    const unsigned need = (1u<<0)|(1u<<9)|(1u<<13)|(1u<<19)|(1u<<20)|(1u<<23);
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & need) != need) return 1;
    if (!__get_cpuid(0x80000001u, &a, &b, &c, &d) || !(c & 1)) return 1;
    return 0;
}
''', encoding="utf-8")
    built = subprocess.run(cxx + ["-march=x86-64", str(source), "-o", str(exe)], capture_output=True)
    return built.returncode == 0 and subprocess.run([str(exe)], capture_output=True).returncode == 0


def image_path():
    p = os.environ.get("LONGSHOT_CLOTH_IMAGE")
    if p:
        return p
    work = os.environ.get("OOT_WORK") or str(ROOT / "work")
    return os.path.join(work, "sa", "image", "image.bin")


def image_words(addr, n):
    """n little-endian u32 of the game's image at the guest address addr (the image is loaded at 0x80000000), or None: a
    test that needs one of the image's constants reads it here when it runs, as the hooks read it from guest memory"""
    p = image_path()
    if not os.path.exists(p):
        return None
    with open(p, "rb") as f:
        f.seek(addr - 0x80000000)
        b = f.read(4 * n)
    return list(struct.unpack("<%dI" % n, b)) if len(b) == 4 * n else None


def make(folder):
    """(made, why): made when both the last records' and Prepare Matrices' tables were made (and are the proven ones)"""
    out = str(Path(folder) / "cloth")
    p = image_path()
    try:
        sys.path.insert(0, str(ROOT / "nx2"))
        import cloth_gen
    except ImportError as e:   # (capstone)
        why = "nx2/cloth_gen.py cannot run here (%s)" % e
        os.makedirs(out, exist_ok=True)
        for f, text in (("cloth_gen.h", '#define CLOTH_GEN_LASTREC 0\n#define CLOTH_GEN_PM 0\n#define CLOTH_GEN_WHY "%s"\n' % why),
                        ("cloth_lastrec_tables.h", ""), ("cloth_lastrec_code.inc", ""), ("cloth_pm_tables.h", "")):
            Path(out, f).write_text(text, encoding="utf-8")
        return False, why
    if not os.path.exists(p):
        why = "no game image at %s (set LONGSHOT_CLOTH_IMAGE, or OOT_WORK to a work folder a lift wrote)" % p
        cloth_gen.write_files(out, "none", None, None, [why])
        return False, why
    lr, pm, why = cloth_gen.make(cloth_gen.load_image(p), str(ROOT / "host"), out, os.path.basename(p), do_prove=False,
                                 say=lambda s: None)
    return lr and pm, "; ".join(why)
