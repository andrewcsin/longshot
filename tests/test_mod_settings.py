"""Modding API M4's settings, permissions, timers and dev mode, game-free (assets/modding/docs/settings.md, dev.md and the
permissions of scripting.md).

The source, read as text: the acquire phase's order in host/modapi/loader.c (the player's answers and the API's Promises
before the frame event; timers after frame and storage.save.loaded; settings.changed, permissions.changed and
dev.reloading after update, before the UI's batch and the writes), the menu's interface at version 45 with its functions
filled in host/rx_backend.c, dev mode from --mod-dev or a test run and a reload (the inspector's, Shift+F8) and
log.debug lines every player's, the permission prompt drawn above everything and answered only by the menu's own input, and the manifest reader's setting rules beside lib/settings.js's limits.

With Node 22 or later, tests/mod_settings_fake.mjs runs the manifest vectors' settings through the fake game's reader and
small mods through the fake game (skipped, saying so, without Node). No game data.

    python -I tests/test_mod_settings.py
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import srccut   # noqa: E402

failures = []


def check(ok, why):
    if not ok:
        failures.append(why)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def in_order(text, marks, why):
    at = [text.find(m) for m in marks]
    check(all(a >= 0 for a in at) and at == sorted(at), "%s (%s)" % (why, dict(zip(marks, at))))


def source_checks():
    loader = read("host/modapi/loader.c")
    frame = srccut.block(loader, "static void on_frame(void *user, uint64_t frame) {", "host/modapi/loader.c")
    in_order(frame, ["modstore_frame();", "modrt_perms_frame();", "start_pending()", "if (!modrt_nrunning) {",
                     "modui_frame_begin();", "modrt_promises_settle();   /* (the API's Promises", "lsapi_fire_game_frame(&frame_payload);",
                     "modstore_fire_loaded();", "modrt_timers_frame("],
             "host/modapi/loader.c on_frame: answers, then Promises before frame, timers after frame and save.loaded")
    update = srccut.block(loader, "static void on_update(void *user, uint64_t frame) {", "host/modapi/loader.c")
    in_order(update, ["lsapi_fire_game_update(&frame_payload);", "modrt_items_frame();", "modrt_settings_fire();",
                      "modrt_perms_fire();", "modui_update_end();", "modrt_writes_apply();", "modrt_dev_frame();",
                      "switch_frame();         /* (lifecycle.stopping", "modrt_frame_end();", "modrt_reap(on_gone);"],
             "host/modapi/loader.c on_update: the mod's own events after items, before the UI's batch; reloads, then the Mods "
             "tab's switches (lifecycle.stopping), before the reap")
    # (with no mod running, the switches are still looked at: a mod turned on starts)
    check(update.index("switch_frame();") < update.index("lsapi_fire_game_update(&frame_payload);"),
          "host/modapi/loader.c on_update: with no mod running, a mod turned on in the Mods tab never starts")
    # (the schema's orders say the same: settings 12, permissions 13 (after items' 3 and 4 and the actors' 5 to 11), dev 17
    #  (after input's 14 to 16), lifecycle 18: assets/modding/docs/api-schema.md's frame order)
    for name, order in (("settings", 12), ("permissions", 13), ("dev", 17), ("lifecycle", 18)):
        toml = read("modapi/schema/%s.toml" % name)
        check(re.search(r"order = %d\s*\nscope = \"mod\"" % order, toml),
              "modapi/schema/%s.toml: its event is not order %d, scope mod" % (name, order))

    api = read("gpu/vk/vk_api.h")
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 45, "gpu/vk/vk_api.h: not version 45")
    check('#include "modpage.h"' in api, "gpu/vk/vk_api.h does not include modpage.h")

    # (dev mode is --mod-dev, `longshot mod run`'s, or a test run: no switch, and the game's argument loop skips the flag)
    switches = read("gpu/vk/switches.def")
    check("GONE(HOS_MODS_DEV," in switches and "SW(HOS_MODS_DEV," not in switches,
          "gpu/vk/switches.def: HOS_MODS_DEV is not a GONE row")
    dev = read("host/modapi/dev.c")
    mode = srccut.block(dev, "int modrt_dev_mode(void) {", "host/modapi/dev.c")
    check("dev_flag" in mode and "modrt_tests_on()" in mode, "host/modapi/dev.c modrt_dev_mode: not --mod-dev or a test run")
    args = srccut.block(dev, "void modrt_dev_args(int argc, char **argv) {", "host/modapi/dev.c")
    check('!strcmp(argv[i], "--mod-dev")' in args, "host/modapi/dev.c modrt_dev_args: --mod-dev does not turn dev mode on")
    hos = read("host/hos_main.c")
    check(hos.count("modrt_dev_args(argc, argv);") == 2, "host/hos_main.c: modrt_dev_args is not called in both mains")
    check('else if (!strcmp(argv[i], "--mod-dev")) {}' in hos,
          "host/hos_main.c: --mod-dev is not skipped, so it is taken as the image's path")
    # (hot reload is every player's: host/modapi/watch.c. A walked folder's reload waits for two walks alike; a watched mod
    #  that does not run starts again; a reloading listener's writes go; dev.keep's values are taken for every reload)
    watch = read("host/modapi/watch.c")
    check("if (h == f->seen) f->sig = h, f->script_due = 1;" in watch,
          "host/modapi/watch.c: a walked folder's reload does not wait for a second walk that finds the same files")
    frame = srccut.block(watch, "void modrt_watch_reloads(void) {", "host/modapi/watch.c")
    in_order(frame, ["modrt_rows_restart(due[i])", "lsapi_fire_dev_reloading(&m->api, &e);", "modrt_writes_drop(m->id);",
                     "modrt_dev_take_kept(m);"],
             "host/modapi/watch.c modrt_watch_reloads: a stopped mod is not started again, or a reloading listener's writes stay")
    devf = srccut.block(dev, "void modrt_dev_frame(void) {", "host/modapi/dev.c")
    check("modrt_watch_reloads();" in devf, "host/modapi/dev.c modrt_dev_frame: the reloads are not made")
    # (Shift+F8 reloads every folder mod, for every player, and an action on F8 is not held while Shift is)
    keyf = srccut.block(dev, "static void reload_key(void) {", "host/modapi/dev.c")
    check("reload_key();" in devf and "modrt_watch_all();" in keyf and "modrt_dev_mode" not in keyf,
          "host/modapi/dev.c: Shift+F8 does not reload every folder mod, or asks for dev mode")
    # (a reload, the mod inspector's, and a debug line are every player's: neither asks for dev mode)
    req = srccut.block(dev, "int modrt_dev_request(const char *id) {", "host/modapi/dev.c")
    check("modrt_watch_request(id);" in req and "modrt_dev_mode" not in req,
          "host/modapi/dev.c modrt_dev_request: a reload asks for dev mode")
    check("modrt_dev_mode" not in srccut.block(loader, "int modrt_inspect_row(", "host/modapi/loader.c"),
          "host/modapi/loader.c: a folder mod's canReload asks for dev mode")
    check("modrt_dev_mode" not in srccut.block(read("host/modapi/services.c"), "static lsapi_status log_line(",
                                               "host/modapi/services.c"),
          "host/modapi/services.c log_line: a log.debug line is dropped without dev mode")
    # (a stopped mod stays watched, the watching on or off: its next change or the inspector's Reload starts it again)
    gone = srccut.block(loader, "static void on_gone(const ModRt *m) {", "host/modapi/loader.c")
    check("modrt_watch_script(rows[i].id, NULL, NULL);" in gone and gone.count("modrt_watch_script(") == 1,
          "host/modapi/loader.c on_gone: a stopped mod is no longer watched (only one switched off is)")
    ws = srccut.block(watch, "void modrt_watch_script(const char *id, const char *root, const char *entry) {",
                      "host/modapi/watch.c")
    check("modrt_watch_on()" not in ws, "host/modapi/watch.c modrt_watch_script: a folder mod is not registered with "
          "HOS_MODS_WATCH=0, so the inspector cannot reload it")
    start = srccut.block(loader, "static int start_pending(void) {", "host/modapi/loader.c")
    in_order(start, ["r->start_grants = grants_now(r, &lacks);", "modrt_create(r->id, r->root, r->start_grants"],
             "host/modapi/loader.c start_pending: a mod does not start with the grants of now")

    # (the dev overlay is gone, the mod inspector shows what it showed: dev mode takes no key from a mod, and the host's
    #  mod_dev and mod_reload are NULL)
    menu = read("gpu/vk/vk_menu.cpp")
    check("dev_overlay" not in menu and "mod_dev" not in menu and "mod_reload" not in menu,
          "gpu/vk/vk_menu.cpp: the dev overlay or its Reload line is still there")
    check("modrt_dev_mode" not in read("host/modapi/input.c"), "host/modapi/input.c: dev mode holds back a mod's key")
    table = srccut.block(read("host/rx_backend.c"), "static const MkwVkHost vk_host = {", "host/rx_backend.c")
    check("modrt_prompt, modrt_prompt_answer, NULL, NULL," in table,
          "host/rx_backend.c vk_host: mod_dev and mod_reload are not NULL")
    draw = srccut.block(menu, "void draw_menu(ui::Ctx& c) {", "gpu/vk/vk_menu.cpp")
    check("if (page == 6) draw_prompt(k);" in draw, "gpu/vk/vk_menu.cpp: the permission prompt is not drawn first")
    record = srccut.block(menu, "void menu_record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h, int colour_vision) {",
                          "gpu/vk/vk_menu.cpp")
    in_order(record, ["modui_draw(c, open);", "if (open) draw_menu(c);"],
             "gpu/vk/vk_menu.cpp menu_record: the menu (and its prompt) is not drawn over the mods' UI")
    tick = srccut.between(menu, "    {   // (longshot) the permission prompt", "    // (closing with a setting that takes",
                          "gpu/vk/vk_menu.cpp")
    check("host->mod_prompt_answer(pr.serial, a == PROMPT_ALLOW);" in tick and "press[i] = false" in tick,
          "gpu/vk/vk_menu.cpp: the prompt is not answered by its serial, by the menu's keys alone "
          "(tests/test_mod_prompt_keys.py has its rule)")

    # (the reader's limits, C and the fake game's, are the same)
    header = read("host/mod_manifest.h")
    js = read("assets/modding/packages/mod-tools/lib/settings.js")
    for c_name, js_name in (("MOD_SETTINGS_MAX", "settings"), ("MOD_SETTING_ID", "id"), ("MOD_SETTING_LABEL", "label"),
                            ("MOD_SETTING_HELP", "help"), ("MOD_SETTING_OPTIONS", "options"),
                            ("MOD_SETTING_UNIT", "unit"), ("MOD_SETTING_TEXT_MAX", "textMax"),
                            ("MOD_SETTING_TEXT_DEFAULT", "textDefault"), ("MOD_SETTING_STEPS", "steps")):
        c = re.search(r"%s = (\d+)" % c_name, header)
        j = re.search(r"\b%s: (\d+)" % js_name, js)
        check(c and j and c.group(1) == j.group(1), "%s and lib/settings.js's LIMITS.%s differ" % (c_name, js_name))
    # (a secret's value is never logged: the player's set logs the id only)
    settings = read("host/modapi/settings.c")
    check("secret" in settings, "host/modapi/settings.c: no secret handling")


def fake_checks():
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the fake game's cases are not run")
        return
    v = subprocess.run([node, "--version"], capture_output=True, text=True).stdout.strip().lstrip("v")
    if int(v.split(".")[0]) < 22:
        print("SKIP: node %s: the fake game needs Node 22 or later" % v)
        return
    with tempfile.TemporaryDirectory(prefix="mod-settings-") as tmp:
        # (the fake game's SourceTextModule needs --experimental-vm-modules, as bin/longshot-mod.js passes it)
        r = subprocess.run([node, "--experimental-vm-modules", "--disable-warning=ExperimentalWarning",
                            str(ROOT / "tests/mod_settings_fake.mjs"), str(ROOT), tmp], capture_output=True,
                           text=True, encoding="utf-8", timeout=300)
    for line in r.stdout.splitlines():
        if line.startswith("FAIL "):
            failures.append(line[5:])
    if r.returncode and not any(l.startswith("FAIL ") for l in r.stdout.splitlines()):
        failures.append("tests/mod_settings_fake.mjs exited %d: %s" % (r.returncode, r.stderr[-2000:]))


def main():
    source_checks()
    fake_checks()
    if failures:
        for f in failures:
            print("FAIL: " + f)
        sys.exit(1)
    print("PASS: settings, permissions, timers and dev mode (source and fake game)")


if __name__ == "__main__":
    main()
