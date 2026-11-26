"""renderer_setting_states (MKWVK_API_VERSION 67), a page's rows in one call, wired from the renderer to the game side,
game-free, in the source:

  - vk_api.h: MkwVkRenderer's version-67 member right after version 57's eight (tests/vk_host_members.py's rule: a
    version's members together, after the versions before them); MKWVK_API_VERSION 67 or later;
  - gpu/vk/vk_replay.cpp's mkwvk_init sets every version-57 and version-67 member, renderer_guard.h guards them;
  - menu_decl_states reads the rows other than the effects' lines under one hold of menu_mu, through decl_state_locked,
    the row read menu_decl_state makes too;
  - host/rx_backend.c's rx_setting_states calls it, and zeroes every row when the renderer has none; game_host.h and
    host-sys's ffi.rs declare it with the same arguments.

    python -I -B tests/test_renderer_setting_states.py
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402
from vk_host_members import api_version, in_order, renderer_members, renderer_table  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu/vk"

V57 = ["renderer_settings_generation", "renderer_setting_count", "renderer_setting_decl", "renderer_setting_state",
       "renderer_setting_text", "renderer_setting_set", "renderer_setting_press", "renderer_setting_put_text"]
V67 = ["renderer_setting_states"]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def main():
    failures = []

    def true(what, ok, detail=""):
        if not ok:
            failures.append(what + ("\n    " + str(detail)[:1500] if detail else ""))

    api = read("gpu/vk/vk_api.h")
    true("vk_api.h: MKWVK_API_VERSION 67 or later", api_version(api) >= 67)
    members = renderer_members(api)
    true("vk_api.h: MkwVkRenderer's version-57 members together, in their order", in_order(members, V57), members[-12:])
    true("vk_api.h: MkwVkRenderer's version-67 member right after version 57's", in_order(members, V57 + V67),
         members[-12:])
    replay = read("gpu/vk/vk_replay.cpp")
    set_ = renderer_table(replay)
    true("vk_replay.cpp: mkwvk_init's table holds only MkwVkRenderer's members", set_ <= set(members) | {"version"},
         sorted(set_ - set(members)))
    for m in V57 + V67:
        true("vk_replay.cpp: mkwvk_init sets " + m, m in set_)
        true("renderer_guard.h: guard_renderer guards " + m, "MKWVK_GUARD(%s);" % m in read("gpu/vk/renderer_guard.h"))
    true("vk_replay.cpp: renderer_setting_states is menu_decl_states",
         "t.renderer_setting_states = menu_decl_states;" in replay)

    menu = read("gpu/vk/vk_menu.cpp")
    states = block(menu, "int menu_decl_states(const char* const* keys, int n, MkwVkSettingState* out, int* found) {")
    true("vk_menu.cpp: menu_decl_states takes menu_mu once, then reads each row with decl_state_locked",
         states.count("std::lock_guard lk(menu_mu);") == 1
         and states.index("std::lock_guard lk(menu_mu);") < states.index("decl_state_locked(keys[i], &out[i])"),
         states)
    one = block(menu, "int menu_decl_state(const char* key, MkwVkSettingState* out) {")
    true("vk_menu.cpp: menu_decl_state reads its row with the same decl_state_locked",
         "return decl_state_locked(key, out);" in one, one)

    backend = read("host/rx_backend.c")
    wrap = block(backend, "int rx_setting_states(const char *const *keys, int n, MkwVkSettingState *out, int *found) {")
    true("rx_backend.c: rx_setting_states calls renderer_setting_states", "vk->renderer_setting_states(keys, n, out, found)" in wrap,
         wrap)
    true("rx_backend.c: rx_setting_states zeroes each row without the member", "found[i] = 0;" in wrap and "memset(&out[i]" in wrap,
         wrap)
    true("game_host.h declares rx_setting_states",
         "int rx_setting_states(const char *const *keys, int n, MkwVkSettingState *out, int *found);" in read("host/game_host.h"))
    ffi = re.sub(r"\s+", " ", read("game/crates/host-sys/src/ffi.rs"))
    true("host-sys ffi.rs declares rx_setting_states with the same arguments",
         "pub fn rx_setting_states( keys: *const *const c_char, n: c_int, out: *mut MkwVkSettingState, found: *mut c_int, ) -> c_int;"
         in ffi)

    if failures:
        print("FAIL: " + "\n".join(failures))
        sys.exit(1)
    print("PASS: renderer_setting_states (version 67) wired from vk_menu.cpp to host-sys, after version 57's members")


if __name__ == "__main__":
    main()
