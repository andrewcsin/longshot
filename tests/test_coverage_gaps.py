"""scripts/coverage_gaps.py over a made-up checkout: a switch or a source file a test names (by path, by file name, by the
module it imports; a test in a feature's own tests/ folder too) is named, one no test names is a gap, vendored code and
generated SPIR-V headers are left out, and a feature folder's own tests/ is counted.

    python -I -B -m pytest tests/test_coverage_gaps.py
"""
import importlib.util
import json
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("coverage_gaps", ROOT / "scripts" / "coverage_gaps.py")
gaps = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gaps)

TREE = {
    "gpu/vk/switches.def": 'SW(RX_VK_NAMED, player, bool, "off", "a")\nSW(RX_VK_ALONE, attempt, bool, "off", "b")\n'
                           'GONE(RX_VK_OLD, "2026-01-01", "c")\n',
    "gpu/vk/vk_named.cpp": "int a;\n" * 400,
    "gpu/vk/vk_by_name.h": "int b;\n" * 3,
    "gpu/vk/vk_alone.cpp": "int c;\n" * 50,
    "gpu/vk/blit_frag_spv.h": "0x07230203\n",            # (generated: not a source)
    "gpu/vk/eden/shader.h": "int v;\n",                   # (vendored)
    "gpu/vk/menu/rows.cpp": "int r;\n" * 20,              # (a feature folder, with its own tests/)
    "gpu/vk/menu/tests/test_rows.py": "import pytest\n# rows.cpp, RX_VK_NAMED\n",
    "gpu/vk/upscale/up.cpp": "int u;\n",                  # (a feature folder without one)
    "host/hos_alone.c": "int h;\n",
    "nx2/imported.py": "X = 1\n",
    "nx2/test_nx2_side.py": "import imported\n",
    "tests/test_x.py": 'SRC = ROOT / "gpu/vk/vk_named.cpp"\nH = "vk_by_name.h"\n',
}


@pytest.fixture
def tree(tmp_path):
    for rel, text in TREE.items():
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / rel).write_text(text, encoding="utf-8")
    return tmp_path


def test_report(tree, tmp_path):
    out = tmp_path / "gaps.json"
    assert gaps.main(["--root", str(tree), "--json", str(out), "--all"]) == 0
    r = json.loads(out.read_text(encoding="utf-8"))
    files = {f["path"]: f for f in r["files"]}
    assert set(files) == {"gpu/vk/vk_named.cpp", "gpu/vk/vk_by_name.h", "gpu/vk/vk_alone.cpp", "gpu/vk/menu/rows.cpp",
                          "gpu/vk/upscale/up.cpp", "host/hos_alone.c", "nx2/imported.py"}
    assert files["gpu/vk/vk_named.cpp"]["named"] == "path"
    assert files["gpu/vk/vk_by_name.h"]["named"] == "name"
    assert files["nx2/imported.py"]["named"] == "import"
    assert files["gpu/vk/menu/rows.cpp"]["named"] == "name"    # (by its own tests/)
    assert not files["gpu/vk/vk_alone.cpp"]["named"] and not files["host/hos_alone.c"]["named"]
    sw = {s["name"]: s["named"] for s in r["switches"]}
    assert sw == {"RX_VK_NAMED": True, "RX_VK_ALONE": False}   # (a GONE row is no switch)
    folders = {f["folder"]: f for f in r["folders"]}
    assert folders["gpu/vk/menu"]["own_tests"] == 1 and folders["gpu/vk/upscale"]["own_tests"] == 0
    assert folders["gpu/vk"]["files"] == 3 and folders["gpu/vk"]["named_files"] == 2
    assert folders["gpu/vk"]["lines"] == 453 and folders["gpu/vk"]["named_lines"] == 403


def test_printed(tree, capsys):
    gaps.main(["--root", str(tree), "--all"])
    out = capsys.readouterr().out
    assert "1 of 2 named by a test" in out
    assert "RX_VK_ALONE" in out and "RX_VK_NAMED" not in out.split("no test names")[1].split("==")[0]
    assert "gpu/vk/vk_alone.cpp" in out and "host/hos_alone.c" in out
    assert "large files only one test names: 1 files" in out and "gpu/vk/vk_named.cpp" in out


def test_this_checkout():
    """The real tree: every switch row is read, and the report runs over it"""
    r = gaps.report(str(ROOT))
    rows = sum(1 for line in (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8").splitlines()
               if line.startswith("SW("))
    assert len(r["switches"]) == rows > 0
    assert r["files"] and all(not f["path"].endswith("_spv.h") for f in r["files"])
