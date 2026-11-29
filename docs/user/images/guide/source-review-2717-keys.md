# Graphics guide image: source review for dual keyboard binding columns (#2717)

Retain `settings-graphics.png` after reviewing the two recorded UI-source files changed by the dual keyboard binding PR:

| Source | Change and retention decision |
|---|---|
| `gpu/vk/vk_menu_hit.h` | Replaces `kCtlKeyboard` with `kCtlKeyPrimary` and `kCtlKeyAlternate` in `CtlColumn` for the Controls subpage (`page == 1`). No Graphics tab hit regions change. |
| `gpu/vk/vk_menu.cpp` | Splits the Controls subpage (`page == 1`) `Keyboard` column into `Input 1` and `Input 2` and passes the selected slot (`0` or `1`) to `rebind_control` and `host->bind`. No Graphics tab row, value, default, help text, or tab strip changes. |

`settings-graphics.png` (`page == 0`, Graphics tab) is unchanged.
