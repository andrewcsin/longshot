"""The headset works across the renderer's own process (LONGSHOT_RENDER_PROCESS, the render-process plan): everything
gpu/vk/vk_headset*.cpp asks the host crosses to the game, and nothing of the game's calls the headset.

- each MkwVkHost member the headset's code calls (`host->...`), and the ones mkwvk_init reads the Headset row and the
  game folder through (game_settings_at_start, game_settings, game_path: settings_start(), game_folder_path() for
  Windows' openxr_loader.dll), has its row in gpu/vk/rp_calls.def with a crossing that reaches the game (T, S or I;
  never L, answered in the renderer's own process), and its generated server and dispatch entry in
  gpu/proc/rp_calls_gen.c (the round trip of every generated callback is tests/test_rp_marshal.py's);
- no MkwVkRenderer row is the headset's: the game neither starts nor feeds it, the renderer's process does it all (its
  OpenXR runtime is the renderer's box's, never the split game's: build_core's sandbox tests).

No game, GPU or headset required.

    python -I -B tests/test_headset_split.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# (read at mkwvk_init, which the stub runs in the renderer's process: the Headset row's snapshot and the game folder)
AT_INIT = ("game_settings_at_start", "game_settings", "game_path")


def main() -> None:
    used: set[str] = set(AT_INIT)
    for src in sorted((ROOT / "gpu/vk").glob("vk_headset*.cpp")):
        used |= set(re.findall(r"\bhost->(\w+)", src.read_text(encoding="utf-8")))
    if "aspect_ratio" not in used:
        raise SystemExit("FAIL: the headset's own host calls were not found (vk_headset_picture.cpp's aspect_ratio)")
    rows = (ROOT / "gpu/vk/rp_calls.def").read_text(encoding="utf-8")
    cbs = {m[0]: m[1] for m in re.findall(r'^RP_CALLBACK\((\w+),.*,\s*(?:BLOCKS|PROMPT),\s*(\w),', rows, re.M)}
    gen = (ROOT / "gpu/proc/rp_calls_gen.c").read_text(encoding="utf-8")
    for name in sorted(used):
        crossing = cbs.get(name)
        if crossing is None:
            raise SystemExit(f"FAIL: the headset calls host->{name}, which has no RP_CALLBACK row")
        if crossing not in "TSI":
            raise SystemExit(f"FAIL: host->{name} is {crossing} in rp_calls.def: the headset would not reach the game")
        if crossing == "T" and (f"rps_{name}(" not in gen or f"[RP_CB_{name.upper()}] = {{rps_{name}," not in gen):
            raise SystemExit(f"FAIL: host->{name} has no generated server in gpu/proc/rp_calls_gen.c")
    for m in re.findall(r"^RP_CALL\((\w+),", rows, re.M):
        if "headset" in m or m.startswith("xr_"):
            raise SystemExit(f"FAIL: {m}: a call of the game's into the headset: it belongs in the renderer's process")
    print(f"ok: {len(used)} host members the headset uses cross ({', '.join(sorted(used))})")


if __name__ == "__main__":
    main()
