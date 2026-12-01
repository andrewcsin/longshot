"""scripts/helpers.py extract's tar filter (inside_filter, what Python before 3.12 uses): a relative link is resolved
from its own folder, so llvm-mingw's `<arch>/include -> ../generic-w64-mingw32/include` unpacks (Python 3.10's backported
"data" filter refused it: the pull requests' builders' first CI run), and nothing lands or links outside the folder.

    python -I -B tests/test_helpers_extract.py
"""
import io
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.append(str(ROOT / "scripts"))
import helpers  # noqa: E402


def tar(path, members):
    with tarfile.open(path, "w") as t:
        for name, link in members:
            info = tarfile.TarInfo(name)
            if link is None:
                info.size = 1
                t.addfile(info, io.BytesIO(b"x"))
            else:
                info.type, info.linkname = tarfile.SYMTYPE, link
                t.addfile(info)


class InsideFilter(unittest.TestCase):
    def unpack(self, members):
        with tempfile.TemporaryDirectory() as d:
            tar(Path(d, "a.tar"), members)
            out = Path(d, "out")
            with tarfile.open(Path(d, "a.tar")) as t:
                t.extractall(out, filter=helpers.inside_filter)
            return sorted(str(p.relative_to(out)) for p in out.rglob("*"))

    def test_a_relative_link_in_a_subfolder_is_kept(self):
        got = self.unpack([("m/generic/include/h.h", None), ("m/arch/include", "../generic/include")])
        self.assertIn("m/arch/include", got)

    def test_nothing_outside(self):
        for members in ([("m/a", "../../x")], [("m/a", "/etc/passwd")], [("../x", None)], [("/abs", None)]):
            with self.subTest(members=members), self.assertRaises(tarfile.FilterError):
                self.unpack(members)

    def test_extract_unpacks_it(self):
        with tempfile.TemporaryDirectory() as d:
            tar(Path(d, "a.tar"), [("m/generic/include/h.h", None), ("m/arch/include", "../generic/include")])
            helpers.extract(str(Path(d, "a.tar")), str(Path(d, "out")))
            self.assertEqual(Path(d, "out/m/arch/include/h.h").read_bytes(), b"x")


if __name__ == "__main__":
    unittest.main()
