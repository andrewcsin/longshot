# The Insert menu's settings as declarations

The Insert menu's settings are on their way to being a system mod: the renderer **declares** its rows as data and keeps
each row's effect, and the Settings system mod (`game/mods/settings`) draws them with the mods' UI, through the same
render path as every mod's UI. A renderer then supports one thing for the menu's look: the
[mod UI primitives](../../../assets/modding/docs/ui-channel.md). This page is the contract between the two, so that
any renderer (today's C++ one in `gpu/vk`, a Rust one later) can implement the same declarations.

**The renderer's part: mod UI primitives, settings declarations, values.** Nothing settings-specific is drawn by the
renderer: it publishes the declarations, answers a row's state, applies a value, a press or a text, and draws the mod
UI snapshot. Where a row needs drawing the primitives lack (a key capture, a picture's preview), the primitive goes into
the generic mod UI, for every mod.

## The interface

`MkwVkRenderer` (`gpu/vk/vk_api.h`, `MKWVK_API_VERSION` 57) has eight members, in the shape of `game.h`'s
`game_setting_*` (a system mod's settings the other way round). The host wraps them as `rx_setting_*`
(`host/rx_backend.c`, `host/game_host.h`), and the game side reads them through `host_sys::renderer_settings`.

| Member | Gives |
|---|---|
| `renderer_settings_generation()` | a number that moves on when the list changes: built, or the menu's language changed |
| `renderer_setting_count()`, `renderer_setting_decl(i)` | the declarations, `MkwVkSettingDecl`, in the menu's order; NULL past the last. Each stays valid until the generation has moved on twice |
| `renderer_setting_state(key, out)` | a row as it is now, `MkwVkSettingState`: its value, shown, fixed, its value's text, its hint, why it is locked (1; 0 no such row) |
| `renderer_setting_text(key, v, out, cap)` | the text of any value of a row: a list whose texts the renderer makes (sizes, monitors, audio devices) |
| `renderer_setting_set(key, v)` | the value set as the menu's arrows set it (the Quality preset made Custom, a restart noted, saved): 1, 0 no such row, -1 fixed on this PC, -2 no step reaches it |
| `renderer_setting_press(key)` | a button's action, made at the menu's next tick (1 taken) |
| `renderer_setting_put_text(key, utf8)` | a text row's text, applied at the menu's next tick as its Enter applies it (1 taken) |

Every call is short and takes the menu's lock: any thread. A press and a text are queued for the menu's own thread, as
the menu's own keys act there.

## A declaration

One flat list. Each tab and page comes first (`TAB`, then `PAGE`), then every page's headings and rows in the order the
menu shows them, the places worked out already (below).

| Field | |
|---|---|
| `key` | a tab's or page's id (`graphics`, `motion`); a heading's section id (`resolution`, `hdr`); a row's line in `longshot_options.ini` (never changed: `tests/test_menu_ini_keys.py`'s FROZEN), or `@` and its English label for a row with no value (`@Restart`) |
| `page`, `section` | where it is: its tab or page, and its section by its heading's key (`""` the page's top) |
| `kind` | `TAB`, `PAGE`, `HEADING`, `TOGGLE`, `CHOICE`, `SLIDER`, `BUTTON`, `LINK` (opens the page `opens`), `TEXT`, `LINE`, `CUSTOM` |
| `label`, `help` | in the menu's language (`menu_i18n.h` stays the renderer's); `help` is the row's help line and its tooltip |
| `lo`, `hi`, `step`, `default_value` | its range, step and a fresh options file's value |
| `choices`, `nchoices` | the texts of `lo` onwards when they never change (a toggle's Off and On); else none, and `renderer_setting_text` gives each |
| `verb` | what a button's press does, for a prompt |
| `widget` | a `CUSTOM` row's name (the list below) |
| `flags` | `RESTART`, `PRESET_EXEMPT`, `STOPS_AT_ENDS`, `WRAPS`, `CONFIRM` (a second press acts), `COMMIT_ON_RELEASE` (a heavy slider: set when the drag ends), `HINTS`, `GAME` (a system mod's setting the menu shows in place) |

Against an API `SettingDecl` (`game/crates/api/src/settings/decl.rs`): `key`, `kind`, `default`, `label`, `help`,
`restart` and `preset_exempt` are the same; the section is `page` and `section`, already ordered; `shown_if` is the
state's `shown`, worked out by the renderer each time (what this PC can run, the feature that is on: rules no data
would say); a slider's format is its value's text, the renderer's.

**Custom rows.** Two, each drawn by the mod from data of another channel, never by the renderer:

| `widget` | Where | Its data |
|---|---|---|
| `bindings` | the Controls page, under its rows | the host's bindings (`MkwVkHost` `rebind_control`, `reset_binding`, `binding_is_default`) |
| `debug_tool` | the Debug tab, the Debug tools' panel's rows | the game side's cheats (`game_cheat_action`) |

**Places and order** are the renderer's, in the declarations' order: the menu model (`gpu/vk/menu_model.h`) works out
every module's `after`, `before` and `order` once, the game's rows among them by `game/mods/game-settings`' `LAYOUT`,
so there is one place that decides. The mod draws the list as it comes.

**Translations and tooltips.** The renderer gives every text in the menu's language and moves the generation on when
the language changes; a hint and a lock's reason come translated with the state.

## The Settings system mod

`game/mods/settings` reads the list when its generation moves on, and each row's state while the menu is open. It
builds one tree of the generic elements: `Tabs` and a `Tab` for each tab, a `Section` for each heading, and for each row
shown a `Toggle`, `Choice`, `Slider`, `Button` (a link's too, which opens its page with a Back button), `TextInput` or
`Text`. Its node ids are stable for a row, and each input's `focusKey` is the row's key, so the focus stays on a row
while the tree is built again. Its events go back as `renderer_setting_set`, `_press` and `_put_text`. A native mod
hears its UI through `ModApi::ui_take_events`, as a script does through `onEvents`.

A slider whose value's text is its number and a unit is a `Slider` with that `unit`; one with texts of its own (Native,
Auto) is a `Choice` of its values' texts, which keeps the renderer's format. A `CUSTOM` row is a line saying it is
in the Insert menu only, until its drawing is ported.

## Where it stands

The declarations are complete: every row of every page the menu draws. The mod draws them as its settings page in the
Mods tab (the `settings` surface), beside the C++ menu that still draws them, so the two can be compared in the game.
Still to do, in order: the Insert menu hosting the mod's tree as its body; the generic primitives the remaining rows need
(a key capture field, a multi-line text area, an image preview, a slider with its own value texts); the custom rows'
drawing; the Mods tab on the mod UI path; then the C++ drawing of `gpu/vk/vk_menu.cpp` goes, apart from the frame that
hosts the mod UI layer (opening and closing, input routing, the overlay).
