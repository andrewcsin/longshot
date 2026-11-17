"""Keep fictional PR-description test data separate from checked project documentation."""
import importlib.util
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("checked_docs", Path(__file__).with_name("test_docs.py"))
docs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(docs)


class DocumentationScope(unittest.TestCase):
    def test_only_dedicated_fixture_and_vendor_directories_are_excluded(self):
        names = ["docs/control.md", "tests/guide.md", "tests/pr_description/good.md",
                 "tests/pr_description_extra/guide.md", "third_party/library/README.md"]
        result = SimpleNamespace(stdout=("\0".join(names) + "\0").encode())
        with mock.patch.object(docs.subprocess, "run", return_value=result):
            self.assertEqual(docs.tracked_markdown(), [docs.ROOT / names[i] for i in (0, 1, 3)])

    def test_real_documentation_keeps_missing_link_and_command_checks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            guide = root / "guide.md"
            guide.write_text("[Missing](missing.md)\npython -I scripts/missing.py\n", encoding="utf-8")
            with mock.patch.object(docs, "ROOT", root):
                self.assertEqual(len(docs.check_links([guide])), 1)
                self.assertEqual(len(docs.check_commands([guide])), 1)

    def test_website_pages_link_by_site_route_and_keep_relative_link_checks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            page = root / "website" / "src" / "content" / "docs" / "help.md"
            page.parent.mkdir(parents=True)
            page.write_text("[Install](/install/) [Search](/progress/#search?q=x) [Missing](missing.md)\n",
                            encoding="utf-8")
            guide = root / "guide.md"
            guide.write_text("[Install](/install/)\n", encoding="utf-8")
            with mock.patch.object(docs, "ROOT", root):
                self.assertEqual([problem.split(": ", 1)[1] for problem in docs.check_links([page])],
                                 ["link does not resolve: missing.md"])
                self.assertEqual(len(docs.check_links([guide])), 1)

    def test_links_with_a_scheme_are_not_repository_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            guide = root / "guide.md"
            guide.write_text("![shot](attach:main.png) ![any](attach:<file>) [mail](mailto:a@example.org) "
                             "[site](https://example.org/x.md) [Missing](missing.md)\n", encoding="utf-8")
            with mock.patch.object(docs, "ROOT", root):
                self.assertEqual([problem.split(": ", 1)[1] for problem in docs.check_links([guide])],
                                 ["link does not resolve: missing.md"])

    def test_commands_in_another_repository_are_not_checked_here(self):
        # AGENTS.md sends contributors to a Tooling clone beside this checkout ("python -I ../Tooling/scripts/forge.py").
        # That script is not in this repository, and whether the clone sits beside a given checkout says nothing about
        # the documentation: the check must give the same answer in a clean clone and in a work area that has one.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "checkout"
            root.mkdir()
            guide = root / "guide.md"
            guide.write_text("python -I ../Tooling/scripts/forge.py login\n"
                             "python -I scripts/missing.py\npython -I ../scripts/also_missing.py\n", encoding="utf-8")
            (root / "scripts").mkdir()
            (root / "scripts" / "present.py").write_text("", encoding="utf-8")
            inside = root / "inside.md"
            inside.write_text("python -I scripts/present.py\npython -I scripts/../scripts/present.py\n", encoding="utf-8")
            with mock.patch.object(docs, "ROOT", root):
                self.assertEqual([problem.split(": ", 1)[1] for problem in docs.check_commands([guide])],
                                 ["command names a missing file: scripts/missing.py"])
                self.assertEqual(docs.check_commands([inside]), [])

    def test_a_link_written_inside_a_code_span_is_not_a_link(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            guide = root / "guide.md"
            guide.write_text("paste the address as `![caption](url)` and ``[a `tick`](x.md)``, [Missing](missing.md)\n"
                             "[`code` in the text](also-missing.md) and `[two](a.md)` `[spans](b.md)`\n",
                             encoding="utf-8")
            with mock.patch.object(docs, "ROOT", root):
                self.assertEqual([problem.split(": ", 1)[1] for problem in docs.check_links([guide])],
                                 ["link does not resolve: missing.md", "link does not resolve: also-missing.md"])


if __name__ == "__main__":
    unittest.main()
