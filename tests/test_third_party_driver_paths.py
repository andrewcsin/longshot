"""Game-free driver-stamp regression; compiler replies are fixtures, not real Clang runs.

python -I -B tests/test_third_party_driver_paths.py
"""
import importlib.util
import os
from pathlib import Path
import subprocess
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("third_party_driver_paths", ROOT / "nx2" / "third_party_objects.py")
assert spec is not None and spec.loader is not None
tpo = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tpo)


class DriverPaths(unittest.TestCase):
    def driver(self, root, options='"-target-cpu" "x86-64-v3"', lang="c"):
        # A synthetic clang -### cc1 reply: all arguments quoted, as Clang prints them.
        line = ('"%s/bin/clang" "-cc1" "-triple" "x86_64-w64-windows-gnu" %s '
                '"-resource-dir" "%s/lib/clang/23" "-internal-isystem" "%s/include" '
                '"-fdebug-compilation-dir=%s/work" "-o" "%s"\n') % (root, options, root, root, root, os.devnull)
        reply = subprocess.CompletedProcess([], 0, "", "clang version fixture\n " + line)
        with mock.patch.object(tpo.subprocess, "run", return_value=reply):
            return tpo._driver("clang", [], lang)

    def test_quoted_install_paths_do_not_change_driver_stamp(self):
        self.assertEqual(self.driver("C:/Tools"), self.driver("C:/Program Files/Longshot Build Tools"))

    def test_linux_unicode_and_windows_backslash_paths(self):
        expected = self.driver("C:/Tools")
        for root in ("/opt/Longshot Build Tools", "/home/Zoë/Jeux Longshot Outils",
                     r"C:\Program Files\Longshot Build Tools", r"C:\\Program Files\\Longshot Build Tools"):
            with self.subTest(root=root):
                self.assertEqual(expected, self.driver(root))

    def test_no_space_driver_bytes_are_unchanged(self):
        self.assertEqual(self.driver("C:/Tools"),
                         b"-cc1 -triple x86_64-w64-windows-gnu -target-cpu x86-64-v3 "
                         b"-resource-dir -internal-isystem -o")

    def test_cpu_target_features_and_other_defaults_stay_distinct(self):
        for options in ('"-target-cpu" "x86-64-v2"', '"-target-feature" "+avx2"',
                        '"-triple" "aarch64-w64-windows-gnu"', '"-pic-level" "2"'):
            with self.subTest(options=options):
                self.assertNotEqual(self.driver("C:/Tools"), self.driver("C:/Tools", options))
                self.assertEqual(self.driver("C:/Tools", options),
                                 self.driver("C:/Program Files/Longshot Build Tools", options))

    def test_quoted_nonpath_values_are_not_discarded_or_split(self):
        value = '"-D" "LABEL=Longshot   Build Tools"'
        self.assertIn(b"LABEL=Longshot   Build Tools", self.driver("C:/Tools", value))
        self.assertNotEqual(self.driver("C:/Tools", value), self.driver("C:/Tools", '"-D" "LABEL=Other"'))

    def test_escaped_quote_in_path_does_not_leak_words(self):
        self.assertEqual(self.driver("C:/Tools"), self.driver(r'C:/Program \"Files\"/Longshot Build Tools'))

    def test_missing_cc1_or_failed_compiler_still_has_no_driver_stamp(self):
        for reply in (subprocess.CompletedProcess([], 1, "", '"clang" "-cc1"'),
                      subprocess.CompletedProcess([], 0, "", "clang version fixture\n")):
            with self.subTest(reply=reply), mock.patch.object(tpo.subprocess, "run", return_value=reply):
                self.assertIsNone(tpo._driver("clang", [], "c"))


if __name__ == "__main__":
    unittest.main()
