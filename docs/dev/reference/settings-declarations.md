# The Insert menu's settings as declarations

The Insert menu's settings are on their way to being a system mod: the renderer **declares** its rows as data and keeps
each row's effect, and the menu system mod (`game/mods/menu`, TypeScript) draws them with the mods' UI, through the same
render path as every mod's UI. A renderer then supports one thing for the menu's look: the
[mod UI primitives](../../modding/ui.md). This page is the contract between the two, so that
any renderer (today's C++ one in `gpu/vk`, a Rust one later) can implement the same declarations.

**The renderer's part: mod UI primitives, settings declarations, values.** Nothing settings-specific is drawn by the
renderer: it publishes the declarations, answers a row's state, applies a value, a press or a text, and draws the mod
UI snapshot. Where a row needs drawing the primitives lack (a key capture, a picture's preview), the primitive goes into
the generic mod UI, for every mod.

## The interface

`MkwVkRenderer` (`gpu/vk/vk_api.h`, `MKWVK_API_VERSION` 57; texts as keys and values and a slider's `unit` since 70) has eight members, and a ninth since version 67, in the shape of `game.h`'s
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
| `renderer_setting_states(keys, n, out, found)` | (version 67, right after the eight) `n` rows' states, as `renderer_setting_state` gives each, under one hold of the menu's lock: `found[i]` 1 read, 0 no such row (`out[i]` zeroed); the rows read. A page's rows a frame in one call, where a call a row cost a lock and a crossing each (`settings_host`'s `rows`) |

`tests/test_renderer_setting_states.py` checks the wiring: the version-67 member right after version 57's (the
order rule of `tests/vk_host_members.py`, `renderer_members`), set in `mkwvk_init`, wrapped by `rx_setting_states`.
Every call is short and takes the menu's lock: any thread. A press and a text are queued for the menu's own thread, as
the menu's own keys act there.

## A declaration

One flat list. Each tab and page comes first (`TAB`, then `PAGE`), then every page's headings and rows in the order the
menu shows them, the places worked out already (below).

| Field | |
|---|---|
| `key` | a tab's or page's id (`graphics`, `motion`); a heading's section id (`resolution`, `hdr`); a row's line in `longshot_options.ini` (never changed: `tests/test_menu_ini_keys.py`'s FROZEN), or `@` and its English label for a row with no value (`@Restart`) |
| `page`, `section` | where it is: its tab or page, and its section by its heading's key (`""` the page's top) |
| `kind` | `TAB`, `PAGE`, `HEADING`, `TOGGLE`, `CHOICE`, `SLIDER`, `BUTTON`, `LINK` (opens the page `opens`), `TEXT`, `LINE`, `BINDING` (below), `QUESTION` (the menu's own question, below) |
| `label`, `help` | keys in English, which the menu mod shows in the menu's language (below, A text); `help` is the row's help line and its tooltip |
| `lo`, `hi`, `step`, `default_value` | its range, step and a fresh options file's value |
| `choices`, `nchoices` | the texts of `lo` onwards when they never change (a toggle's Off and On); else none, and `renderer_setting_text` gives each |
| `verb` | what a button's press does, for a prompt; on a `CHOICE`, a press acts on the value chosen (Set time's Set), drawn as a button beside it |
| `confirm` | the question asked before a press acts, or a `TOGGLE` is turned on (Restart, Quit, Reset to defaults), a key; none for most rows |
| `unit` | (version 70) a `SLIDER`'s unit when its values' texts are the number and it (`"%"`, `" nits"`, `"x"`; `""` the number alone); NULL when they are texts of their own (Native, Auto): the menu mod draws a Slider with it, or a list of the texts. A system mod's slider has its format's (`GameSettingRow.unit`) |
| `flags` | `RESTART`, `PRESET_EXEMPT`, `STOPS_AT_ENDS`, `WRAPS`, `COMMIT_ON_RELEASE` (a heavy slider: set when the drag ends), `HINTS`, `GAME` (a system mod's setting the menu shows in place), `LIVE` (256: its state moves every frame, the microphone's meter, `menu::Setting::live`; the menu reads it every frame it is shown); 16 is unused (it was `CONFIRM`, which `confirm` says now) |

Against an API `SettingDecl` (`game/crates/api/src/settings/decl.rs`): `key`, `kind`, `default`, `label`, `help`,
`restart` and `preset_exempt` are the same; the section is `page` and `section`, already ordered; `shown_if` is the
state's `shown`, worked out by the renderer each time (what this PC can run, the feature that is on: rules no data
would say); a slider's format is its value's text, the renderer's.

**Every row is one of these kinds.** No row is drawn from another channel's data: what the menu drew with code of its
own is declared with the generic kinds, and the renderer answers its state, a set and a press.

| Rows | Declared as |
|---|---|
| The Controls page's grid | a `BINDING` for each control, key `bind_` and its name in the options file's `pad_`/`key_` lines (`bind_a`, `bind_move_up`), under the `bindings` heading; then `@Reset to defaults`, a `BUTTON` with its `confirm` |

The Debug tools' rows (Mark position, Teleport, the inventory...) are the cheats system mod's own settings
(`game/mods/cheats`), declared in its `mod.json` and drawn as any mod's game rows: none is the renderer's.

**A binding.** A control's inputs: two of the gamepad's, two keys and its toggle. Its state's `value` is 1 while they
are its defaults; its `text` is `pad0\tpad1\tkey0\tkey1\ttoggle`, each the input's name in English (an empty
gamepad pair: a control of the keys alone; an empty toggle: none). `renderer_setting_set(key, MKWVK_BIND(slot, code))`
binds one input (slot 0 and 1 the gamepad's, a code `lo ..= hi`; 2 and 3 the keys, a Windows virtual key; 4 the toggle,
0 or 1; code -1 clears). An input another control uses is never taken silently: `renderer_setting_text(key, value |
MKWVK_BIND_ASK)` is the question to ask first (`F7 is used by Jump.`, `""` when no other control uses it), a set of such
an input returns -3 and changes nothing, and `value | MKWVK_BIND_SWAP` is the player's Swap: each control that used the
input gets the slot's old input in its place (or loses it, when the slot had none).
`renderer_setting_text(key, MKWVK_BIND(slot, code))` names any input; `renderer_setting_press(key)` puts the control's
defaults back. The Rust side has `renderer_settings::bind::value` and `Binding::parse`, `bind::ASK` and `bind::SWAP`.

