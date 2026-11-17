"""The optional server fails once, helpfully, without site packages; its core stays stdlib-only."""
import ast
import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("run_all", ROOT / "tests" / "run_all.py")
run_all = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_all)


class OptionalMcp(unittest.TestCase):
    def test_missing_sdk_has_one_install_line_and_no_protocol(self):
        result = subprocess.run([sys.executable, "-I", "-S", str(ROOT / "scripts" / "longshot_mcp.py")],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertEqual(result.stderr.splitlines(), ["Install: python -m pip install -r scripts/mcp_requirements.txt"])

    def test_protocol_tests_skip_cleanly_when_the_sdk_is_absent(self):
        # sys.modules[name] = None makes the import fail whether or not the SDK is installed on the PC running this.
        code = "import runpy, sys\nsys.modules['fastmcp'] = None\nrunpy.run_path(sys.argv[1], run_name='__main__')\n"
        path = ROOT / "tests" / "test_mcp_server.py"
        result = subprocess.run([sys.executable, "-I", "-B", "-c", code, str(path)],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(result.stdout.startswith("SKIP: "), result.stdout)
        self.assertIn("scripts/mcp_requirements.txt", result.stdout)
        # run_all.py --strict fails a check whose declared module is missing (CircleCI runs it that way, without the
        # SDK), so the skip is the test's own, as test_bake_ds.py's.
        self.assertEqual(run_all.read_declarations(str(path), "tests/test_mcp_server.py", {})["modules"], [])

    def test_session_and_general_checks_do_not_import_sdk(self):
        for path in ("scripts/longshot_ctl.py", "tests/test_longshot_ctl.py", "tests/test_docs.py"):
            tree = ast.parse((ROOT / path).read_text(encoding="utf-8"))
            imports = [n.module for n in ast.walk(tree) if isinstance(n, ast.ImportFrom)]
            imports += [a.name for n in ast.walk(tree) if isinstance(n, ast.Import) for a in n.names]
            self.assertFalse(any(name and name.split(".")[0] in ("fastmcp", "mcp", "pydantic") for name in imports), path)
        self.assertEqual((ROOT / "scripts" / "mcp_requirements.txt").read_text().splitlines()[-1], "fastmcp==4.1.3")
        self.assertNotIn("fastmcp", (ROOT / "requirements.txt").read_text().lower())

    def test_forgejo_ci_installs_optional_sdk_before_source_checks(self):
        workflow = (ROOT / ".forgejo" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        source_job = workflow.split("\n  python:\n", 1)[1].split("\n  spirv-fixtures:\n", 1)[0]
        install = "python -m pip install --disable-pip-version-check -r scripts/mcp_requirements.txt"
        self.assertEqual(source_job.count(install), 1)
        step = source_job.split("- name: Python package for MCP protocol tests", 1)[1].split("\n      - ", 1)[0]
        self.assertNotIn("if:", step)
        self.assertLess(source_job.index(install), source_job.index("name: Every test"))
        self.assertIn("matrix:", source_job)
        self.assertIn("runs-on: ${{ matrix.os }}", source_job)
        self.assertFalse((ROOT / ".github" / "workflows" / "source-regressions.yml").exists())


if __name__ == "__main__":
    unittest.main()
