"""The root justfile is an index of commands the guides already give, and these checks hold it to them.

justfile is a convenience: every recipe is one line that calls a script or a program CONTRIBUTING.md or
docs/development.md already documents, so a contributor without just types the same command, and a guide that went
stale shows up here instead of hiding behind an alias. just is not on every machine (a Windows tester, a Test Farm
agent, a CI image), so the checks that read its manifest skip where it is absent; the plain commands stay the
documented form either way.

    python -I -B tests/test_justfile.py

The input is just 1.59.0's manifest (`just --dump --dump-format json`): `recipes` is keyed by name, and a body is a
list of lines, each a list of fragments, a literal string or ["variable", <name>]. What is checked:
- docs/justfile.md's one ```just block is the root justfile, byte for byte, and parses to the same recipes;
- the recipe set is the 29 expected ones, each one quiet line with one description, no dependencies, no attributes and
  no shebang, and no conditional fragment: no logic in the justfile;
- no shell is pinned, and the one variable is the interpreter override the guides already allow;
- each recipe's command, with {{ py }} read as python or python3 and its parameters as arguments, appears on a line of
CONTRIBUTING.md or docs/development.md.
"""
import difflib
import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
JUSTFILE = ROOT / "justfile"
DOC = ROOT / "docs" / "justfile.md"
GUIDES = ("CONTRIBUTING.md", "docs/development.md")
FENCE = "```"

# (the recipe list is a map of the repository: a new one is a command the guides gained, and it is added here with it)
EXPECTED_RECIPES = frozenset((
    "actionlint", "build", "build-dev", "build-fast", "chat", "check", "check-dump", "checks", "checks-part",
    "checks-strict", "checks-times", "ctl", "default", "deps", "fork", "guide-screenshots", "linux-appimage", "linux-deps",
    "linux-docker", "lint", "login", "packs", "pr", "pr-description", "run", "test", "test-requests", "third-party",
    "windows-files",
))

# (the guides give the interpreter both ways: "python -I ..." in most places, "python3 -I ..." in the CI steps)
PYTHON = r"(?:python|python3(?:\.\d+)?)"

# (a guide's optional arguments: "[--strict] [--shard K/N]" documents the command with and without each)
OPTIONAL = re.compile(r"\[[^\[\]]*\]")

NO_JUST = "just is not installed: the justfile is a convenience and every command in it stays in the guides"

_MANIFESTS = {}


def run(argv):
    """A finished command's output, with a failure to start it or a hang reported as a check failure."""
    try:
        return subprocess.run(argv, capture_output=True, encoding="utf-8", errors="replace", timeout=300)
    except subprocess.TimeoutExpired:
        raise AssertionError("%s did not finish in 300 s" % " ".join(argv))
    except OSError as e:
        raise AssertionError("%s could not run: %s" % (" ".join(argv), e))


def just_version(just):
    """just's version line, for a message about what this just cannot do"""
    done = run([just, "--version"])
    return (done.stdout.strip().splitlines() or ["an unnamed just"])[0] if not done.returncode else "an unnamed just"


def manifest_of(just, path=JUSTFILE):
    """The JSON manifest of one justfile, once per path: the recipes, their bodies and their parameters.

    Skips where this just cannot dump a manifest at all (a version from before --dump-format json); a justfile just
    cannot read is a failure, not a skip, so a syntax error is never hidden.
    """
    if str(path) in _MANIFESTS:
        return _MANIFESTS[str(path)]
    done = run([just, "--justfile", str(path), "--dump", "--dump-format", "json"])
    if done.returncode:
        said = (done.stderr or done.stdout).strip().splitlines()
        errors = [line.strip() for line in said if line.strip().startswith("error:")]
        why = (errors[0] if errors else (said[-1].strip() if said else "no output"))[:300]
        if "dump-format" in done.stderr:
            raise unittest.SkipTest("%s cannot dump a manifest as JSON (--dump-format json): these checks need just "
                                    "1.59.0" % just_version(just))
        raise AssertionError("just could not read %s: %s" % (path, why))
    try:
        manifest = json.loads(done.stdout)
    except ValueError as e:
        raise AssertionError("just --dump --dump-format json on %s is not JSON (%s): %s"
                             % (path, e, done.stdout.strip()[:400]))
    if not isinstance(manifest, dict) or not isinstance(manifest.get("recipes"), dict):
        raise AssertionError("just's manifest of %s has no recipes table (keys: %s)"
                             % (path, sorted(manifest)[:8] if isinstance(manifest, dict) else type(manifest).__name__))
    _MANIFESTS[str(path)] = manifest
    return manifest


def justfile_bytes():
    if not JUSTFILE.is_file():
        raise AssertionError("the root justfile is missing: the recipes have nowhere to live")
    return JUSTFILE.read_bytes()