**The menu's own question.** `@ask` (`QUESTION`) is no row: it is the question the menu asks of its own (Restart
Needed when it closes with a restart-taking change waiting, Keep changes? with the Output resolution preview's
countdown). Its state is `shown` while it waits, `text` the question, `hint` a line under it, `value` the seconds left
before it answers itself (0 none); `renderer_setting_text(key, MKWVK_TEXT_CONFIRM_TITLE)` is its title and `(key, 0)`,
`(key, 1)` its answers; `renderer_setting_set(key, i)` answers (0 is Back's). The menu mod draws it over everything.

**A dialog's words.** `renderer_setting_text(key, MKWVK_TEXT_CONFIRM_TITLE)` and `MKWVK_TEXT_CONFIRM_YES` are the title and
yes of the dialog a row's `confirm` opens (Enable Debug Tools?, Reset bindings?), and `MKWVK_TEXT_SWAP_TITLE` and
`MKWVK_TEXT_SWAP_YES` a binding's question's (Binding already in use, Rebind): the old drawing's words (`""` the
presenter's own). `longshot/settings-host` gives them as `confirmTitle`, `confirmYes`, `swapTitle`, `swapYes`.

**Places and order** are the renderer's, in the declarations' order: the menu model (`gpu/vk/menu_model.h`) works out
every module's `after`, `before` and `order` once, the game's rows among them each by its own declaration's `section`
(a system mod's `SettingDecl`), so there is one place that decides. The mod draws the list as it comes.

**A text** (version 70) is a key and its values, never finished words: every text of a declaration, a state and
`renderer_setting_text`. A literal is its own key, its English (`"Off"`). A text made from a printf format is its
English, `MKWVK_TEXT_SEP` (`0x1F`), then `{"key": "%d of %d", "vars": [3, 9]}` in JSON: each value a number, a string as
it is (a device's or a monitor's name), or a text of its own (`{"key", "vars"}`: a control's name, a list of rows'
names, a paragraph), translated in turn. `gpu/vk/menu_text.h` makes them (`mtext::make`, `put`, a `Key` and an `Of` as
values); what reads a text as English (the control bridge, the bug report, a log) takes the part before the separator
(`mtext::plain`). `longshot/settings-host` gives each as `SettingsHostText` `{ key, vars }`.

**Translations and tooltips.** The menu's language comes as a code:
`renderer_setting_text("menu_language", MKWVK_TEXT_LANG_CODE)` (`"pt-BR"`; Auto worked out to the game's language). It
moves the generation on when the language changes. The menu mod shows each text in that language through
[`longshot/i18n`](../../modding/i18n.md)'s `t(text.key, text.vars)`, as any mod does: `game/mods/menu/strings/<lang>.json`,
keyed by the English text, formats included (`"%d of %d": "%d sur %d"`). `tests/test_menu_text_keys.py` checks every
key the declarations can give has a translation in every file, or is on its list of texts with none (no words, the
debug tools', not translated yet). What the engine draws itself (the start-up screen, the FPS counter, the menu frame's prompts
and the fallback menu) comes from one strings set of its own in the same format, `game/strings/<lang>.json`, built into
longshot-game (`engine_text.rs`): the renderer asks for each text through `MkwVkHost.engine_text(lang, english)`
(`i18n::engine`), the fallback menu reads it in Rust. A new text the engine draws gets a line in each of its files
(`cargo test -p longshot-game` checks every language has every text).

## The system modules: `longshot/settings-host` and `longshot/mods-host`

The menu's drawing is TypeScript; the data stays Rust, behind two schema modules that only Longshot's own system mods
may import (their permissions, `settings.host` and `mods.host`, are `system = true`: the loader refuses them for a
player's mod). Both have the same shape: `state()` is `{ channel, why, ops }` (`channel` false: read-only, `why` the
sentence to show), each change is asynchronous and its Promise carries its `call` number (every API Promise does) and
settles at the next acquire phase, a refusal is a `SettingsHostError` or `ModsHostError` `{ code, text }`, and their
events reach only the permission's holders.

- **`longshot/settings-host`** (`api::services::settings_host`, over `host_sys::renderer_settings`): `decls()`,
  `rows(keys)`, `texts(key, values)`, `set`, `press`, `putText`, a binding's `binding(key)`, `bindQuestion` and
  `bind(key, slot, input, swap)` (a key by its name); `state()` adds the generation, whether the menu is open and the vendor's upscaler that runs (`upscaler`: `dlss`, `fsr`, `xess` or null, the renderer's `HOS_OPT_UPSCALER`; the About page's trademark line goes by it, never by the Upscaler row's text);
  `changed` fires when either moves. `decls()` never waits on the renderer (its lock, the list's first build): the
  list is read on a thread of its own, `{ ready: false }` with no declaration until it is, and `changed` fires once
  it is (the menu says Loading meanwhile). Codes: `unknown_row`, `fixed`, `off_step`, `taken`, `closed`.
- **`longshot/mods-host`** (`api::services::mods_host`, over the host part `ModsTabHost` that `longshot-game`'s
  `mods_host` gives): `tab()` (every mod with its page, the list's lines, keybinds, commands, HUD roots, the cheats the
  folders bring, the permission prompt), `setMods([{ id, on }])`, `edit(op, args)` (`move`, `accept`, `restart`,
  `setting`, `permission`, `command`, `hud`, `answer`, `cheat`, `reloadMap`) and `restartToApply()` (always posted);
  events `profileChanged { codeChanged }` and `stateChanged { channel }`. A safe start is read-only
  (`Started without mods (safe start)`). Codes: `read_only`, `closed`, `unknown_mod`, `refused`, `bad_edit`. The
  modtool's Get mods adds `search`, `details`, `installed`, `install`, `update`, `remove`, `requestTrust` and the
  `progress` and `done` events to this module later.

## The menu system mod

`system/menu` (`game/mods/menu`, a TypeScript folder as `Longshot.exe mod init` makes one) reads the declarations
once a generation, in a frame of its own, and the shown page's rows and the questions in one `rows` call (one hold of
the renderer's menu lock) only when something may have changed them: a change it made settled, the menu opened, the
generation moved on (`changed`), or a quarter of a second of game time passed (a change it did not make: a key, an
effect's GPU time). The shown page's `LIVE` rows (the mic meter) are read every frame, alone in that frame's one call,
and only their lines drawn again. An open menu nothing changes costs nothing a frame: no call, no render, no UI op. A read that finds a row as
it was keeps its object, so only a changed row's line is drawn again (memo); `longshot/i18n` keeps each text's lookup
until the language changes.
A tab or page switched to keeps the page before whole for a frame, then is drawn whole, never with rows missing. It
draws one
`SettingsPage`: `Tabs` and a `Tab` for each tab, a `Section` for each heading, and for each row shown a `Toggle`,
`Choice`, `Slider`, `Button` (a link's too, which opens its page with a Back button), `TextInput` or `Text`, each input's
`focusKey` the row's key. A slider whose value's text is its number and a unit is a `Slider` with that `unit`; one with
texts of its own (Native, Auto) is a `Choice` of them. A `CHOICE` with a `verb` is the `Choice` and a `Button` on a
line. A `BINDING` is a line of its label, a `Choice` for each gamepad input, a `Keybind` for each key, a `Toggle` for its
toggle and a Reset button; an input another control uses asks its question first, Swap (chosen first) or Cancel. A row
with a `confirm` asks it first in the page's stead. The Mods tab's body is a `Slot` named `mods`.

Its tests (`Longshot.exe mod test game/mods/menu`, run by `cargo test -p modtool` too) are the parity with the C++
menu: `test/menu_rows.json` (written by `tests/test_settings_decls.py --write`) declared whole,
each tab and page checked for every row and heading, in order, its label, its input and its focus keys; and the texts in
the renderer's language, the values, the questions and the bindings.

## The Mods tab system mod

`system/mods-tab` (`game/mods/mods-tab`, TypeScript) draws the Mods tab in the menu's `mods` slot. Its texts are the
old C++ Mods tab's and the loader's. Its pages:

- **The list**: Reload the map, Restart now (`restartToApply`; "Build, then start" with the builder's channel), each mod
  a line (its name opens its page, a `Toggle` its switch; Off for a mod running mods need asks once, Off again within
  5 s turns it off; a mod picked up to move shows Move up, Move down and Put down, Back puts it down), the cheats of no
  mod's, Across mods (Keybinds, Commands, HUD layout) and, in a safe start, "Started without mods (safe start)" with
  nothing to press.
- **A mod's page**: its switch, its code's warning and Accept, Permissions (each optional one a `Toggle`), its settings
  as inputs, its cheats (a data cheat a `Toggle`), About, Start again, Move in the list.
- **Keybinds** (a mod's keybind setting rebound in place, a `Keybind`), **Commands** (a command with arguments opens a
  page of them, then Run), **HUD layout**, and **the permission prompt** over every page while one waits (Allow, Deny;
  Back denies).

Each page but the list has a Back button (`@back`, focused first); Back up a page focuses the line that opened it.

The tab is mounted at the start, so the list's first drawing, spread a part a frame, is done before the menu shows it.
A change heard (`profileChanged`, `stateChanged`) is read once at the next frame and shared with the tab before: what
did not change keeps its objects, so a read that changed nothing draws nothing and a mod's line (memo) is drawn again
only when its own row changed. Its words are looked up once a language.

- **A mod's page** also shows, when the mod draws its own settings page, that page in place (`ModPage`), and its
  **screen effects**, each a `Toggle` of the player's switch: the renderer's `@fx:<mod id>` row, read-only but for that
  switch (no declaration: they come and go as the mod runs; its state's text a line an effect: its point, the mod's switch,
  the player's, its state, its GPU microseconds a frame; its hint each one's why; `renderer_setting_set(key, i * 2 + on)`
  the player's switch), which `longshot/mods-host` gives as the page's `effects` and `edit("effect", ...)` sets.

Not on it yet: a mod's debug page opened from the tab (its key in play opens it).

## Hosting: the menu's frame

The Insert menu hosts `system/menu`'s settings page as its body, on the mods' UI (UI: `vk_menu.cpp` `menu_host_draw`
asks `vk_ui.cpp` `ui_host`; the page takes the menu's input itself, `ui_tick`): the renderer draws no row of its own.
`ui_tick` asks for the page too, at the first tick with the menu open (`menu_host_ask`, at the same rects,
`host_rects`), so it is laid out before the menu is first drawn: a headless run draws the menu only into a shot.
While `system/menu` or `system/mods-tab` does not run (the script engine or a script did not start, or its faults stopped it), the UI thread hosts
the fallback's page in `system/menu`'s place (`game_ui::core::Host`'s `fallback`, set by `longshot-game/src/ui.rs`):
engine code, no mod (`longshot-game/src/menu_fallback.rs`, its tree `engine:menu-fallback`, committed with
`Services::engine_ui_commit`, never in the mods' list), with what happened (it did not start, or it stopped after N
faults and the last one's reason, from the loader's row), Resume, Restart the menu (when it stopped: `Edit::Restart`),
Output resolution, Turn mods off (then Restart now) and Quit (asked first). Never the normal path: a built-in mod the
runtime stops after its faults starts again by itself once a session, 5 s later (the loader's `SYSTEM_RESTART_NS`),
so the fallback stays only when it faults out again. The menu keeps its frame (the dimmed game, the banner with the logo
and the version, the help box, the prompts); the page's top `Tabs` have their titles drawn on the menu's banner; Back
goes to its `@no` or `@back` control (else the menu closes, after the restart question when a change waits for one),
and Enter on an `@close` control closes the menu. A permission prompt opens the menu for the Mods tab system mod to show it
(`MkwVkHost.mods_state`); a mod's debug page key and a mod's keys closing its window come from `MkwVkHost.mod_keys`.
ReShade's before-and-after comparison is still the renderer's own view (`gpu/vk/menu/reshade.cpp`).

## Where it stands

The declarations are complete, and the TS menu and Mods tab are the only drawing of the menu, with the menu's own
question, the old dialogs' words, the screen effects and the generic primitives the rows wanted (onReset, a Slider's own
texts, commitOnRelease, multiline, a pad Keybind, Compare, ModPage, a docked passInput Window), and the mouse on the
hosted page. Still to do: ReShade's comparison through Compare; a debug page opened from the tab; the Command palette
and Compact menu keys (their rows are hidden, their lines kept, until the mods open the Commands page and the tune strip
from play).
