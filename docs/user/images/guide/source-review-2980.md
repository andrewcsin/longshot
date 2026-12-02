# Graphics guide image: source review for #2980

Retain `settings-graphics.png` and its capture provenance. #2980 changes two recorded inputs, `gpu/vk/vk_menu.cpp` and `game/oot_cheat_items.h`:

- The Debug tab's Inventory page keeps an edit per item while the game takes none (its own pause menu open), shows a
  waiting edit on its card ("Unlock waiting", or the quantity to come) and in its help, and offers Undo for it.
- `menu_take_cheat_action` hands the game those edits one an update, in the order entered, after the tools' own action.
- `menu_option_set` drops them when the game reports its title screen (`OOT_CHEAT_TITLE_ID`, a new id in
  `game/oot_cheat_items.h`, sent by `game/oot_sites.c`'s button wait).

These change the Debug tab's Inventory page and the way its edits reach the game, not the pictured Graphics rows, their
values or help, the tab strip or the footer. The current fingerprints of `gpu/vk/vk_menu.cpp` and
`game/oot_cheat_items.h` are recorded in the manifest. The fingerprints of `gpu/vk/vk_dlss.h`, `gpu/vk/vk_temporal.h` and `gpu/vk/vk_texture.h` were already stale on
`main` 56823e27 (#2807, #2930, #2909) and are left for those changes' review. No new capture, rendering or pixel
comparison is claimed.
