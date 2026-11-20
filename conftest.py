"""pytest's entry for the game-free checks: tests/pytest_longshot.py has the plugin (how a script check and a pytest module are
run, the requires marker, the fixtures, the known failures). pytest.ini has where the tests are."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "tests"))

pytest_plugins = ("pytest_longshot",)
