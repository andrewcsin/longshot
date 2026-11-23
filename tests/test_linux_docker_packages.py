"""scripts/linux/Dockerfile is the Linux build environment for any distribution: what the build tools are made in
(scripts/linux/deps.sh tools, their sysroot among them) and what CI builds the Linux longshot-builder in
(.forgejo/workflows/build-linux.yml). Reads both files; nothing is built.

The two are kept by hand. The base system is the same, or a newer one puts a newer glibc in the sysroot and the game a
player builds no longer runs on the systems the release is for. Every package the workflow installs is in the image, or
CI's build fails in the container. The image has more (deps.sh's own builds), and the toolchain PPA's GCC 13: deps.sh
copies the newest GCC's runtime into the sysroot, and the game needs libstdc++ 13 (C++20 <format>).

    python -I -B tests/test_linux_docker_packages.py
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOCKERFILE = ROOT / "scripts/linux/Dockerfile"
WORKFLOW = ROOT / ".forgejo/workflows/build-linux.yml"


def installs(text):
    """Every package an apt-get install names, with the commands' line continuations joined."""
    text = re.sub(r"\\\n", " ", text)
    packages = set()
    for args in re.findall(r"apt-get install([^&;\n]*)", text):
        packages.update(a for a in args.split() if not a.startswith("-"))
    return packages


def ppas(text):
    """Repository operands, not add-apt-repository's -y/--no-update flags."""
    text = re.sub(r"\\\n", " ", text)
    return set(re.findall(r"add-apt-repository\s+(?:-\S+\s+)*(\S+)", text))


class LinuxDockerPackages(unittest.TestCase):
    def setUp(self):
        self.docker = DOCKERFILE.read_text(encoding="utf-8")
        self.workflow = WORKFLOW.read_text(encoding="utf-8")

    def test_base_image(self):
        ci = re.search(r"^\s*container:\s*(\S+)", self.workflow, re.M)
        base = re.search(r"^FROM\s+(\S+)", self.docker, re.M)
        self.assertIsNotNone(ci, "the workflow's container")
        self.assertIsNotNone(base, "the Dockerfile's FROM")
        self.assertEqual(base.group(1), ci.group(1))

    def test_packages(self):
        ci, docker = installs(self.workflow), installs(self.docker)
        self.assertIn("build-essential", ci, "the workflow's package list was not found")
        self.assertEqual(sorted(ci - docker), [], "in the workflow, not in the Dockerfile")
        self.assertLessEqual({"g++-13", "libstdc++-13-dev"}, docker, "the Dockerfile has no GCC 13 for the sysroot")

    def test_ppa_options(self):
        ppa = "ppa:example/testing"
        for flags in ("", "-y ", "--no-update ", "-y --no-update ", "--no-update -y "):
            with self.subTest(flags=flags):
                self.assertEqual(ppas("timeout 180s add-apt-repository " + flags + ppa + " && apt-get update"), {ppa})
        self.assertEqual(ppas("add-apt-repository -y \\\n --no-update " + ppa), {ppa})
        self.assertEqual(ppas("apt-get update"), set())

    def test_ppas(self):
        self.assertEqual(ppas(self.docker), {"ppa:ubuntu-toolchain-r/test"}, "the Dockerfile's toolchain PPA (GCC 13)")
        self.assertLessEqual(ppas(self.workflow), ppas(self.docker))

if __name__ == "__main__":
    unittest.main()
