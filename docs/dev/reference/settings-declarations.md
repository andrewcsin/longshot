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
| `kind` | `TAB`, `PAGE`, `HEADING`, `TOGGLE`, `CHOICE`, `SLIDER`, `BUTTON`, `LINK` (opens the page `opens`), `TEXT`, `LINE`, `BINDING` (below) |
| `label`, `help` | in the menu's language (`menu_i18n.h` stays the renderer's); `help` is the row's help line and its tooltip |
| `lo`, `hi`, `step`, `default_value` | its range, step and a fresh options file's value |
| `choices`, `nchoices` | the texts of `lo` onwards when they never change (a toggle's Off and On); else none, and `renderer_setting_text` gives each |
| `verb` | what a button's press does, for a prompt; on a `CHOICE`, a press acts on the value chosen (Set time's Set), drawn as a button beside it |
| `confirm` | the question asked before a press acts, or a `TOGGLE` is turned on (Restart, Quit, Debug tools, Reset to defaults), in the menu's language; none for most rows |
| `flags` | `RESTART`, `PRESET_EXEMPT`, `STOPS_AT_ENDS`, `WRAPS`, `COMMIT_ON_RELEASE` (a heavy slider: set when the drag ends), `HINTS`, `GAME` (a system mod's setting the menu shows in place); 16 is unused (it was `CONFIRM`, which `confirm` says now) |

Against an API `SettingDecl` (`game/crates/api/src/settings/decl.rs`): `key`, `kind`, `default`, `label`, `help`,
`restart` and `preset_exempt` are the same; the section is `page` and `section`, already ordered; `shown_if` is the
state's `shown`, worked out by the renderer each time (what this PC can run, the feature that is on: rules no data
would say); a slider's format is its value's text, the renderer's.

**Every row is one of these kinds.** No row is drawn from another channel's data: what the menu drew with code of its
own is declared with the generic kinds, and the renderer answers its state, a set and a press.

| Rows | Declared as |
|---|---|
| The Controls page's grid | a `BINDING` for each control, key `bind_` and its name in the options file's `pad_`/`key_` lines (`bind_a`, `bind_move_up`), under the `bindings` heading; then `@Reset to defaults`, a `BUTTON` with its `confirm` |
| The Debug tools' panel | Heart protection, No-clip flight and Free camera `TOGGLE`s; Set time an hour, Inventory item a pouch item, Change quantity an amount and Movement speed `CHOICE`s, Set time's and Change quantity's `verb` acting on the value chosen; Mark position, Return to mark and Switch age `BUTTON`s (Switch age's state text Link's age now); Teleport and Inventory `LINK`s to their pages. Their presses go to the game side's cheats (`game_cheat_action`), as the panel's do |
| Teleport (`teleport`) | a heading for each section and a `BUTTON` for each place (`@teleport:<name>`): a press takes Link there and closes the menu |
| Inventory (`inventory`) | a heading for each section and an item (`@item:<name>`): one Link has or not a `TOGGLE`, an amount a `SLIDER` (0 to 999); locked until a save is loaded |

**A binding.** A control's inputs: two of the gamepad's, two keys and its toggle. Its state's `value` is 1 while they
are its defaults; its `text` is `pad0\tpad1\tkey0\tkey1\ttoggle`, each the input's name in the menu's language (an empty
gamepad pair: a control of the keys alone; an empty toggle: none). `renderer_setting_set(key, MKWVK_BIND(slot, code))`
binds one input (slot 0 and 1 the gamepad's, a code `lo ..= hi`; 2 and 3 the keys, a Windows virtual key; 4 the toggle,
0 or 1; code -1 clears). An input another control uses is never taken silently: `renderer_setting_text(key, value |
MKWVK_BIND_ASK)` is the question to ask first (`F7 is used by Jump.`, `""` when no other control uses it), a set of such
an input returns -3 and changes nothing, and `value | MKWVK_BIND_SWAP` is the player's Swap: each control that used the
input gets the slot's old input in its place (or loses it, when the slot had none).
`renderer_setting_text(key, MKWVK_BIND(slot, code))` names any input; `renderer_setting_press(key)` puts the control's
defaults back. The Rust side has `renderer_settings::bind::value` and `Binding::parse`, `bind::ASK` and `bind::SWAP`.

