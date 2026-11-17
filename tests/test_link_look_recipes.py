"""Compile and run the recipe table of Link's colours (gpu/vk/link_look_recipes.h: the builder's look/recipes.txt as the renderer reads it; no game, no GPU),
and check that the renderer still reads it and that the page's API is the one the contract says."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    api = (ROOT / "gpu/vk/link_look.h").read_text(encoding="utf-8")
    for needle in ("constexpr int kGameColour = -1;", "int tunic();", "void set_tunic(int rgb);", "bool available();", "uint32_t generation();"):
        if needle not in api:
            raise SystemExit("link_look.h no longer has: " + needle)
    recipes = (ROOT / "gpu/vk/link_look_recipes.h").read_text(encoding="utf-8")
    for needle in ('"# longshot link look recipes 1"', "Table parse_recipes(std::string_view text)", "kTunicTones"):
        if needle not in recipes:
            raise SystemExit("link_look_recipes.h no longer has: " + needle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="link-look-recipes-") as tmp:
        exe = Path(tmp) / "link-look-recipes"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_link_look_recipes.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
