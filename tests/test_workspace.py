"""The workspace file (scripts/workspace.py, longshot-workspace.json): a PC's development folders and settings kept in one
file with them, every path relative to it.

- It is found in the checkout's folder or any folder above it; LONGSHOT_WORKSPACE names it (the file or its folder;
  absolute, or relative to the checkout, with %VAR%, $VAR and ~ expanded) and 0 turns it off; with none, nothing changes.
- Its paths are relative to its own folder (absolute ones kept), so the workspace can move.
- The order: the environment, then the workspace file, then ~/.config/longshot (%APPDATA%\\Longshot), then the defaults: for
  job_queue.py's settings and folders, dev_build.py's home, its dev_build.json settings and its builds' environment, and
  dev_packs.py's two stores.
- A file that is there but can't be read stops the script, naming it: one script without it would use another queue.

python -I -B tests/test_workspace.py
"""
import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPTS = os.path.join(ROOT, "scripts")
sys.path.insert(0, SCRIPTS)

import dev_build as db  # noqa: E402
import dev_packs as dp  # noqa: E402
import job_queue as jq  # noqa: E402
import workspace as ws  # noqa: E402  (the one module the scripts import too, so patching it reaches them)


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = os.path.realpath(tempfile.mkdtemp(prefix="workspace_test_"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.top = os.path.join(self.tmp, "work space")   # (a space, as in many Windows folders)
        self.checkout = os.path.join(self.top, "src", "working", "longshot", "a-branch")
        os.makedirs(self.checkout)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_", "XDG_"))}
        env.update(XDG_CACHE_HOME=os.path.join(self.tmp, "xdg"), XDG_CONFIG_HOME=os.path.join(self.tmp, "config"),
                   LOCALAPPDATA=os.path.join(self.tmp, "local"), APPDATA=os.path.join(self.tmp, "roaming"))
        e = mock.patch.dict(os.environ, env, clear=True)
        e.start()
        self.addCleanup(e.stop)
        ws._cache.clear()
        # (every lookup starts from the made-up checkout, as a script there would)
        for name, value in (("ROOT", self.checkout), ("CEILING", self.tmp)):   # (never the workspace around the checks)
            p = mock.patch.object(ws, name, value)
            p.start()
            self.addCleanup(p.stop)

    def write(self, data, where=None):
        p = os.path.join(where or self.top, ws.NAME)
        with open(p, "w", encoding="utf-8") as f:
            f.write(data if isinstance(data, str) else json.dumps(data))
        ws._cache.clear()
        return p

    def user_file(self, name, data):
        """~/.config/longshot/<name> (%APPDATA%\\Longshot\\ on Windows)"""
        d = os.path.dirname(jq.config_path())
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name), "w", encoding="utf-8") as f:
            json.dump(data, f)


class Finding(Case):
    def test_none_changes_nothing(self):
        self.assertIsNone(ws.find())
        self.assertIsNone(ws.load())
        self.assertEqual(jq.settings_file(), jq.config_path())

    def test_found_above_the_checkout(self):
        p = self.write({})
        self.assertEqual(ws.find(), p)

    def test_the_nearest_wins(self):
        self.write({}, self.tmp)
        p = self.write({})
        self.assertEqual(ws.find(), p)

    def test_named_and_turned_off(self):
        other = os.path.join(self.tmp, "elsewhere")
        os.makedirs(other)
        p = self.write({}, other)
        self.write({})
        os.environ[ws.ENV] = other   # (its folder)
        self.assertEqual(ws.find(), p)
        os.environ[ws.ENV] = p   # (the file)
        self.assertEqual(ws.find(), p)
        os.environ[ws.ENV] = os.path.relpath(other, self.checkout)   # (relative: to the checkout)
        self.assertEqual(ws.find(), p)
        os.environ["SOME_HOME"] = self.tmp   # (as %APPDATA%: a variable in it)
        for named in ("%SOME_HOME%", "$SOME_HOME", "${SOME_HOME}"):
            os.environ[ws.ENV] = os.path.join(named, "elsewhere")
            self.assertEqual(ws.find(), p, named)
        os.environ[ws.ENV] = "0"
        self.assertIsNone(ws.find())
        os.environ[ws.ENV] = os.path.join(self.tmp, "missing")
        with self.assertRaises(SystemExit):
            ws.find()

    def test_unreadable_stops_naming_the_file(self):
        p = self.write("{ not json")
        with self.assertRaises(SystemExit) as e:
            ws.load()
        self.assertIn(p, str(e.exception.code))
        self.write({"paths": ["not", "an", "object"]})
        with self.assertRaises(SystemExit):
            ws.load()