**Places and order** are the renderer's, in the declarations' order: the menu model (`gpu/vk/menu_model.h`) works out
every module's `after`, `before` and `order` once, the game's rows among them each by its own declaration's `section`
(a system mod's `SettingDecl`), so there is one place that decides. The mod draws the list as it comes.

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
Auto) is a `Choice` of its values' texts, which keeps the renderer's format. A `CHOICE` with a `verb` is the `Choice`
and a `Button` on a line. A `BINDING` is a line of its label, a `Choice` for each gamepad input (the renderer's names of
`lo ..= hi`), a `Keybind` for each key (its key's name back as a virtual key), a `Toggle` for its toggle and a Reset
button, off while the control is at its defaults; an input another control uses asks its question first, Swap (chosen
first) or Cancel. A row with a `confirm` asks it first: the page gives way to a dialog
of the question, a yes button (the row's verb, or its label) and Cancel, and only a yes presses (or turns the toggle on).

A tab's body is the tree's to fill: the `mods` tab's is a `Slot` named `mods` (`view::MODS_SLOT`), which the Mods tab
system mod fills (below).

## The Mods tab system mod

`system/mods-tab` (`game/crates/longshot-game/src/mods_tab`, a native system mod of `longshot-game`'s own: it reads
the loader's tab, which lives there) draws the Mods tab with the same generic elements, mounted in the Settings mod's
`mods` slot. Its texts are the old drawing's (`vk_menu.cpp` `draw_mods`) and the loader's (a row's detail, note,
state, warning, changes). Its pages:

- **The list**: Reload the map (while one is offered or the last one is said), Restart now (while the order or a switch
  waits for the next start; "Build, then start" with the builder's channel), each mod a line (its name opens its page,
  a `Toggle` its switch; a mod picked up to move shows Move up, Move down and Put down), Across mods (Keybinds,
  Commands, HUD layout, and any page another part adds), and Safe start last: nothing to press, it says how to ask the
  builder for one (`LONGSHOT_SAFE_START=1`) or that this start is one ("Started without mods (safe start)").
- **A mod's page**: its switch (its state's words; Off for a mod running mods need asks once, naming them, and Off
  again within 5 s turns them all off), its code's warning (the loader's) and Accept (none where the confined game cannot keep a yes: the warning says
  where to accept it), Permissions (a page: each optional one a
  `Toggle`), its settings as inputs (`SettingRow`s: toggle, choice, slider, number, text, color, keybind; the debug
  page's key), About (Version, State, the **Changes** line of what its stop undid, Has, Code modules, Notes), Start
  again, Move in the list.
- **Across mods**: Keybinds (each mod's keys, a clash marked), Commands (each a button, run with its arguments'
  defaults), HUD layout (each root a `Choice`: its own place, a region, hidden).

Each page but the list has a Back button (`focusKey` `@back`, focused first); Back up a page focuses the line that
opened it. Its edits are the loader's (`api::loader::Edit`, by the mod's id), the reload of the map and
Restart now (the menu's `restart` row's press). **Another page** joins as a `view::Extra` (`ModsTab::add_page`): a
line under Across mods opens it, and its own nodes (ids from `view::EXTRA_FIRST_ID`) and events are its own; the
modtool's Get mods is meant to be one.

Not on it yet, the old drawing's still: a folder's cheats and a mod's screen effects (the renderer's), its own settings
page and its debug page opened from the tab, a Commands argument's value, a key rebound on the Keybinds page, and
the permission prompt (drawn over everything by the menu).

## Hosting: the Menu drawn by mods row

The Debug tab's **Menu drawn by mods** row (`menu_mod_ui`, off by default; `gpu/vk/menu/mod_ui_menu.cpp`) makes the
Insert menu host the Settings mod's tree as its body, its Mods tab the Mods tab mod's, instead of drawing its own: the
two drawings compared in the game before the old one goes. The menu keeps its frame (the banner without its tab
strip, opening and closing, the help box with the focused control's help, the prompts) and gives the tree its keys
(`vk_menu.cpp` `menu_host_draw`, `menu_host_tick`): Up, Down, Left, Right and Enter as on a mod's settings page
(`modui_settings_input`), a `TextInput` typed in the menu's field, the tab keys to its `Tabs` (`modui_settings_tab`),
Back to its `@no` (a question's Cancel) or `@back` control (`modui_settings_back`), else the menu closes. The focused
control is kept in view as the page scrolls. The row is drawn in the hosted tree's Debug tab too, to turn it off.

## Where it stands

The declarations are complete: every row of every page the menu draws. The mod draws them as its settings page (the
`settings` surface), in the Mods tab or as the menu's body, beside the C++ menu that still draws them, so the two can be
compared in the game.
Every row is a generic kind, and the mod draws each. The Mods tab is on the mods' UI (`system/mods-tab`), and the menu
hosts both as its body behind the Menu drawn by mods row. Still to do, in order: the generic primitives the rows still
want (a `Keybind` that takes a gamepad's input too, and a key bound on a settings page at all; a multi-line text area,
an image preview, a slider with its own value texts); the Mods tab's lines still the old drawing's alone (above); then
the C++ drawing of `gpu/vk/vk_menu.cpp` goes, apart from the frame that hosts the mod UI layer (opening and closing,
input routing, the overlay).