def justfile_text():
    return justfile_bytes().replace(b"\r\n", b"\n").decode("utf-8")


def just_blocks(page):
    """Every fenced just block on a page, in order, without the fences"""
    return re.findall(r"^" + FENCE + r"just[ \t]*\n(.*?)^" + FENCE + r"[ \t]*$", page, re.S | re.M)


def guide_lines():
    """Each line of the two guides a recipe's command may appear on, with where it is"""
    lines = []
    for rel in GUIDES:
        path = ROOT / rel
        if not path.is_file():
            raise AssertionError("%s keeps the plain commands a recipe repeats, and it is missing" % rel)
        lines.extend((rel, number, line)
                     for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1))
    return lines


def variable(fragment):
    """(kind, name) of a {{ variable }} fragment, and None for a literal string.

    just wraps a variable in a list of one fragment, so ["variable", "py"] arrives as [["variable", "py"]].
    """
    if isinstance(fragment, str):
        return None
    inner = fragment[0] if isinstance(fragment[0], list) else fragment
    return inner[0], inner[1]


BUILD_ARGS = [["call", "prepend", '"', ["call", "append", '"', ["variable", "args"]]]]


def guide_forms(line):
    """The command forms a guide line documents: itself, and each of its optional [arguments] kept or left out.

    A guide writes one command with optional arguments as python ... [--strict] [--shard K/N] [--write-times], which
    documents every one of those commands. Each bracket group is kept or dropped in turn, so a recipe for the command
    with one optional flag meets the line that documents it; every flag a recipe holds still has to be on the line,
    character for character, and so does the script it runs.
    """
    groups = OPTIONAL.findall(line)
    if not groups:
        yield line
        return
    if len(groups) > 8:   # (a line this bracketed is a link-dense paragraph, not a command: give it as it is)
        yield line
        return
    forms, last = [""], 0
    for match in OPTIONAL.finditer(line):
        fixed, inner = line[last:match.start()], match.group()[1:-1]
        forms = [f + fixed + inner for f in forms] + [f + fixed for f in forms]
        last = match.end()
    for form in (f + line[last:] for f in forms):
        yield re.sub(r"  +", " ", form)


def command(recipe):
    """(a recipe's command as a regular expression over a guide line, the same as text to print).

    {{ py }} is python or python3, which the guides both use. A variadic parameter (*args) is whatever follows the
    command, or nothing, since a guide may stop at the command; a required one is a single argument. Every other word
    of the line is the recipe's own text and must appear as it is, so the flags and the script a recipe gained or lost
    are what the check holds, not the recipe's name. The boundaries keep a command from being found inside a longer
    word: requirements.txt is not requirements.txt.bak, and a word is not the start of a longer one.
    """
    params = {p["name"]: p for p in recipe["parameters"]}
    pattern, shown = [], []
    for fragment in recipe["body"][0]:
        if isinstance(fragment, str):
            pattern.append(re.escape(fragment).replace("\\ ", " "))
            shown.append(fragment)
            continue
        if fragment == BUILD_ARGS and recipe["name"] == "build":
            pattern.append(".*")
            shown.append("<individually quoted args>")
            continue
        kind, name = variable(fragment)
        if kind != "variable" or (name not in params and name != "py"):
            raise AssertionError("%s: a body holds only text and {{ variables }}, and %r is neither"
                                 % (recipe["name"], fragment))
        if name == "py":
            pattern.append(PYTHON)
            shown.append("<python>")
        elif params[name]["kind"] == "star":
            pattern.append(".*")
            shown.append("[%s]" % name)
        else:
            pattern.append(r"\S+")
            shown.append("<%s>" % name)
    text = "".join(pattern)
    # (a guide may give the command with no arguments at all: then nothing follows its last word)
    text = re.sub(r" \.\*$", "(?: .*)?", text)
    return r"(?<![\w./])" + text + r"(?![\w/.-])", "".join(shown)


