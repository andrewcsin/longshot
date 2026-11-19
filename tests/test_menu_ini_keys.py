"""The Insert menu's lines in longshot_options.ini (#1633, step 1): every saved row's key is written down in ini_key's table,
by the row's label, and the keys players' files hold stay as they are.

A key was made from the row's label, so renaming a row moved its setting to a new line and the player's value was lost (and a
control bridge script asking for the old name got nothing). Now ini_key looks the label up in its table. This check fails when
a saved row has no entry (a row added, or renamed without its entry following), when an entry names a label no row has, when two
rows share a key, when one of FROZEN's keys is gone or changed, when a key is new (add it to FROZEN on purpose), and when one of
ini_key's own cases by value gives another key than the table. A row a module describes (gpu/vk/menu/*.cpp, #1633) gives
its key itself, .key: those count with the table's. No game, no compiler.

    python -I -B tests/test_menu_ini_keys.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# (the keys of 2026-11-18, main c507b98c, as players' files hold them: odd ones included, "autosave:" and "amd_anti-lag_2")
FROZEN = {
    "amd_anti-lag_2",
    "anisotropic_filtering",
    "astc_as_rgba8",
    "audio_output",
    "autosave:",
    "button_prompts",
    "camera_speed",
    "compact_menu_key",
    "controller_in_background",
    "controller_menu_button",
    "cpu_and_gpu_lines",
    "crt_filter",
    "crt_lines",
    "damage_taken",
    "debug_tools",
    "descriptor_reuse",
    "disable_camera_centering",
    "discord_status",
    "dispatches_line",
    "dlss",
    "dlss_model",
    "dlss_pre_bloom",
    "draws_line",
    "draws_skipped_line",
    "field_of_view",
    "fps_counter",
    "fps_counter_position",
    "fps_counter_size",
    "frame_generation",
    "frame_generation_by",
    "frame_pacing",
    "frame_rate_cap",
    "fullscreen",
    "fullscreen_monitor",
    "game_language",
    "game_speed",
    "gpu_device",
    "gpu_slot_waits_line",
    "handheld_profile",
    "hdr",
    "hdr_contrast",
    "hdr_paper_white",
    "hdr_peak_brightness",
    "hdr_tone_mapper",
    "hud_layout",
    "intel_quick_compute_builds",
    "intel_shader_compiles",
    "invert_camera_x",
    "invert_camera_y",
    "invert_motion_x",
    "invert_motion_y",
    "invert_mouse_horizontal",
    "invert_mouse_vertical",
    "layout_preset",
    "menu_language",
    "menu_shortcut",
    "menu_size",
    "microphone",
    "microphone_gain",
    "motion_controls",
    "motion_deadzone",
    "motion_sensitivity_x",
    "motion_sensitivity_y",
    "mouse_camera",
    "mouse_sensitivity",
    "mute_in_background",
    "nfc_tag",
    "nvidia_reflex",
    "output_device",
    "output_res",
    "pipelines_built_line",
    "present_queue",
    "quality_preset",
    "queue_submits_line",
    "render_passes_line",
    "resolution",
    "robust_buffers",
    "rumble_strength",
    "sampler_cache",
    "shadow_resolution",
    "sharpness",
    "skip_opening",
    "skip_title_screen",
    "stick_dead_zone",
    "text_size",
    "text_speed",
    "texture_uploads_line",
    "textures_line",
    "threaded_rendering",
    "ultrawide",
    "ultrawide_menus",
    "upscaling",
    "version_and_hardware_at_every_level",
    "vibration",   # (#405: the Vibration row)
    "volume",
    "vram_line",
    "vsync",
    "walk_mode",
    "walk_speed",
    "write-backs_line",
}


def fail(message):
    print("FAIL: " + message)
    sys.exit(1)


def module_keys():
    """The keys of the saved rows modules describe: each .key = "..." whose row has a .value"""
    out = []
    for path in sorted((ROOT / "gpu" / "vk" / "menu").glob("*.cpp")):
        parts = path.read_text(encoding="utf-8").split('.key = "')[1:]
        out += [part[:part.index('"')] for part in parts if ".value = " in part.split('.key = "')[0]]
    return out


def main():
    src = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    start = src.index("Row rows[] = {")
    table = re.sub(r"//[^\n]*", "", src[start:src.index("\n};", start)])
    rows = re.findall(r'\{\s*(TAB_\w+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*(&[\w.]+|nullptr)', table)
    saved = [(label, value) for _, label, value in rows if value != "nullptr"]
    fn = src[src.index("const char* ini_key(const Row& r) {"):]
    fn = fn[:fn.index("\n}\n")]
    # (ini_key's table of labels, while the table had saved rows: none now, every saved row a module's with its own key)
    entries = re.findall(r'\{"((?:[^"\\]|\\.)*)", "([^"]+)"\}', fn[:fn.index("};")]) if "};" in fn else []
    by_value = dict(re.findall(r'if \(r\.value == (&[\w.]+)\) return "([^"]+)";', fn))
    if (saved or entries) and not (saved and entries) or not module_keys():
        fail("vk_menu.cpp: the rows table or ini_key's table was not found")
    labels = {label for label, _ in saved}
    table_labels = [label for label, _ in entries]
    missing = [label for label, value in saved if label not in table_labels]
    if missing:
        fail("saved rows with no key in ini_key's table (a row added, or renamed: keep its old key under the new label): %s" % missing)
    stale = [label for label in table_labels if label not in labels]
    if stale:
        fail("ini_key's table names labels no row has: %s" % stale)
    keys = [key for _, key in entries] + module_keys()
    doubled = sorted({key for key in keys if keys.count(key) > 1})
    if doubled:
        fail("two rows share a key: %s" % doubled)
    gone = sorted(FROZEN - set(keys))
    if gone:
        fail("keys players' files hold are gone or changed (their values would be lost): %s" % gone)
    new = sorted(set(keys) - FROZEN)
    if new:
        fail("new keys: add them to FROZEN in this file, on purpose: %s" % new)
    table_of = dict(entries)
    for label, value in saved:
        if value in by_value and label in table_of and table_of[label] != by_value[value]:
            fail("%s: ini_key gives %s by its value and %s by its table" % (label, by_value[value], table_of[label]))
    print("PASS: %d saved rows, each with its key; %d keys as players' files hold them" % (len(saved) + len(module_keys()), len(FROZEN)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
