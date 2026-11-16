"""Retention values must not turn an invalid NaN into immediate cache eviction.

    python -I -B tests/test_object_store_retention_values.py
"""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import object_store  # noqa: E402


class RetentionValues(unittest.TestCase):
    def check_retention(self, days="14", gb="8", *, age_days=2, removed=False):
        with tempfile.TemporaryDirectory(prefix="object-store-retention-") as top:
            obj = Path(top) / ("a" * 16) / ("b" * 40 + ".o")
            obj.parent.mkdir()
            payload = b"authored cache object; no compiler or game input"
            obj.write_bytes(payload)
            now = 2000000000
            used = now - age_days * 86400
            os.utime(obj, (used, used))
            with mock.patch.dict(os.environ, {"LONGSHOT_OBJ_STORE_DAYS": days,
                                               "LONGSHOT_OBJ_STORE_GB": gb}):
                result = object_store.prune(top, now=now)
            self.assertEqual(result, (1, len(payload)) if removed else (0, 0))
            self.assertEqual(obj.exists(), not removed)
            if not removed:
                self.assertEqual(obj.read_bytes(), payload)

    def test_nan_days_uses_default_instead_of_evicting_two_day_object(self):
        self.check_retention(days="NaN")

    def test_nan_gb_uses_default_instead_of_evicting_two_day_object(self):
        for value in ("NaN", "nan", "+NaN", "-NaN", "  NaN  "):
            with self.subTest(value=value):
                self.check_retention(gb=value)

    def test_nan_days_still_expires_objects_after_default_retention(self):
        self.check_retention(days="nan", age_days=15, removed=True)

    def test_finite_retention_values_keep_their_existing_meaning(self):
        for field in ("days", "gb"):
            for value, removed in (("0", True), ("-1", True), ("1", field == "days"),
                                   ("3.5", False), ("not-a-number", False), ("", False)):
                with self.subTest(field=field, value=value):
                    self.check_retention(days=value if field == "days" else "14",
                                         gb=value if field == "gb" else "8", removed=removed)

    def test_positive_infinity_keeps_its_existing_unlimited_meaning(self):
        self.check_retention(days="inf", age_days=100)
        self.check_retention(gb="+Infinity")

    def test_negative_infinity_still_clamps_to_zero(self):
        self.check_retention(days="-inf", removed=True)
        self.check_retention(gb="-inf", removed=True)


if __name__ == "__main__":
    unittest.main()