class DocumentedCopy(unittest.TestCase):
    """docs/justfile.md holds the file itself: the copy in the doc is the copy that was tested."""

    def setUp(self):
        if not DOC.is_file():
            self.fail("docs/justfile.md is the page that holds the justfile's copy, and it is missing")
        self.page = DOC.read_text(encoding="utf-8")
        self.blocks = just_blocks(self.page)

    def test_page_holds_one_just_block(self):
        self.assertEqual(len(self.blocks), 1,
                         "docs/justfile.md must hold exactly one %sjust block (it has %d): a second copy is a second "
                         "place to keep true" % (FENCE, len(self.blocks)))

    def test_block_is_the_root_justfile(self):
        text = justfile_text()
        if self.blocks[0] != text:
            diff = difflib.unified_diff(text.splitlines(True), self.blocks[0].splitlines(True),
                                        "justfile", "docs/justfile.md", n=2, lineterm="")
            self.fail("docs/justfile.md's just block is not the root justfile (just --fmt rewrites {{py}} to "
                      "{{ py }} in both, or one of them was edited alone):\n" + "".join(diff)[:4000])

    def test_both_copies_are_lf(self):
        # (the comparison above reads text, where a CRLF save and an LF one look the same: .gitattributes says LF)
        self.assertNotIn(b"\r", justfile_bytes(), "justfile: .gitattributes stores it with LF")
        self.assertNotIn(b"\r", DOC.read_bytes(), "docs/justfile.md: .gitattributes stores it with LF")

    def test_justfile_ends_with_one_newline(self):
        raw = justfile_bytes()
        self.assertTrue(raw.strip(), "the root justfile is empty")
        self.assertTrue(raw.endswith(b"\n"), "justfile: no newline at the end (just --fmt writes one)")
        self.assertFalse(raw.endswith(b"\n\n"), "justfile: a blank line at the end")