class Paths(Case):
    def test_relative_to_the_file(self):
        absolute = os.path.join(self.tmp, "abs", "store")
        self.write({"paths": {"LONGSHOT_DEV_HOME": "longshot/dev", "LONGSHOT_OBJ_STORE": absolute,
                              "LONGSHOT_LIFT_STORE": ""}})
        w = ws.load()
        self.assertEqual(w.path("LONGSHOT_DEV_HOME"), os.path.join(self.top, "longshot", "dev"))
        self.assertEqual(w.path("LONGSHOT_OBJ_STORE"), os.path.normpath(absolute))
        self.assertIsNone(w.path("LONGSHOT_LIFT_STORE"))   # (empty: not set)

    def test_moved_workspace_moves_its_paths(self):
        self.write({"paths": {"LONGSHOT_DEV_HOME": "longshot/dev"}})
        moved = os.path.join(self.tmp, "moved")
        shutil.move(self.top, moved)
        checkout = os.path.join(moved, "src", "working", "longshot", "a-branch")
        ws._cache.clear()
        self.assertEqual(ws.load(checkout).path("LONGSHOT_DEV_HOME"), os.path.join(moved, "longshot", "dev"))

    def test_environment_first(self):
        self.write({"paths": {"LONGSHOT_DEV_HOME": "longshot/dev"}})
        self.assertEqual(ws.path("LONGSHOT_DEV_HOME"), os.path.join(self.top, "longshot", "dev"))
        os.environ["LONGSHOT_DEV_HOME"] = "/from/the/environment"
        self.assertEqual(ws.path("LONGSHOT_DEV_HOME"), "/from/the/environment")


class Queue(Case):
    def test_order(self):
        self.user_file("job_queue.json", {"LONGSHOT_QUEUE_BUILD_SLOTS": 5, "LONGSHOT_QUEUE_LIGHT_SLOTS": 7,
                                          "LONGSHOT_QUEUE_STATE": "/user/file/state"})
        self.assertEqual(jq.settings()["LONGSHOT_QUEUE_BUILD_SLOTS"], "5")   # (no workspace file: as before)
        self.write({"paths": {"LONGSHOT_QUEUE_STATE": "longshot/dev/queue"}, "job_queue": {"LONGSHOT_QUEUE_BUILD_SLOTS": 3,
                                                                                           "NOT_A_SETTING": 1}})
        s = jq.settings()
        self.assertEqual(s["LONGSHOT_QUEUE_BUILD_SLOTS"], "3")   # (the workspace file over the user's)
        self.assertEqual(s["LONGSHOT_QUEUE_LIGHT_SLOTS"], "7")   # (the user's file where the workspace says nothing)
        self.assertEqual(s["LONGSHOT_QUEUE_GPU_SHARED"], jq.DEFAULTS["LONGSHOT_QUEUE_GPU_SHARED"])
        self.assertNotIn("NOT_A_SETTING", s)
        self.assertEqual(jq.state_dir(s), os.path.join(self.top, "longshot", "dev", "queue"))
        self.assertEqual(jq.settings_file(), os.path.join(self.top, ws.NAME))
        s = jq.settings({"LONGSHOT_QUEUE_BUILD_SLOTS": "1"})   # (the environment over both)
        self.assertEqual(s["LONGSHOT_QUEUE_BUILD_SLOTS"], "1")

    def test_one_queue_for_every_checkout(self):
        """The main checkout and a worktree beside it find one file, so one queue folder"""
        self.write({"paths": {"LONGSHOT_QUEUE_STATE": "longshot/dev/queue"}})
        main = os.path.join(self.top, "src", "longshot")
        os.makedirs(main)
        self.assertEqual(ws.load(main).file, ws.load(self.checkout).file)


class DevBuild(Case):
    def test_home_and_settings(self):
        self.assertTrue(db.home().endswith("longshot-dev") or db.home().endswith("dev"))   # (no file: the cache folder)
        self.user_file("dev_build.json", {"romfs": "/user/romfs", "exefs": "/user/exefs", "env": {"A": "1", "B": "user"}})
        self.write({"paths": {"LONGSHOT_DEV_HOME": "longshot/dev"},
                    "dev_build": {"romfs": "games/v3/romfs", "env": {"B": "workspace"}}})
        self.assertEqual(db.home(), os.path.join(self.top, "longshot", "dev"))
        c = db.config()
        self.assertEqual(c["romfs"], os.path.join(self.top, "games", "v3", "romfs"))   # (relative to the file)
        self.assertEqual(c["exefs"], "/user/exefs")   # (the user's file where the workspace says nothing)
        self.assertEqual(c["env"], {"A": "1", "B": "workspace"})

    def test_builds_see_the_same_folders(self):
        self.write({"paths": {"LONGSHOT_OBJ_STORE": "longshot/store/obj", "LONGSHOT_LIFT_STORE": "longshot/store/lift"}})
        os.environ["LONGSHOT_LIFT_STORE"] = "/the/environment's"
        env = db.workspace_env({"LONGSHOT_LIFT_STORE": "/the/environment's"})
        self.assertEqual(env["LONGSHOT_OBJ_STORE"], os.path.join(self.top, "longshot", "store", "obj"))
        self.assertEqual(env["LONGSHOT_LIFT_STORE"], "/the/environment's")


class DevPacks(Case):
    def test_stores(self):
        before = dp.object_store(), dp.lift_store()
        self.assertNotIn(self.top, before[0] + before[1])
        self.write({"paths": {"LONGSHOT_OBJ_STORE": "longshot/store/obj", "LONGSHOT_LIFT_STORE": "longshot/store/lift"}})
        self.assertEqual(dp.object_store(), os.path.join(self.top, "longshot", "store", "obj"))
        self.assertEqual(dp.lift_store(), os.path.join(self.top, "longshot", "store", "lift"))


if __name__ == "__main__":
    unittest.main()