@unittest.skipUnless(shutil.which("just"), NO_JUST)
class Manifest(unittest.TestCase):
    """The manifest: which recipes there are, what each one is, and which file it came from."""

    @classmethod
    def setUpClass(cls):
        cls.just = shutil.which("just")
        if not cls.just:
            raise unittest.SkipTest(NO_JUST)
        cls.manifest = manifest_of(cls.just)
        cls.recipes = cls.manifest["recipes"]

    def test_manifest_comes_from_the_root_justfile(self):
        self.assertEqual(Path(self.manifest.get("source") or "").resolve(), JUSTFILE.resolve(),
                         "just read another justfile than the root one")
        self.assertEqual(self.manifest.get("warnings"), [], "just warned about the justfile: see just --list")

    def test_recipe_set_is_the_expected_29(self):
        self.assertEqual(len(self.recipes), 29, "the justfile has %d recipes: %s"
                         % (len(self.recipes), ", ".join(sorted(self.recipes))))
        extra, gone = sorted(set(self.recipes) - EXPECTED_RECIPES), sorted(EXPECTED_RECIPES - set(self.recipes))
        self.assertFalse(extra, "recipes these checks do not expect yet (add each with the command it repeats): %s"
                         % ", ".join(extra))
        self.assertFalse(gone, "recipes these checks expect and the justfile lost: %s" % ", ".join(gone))

    def test_every_recipe_is_one_quiet_line(self):
        for name, recipe in sorted(self.recipes.items()):
            with self.subTest(recipe=name):
                self.assertEqual(len(recipe["body"]), 1,
                                 "%s: %d lines of body, and a recipe is one line (no logic in the justfile)"
                                 % (name, len(recipe["body"])))
                params = {p["name"] for p in recipe["parameters"]}
                for fragment in recipe["body"][0]:
                    if isinstance(fragment, str):
                        continue
                    if fragment == BUILD_ARGS and name == "build":
                        continue   # (lists let build double-quote each argument separately, not the whole list)
                    kind, var = variable(fragment)
                    self.assertEqual(kind, "variable", "%s: %r is logic, not a variable" % (name, fragment))
                    self.assertIn(var, params | {"py"}, "%s: {{ %s }} is not its own parameter" % (name, var))
                self.assertEqual(recipe["dependencies"], [], "%s: dependencies run other recipes first" % name)
                self.assertEqual(recipe["attributes"], [], "%s: attributes change how just runs it" % name)
                self.assertFalse(recipe["shebang"], "%s: a shebang makes it a script, not a call" % name)
                self.assertEqual(recipe["priors"], 0, "%s: a prior parameter reorders its arguments" % name)
                self.assertFalse(recipe["private"], "%s: a private recipe is hidden from just --list" % name)
                self.assertTrue(recipe["quiet"], "%s: no @, so just would echo a command the guide gives" % name)

    def test_every_recipe_has_a_one_line_description(self):
        for name, recipe in sorted(self.recipes.items()):
            with self.subTest(recipe=name):
                doc = recipe.get("doc")
                self.assertIsInstance(doc, str, "%s: no comment above it, so just --list shows it blank" % name)
                self.assertTrue(doc.strip(), "%s: an empty description" % name)
                self.assertNotIn("\n", doc, "%s: just --list shows one line" % name)

    def test_no_logic_in_the_justfile(self):
        self.assertEqual(self.manifest.get("aliases"), {}, "an alias is a second name to keep true")
        self.assertEqual(self.manifest.get("modules"), {}, "a module is the logic this file must not hold")
        self.assertEqual(self.manifest.get("unexports"), [], "the justfile exports nothing")
        assignments = self.manifest.get("assignments") or {}
        self.assertEqual(sorted(assignments), ["py"],
                         "the one variable is the interpreter override (PYTHON): %s" % ", ".join(sorted(assignments)))
        py = assignments["py"]
        self.assertEqual(py["value"], ["call", "env_var_or_default", "PYTHON", "python"],
                         'py must be env_var_or_default("PYTHON", "python"), for a PC whose interpreter is not python')
        self.assertFalse(py["eager"], "an eager py would not wait for the environment (a default that changes "
                                      "behaviour)")
        self.assertFalse(py["export"], "py is for the recipes, not for the commands they run")
        settings = self.manifest.get("settings") or {}
        for key in ("shell", "working_directory"):
            self.assertIsNone(settings.get(key), "the justfile pins %s: just must pick the POSIX shell" % key)
        self.assertEqual(settings.get("windows_shell"), {"command": "cmd.exe", "arguments": ["/c"]},
                         "Windows must not need sh for bare just; the tester confirmed cmd.exe /c")
        for key in ("fallback", "default_script", "dotenv_load", "dotenv_required", "ignore_comments", "lazy",
                    "positional_arguments", "guards"):
            self.assertFalse(settings.get(key), "the justfile sets [%s], which changes how a recipe runs" % key)
        self.assertTrue(settings.get("unstable"), "just 1.59.0's list support needs the explicit unstable opt-in")
        self.assertTrue(settings.get("lists"), "build needs one list element per argument to quote them individually")

    def test_build_preserves_an_escaped_nup_path(self):
        name = "The Legend of Zelda Ocarina of Time [0400486024dec000][v131072].nup"
        done = run([self.just, "--justfile", str(JUSTFILE), "--dry-run", "build",
                    "--nup", name, "--out", "build", "--language", "en-US"])
        self.assertEqual(done.returncode, 0, done.stderr)
        expected = "%s -I nx2/make_game.py %s" % (
            os.environ.get("PYTHON", "python"),
            " ".join('"%s"' % arg for arg in ("--nup", name, "--out", "build", "--language", "en-US")),
        )
        self.assertEqual(done.stderr.strip(), expected)

    def test_bare_just_lists_the_recipes(self):
        self.assertEqual(self.manifest.get("first"), "default", "the first recipe is what bare just runs")
        self.assertEqual(self.recipes["default"]["body"], [["just --list"]],
                         "just with no recipe must list the recipes, never run the game-free checks")

    def test_each_recipe_names_what_it_runs(self):
        # (a body of only {{ py }} {{ args }} would match any command a guide gives: it must name a script or a program)
        for name, recipe in sorted(self.recipes.items()):
            with self.subTest(recipe=name):
                words = [w for w in "".join(f for f in recipe["body"][0] if isinstance(f, str)).split()
                         if not w.startswith("-") and "=" not in w]
                self.assertTrue(words, "%s: the body names nothing to run, only options and arguments" % name)

    def test_documented_block_parses_to_the_same_recipes(self):
        blocks = just_blocks(DOC.read_text(encoding="utf-8"))
        self.assertEqual(len(blocks), 1, "docs/justfile.md must hold exactly one %sjust block" % FENCE)
        with tempfile.TemporaryDirectory() as tmp:
            copy = Path(tmp) / "justfile"
            copy.write_text(blocks[0], encoding="utf-8", newline="\n")
            from_doc = manifest_of(self.just, copy)
        self.assertEqual(sorted(from_doc["recipes"]), sorted(self.recipes),
                         "the block in docs/justfile.md parses to other recipes than the root justfile")


@unittest.skipUnless(shutil.which("just"), NO_JUST)
class DocumentedCommands(unittest.TestCase):
    """Every recipe repeats a command a guide gives: a recipe the guides stopped giving is a command the docs lost."""

    @classmethod
    def setUpClass(cls):
        cls.just = shutil.which("just")
        if not cls.just:
            raise unittest.SkipTest(NO_JUST)
        cls.recipes = manifest_of(cls.just)["recipes"]
        cls.lines = guide_lines()

    def test_every_recipe_command_is_in_a_guide(self):
        gaps = []
        for name, recipe in sorted(self.recipes.items()):
            pattern, shown = command(recipe)
            found = re.compile(pattern)
            if not any(found.search(form) for _rel, _number, line in self.lines for form in guide_forms(line)):
                gaps.append("  just %-17s %s" % (name, shown))
        if gaps:
            self.fail("%d of %d recipes repeat a command no line of %s gives. A recipe with no documented command is "
                      "a command the docs stopped mentioning, and one a contributor without just cannot type:\n%s"
                      % (len(gaps), len(self.recipes), " or ".join(GUIDES), "\n".join(gaps)))


if __name__ == "__main__":
    unittest.main()
