# Mods' UI: the channel, for contributors

How a script mod's UI gets from its script to the screen and back (the Modding API spec, section 11; plan M4, piece 7).
This page is for people working on Longshot: the host's side (`host/modapi/ui.c`, `ui.h`), the renderer's
(`gpu/vk/vk_modui.cpp`, `gpu/vk/modui_layout.cpp`) and the contract between them and the JavaScript side (the module
`longshot/ui`, its reconciler, `longshot/ui/jsx-runtime`, the elements and hooks), which is written against this page.
The renderer's rules are [design.md, section 14](../dev/reference/architecture.md#mod-ui-in-the-renderer).

```
 mod's runtime (QuickJS)            host (main thread, acquire phase)          renderer (the thread that presents)
 ┌────────────────────────┐ commit  ┌──────────────────────────────┐ snapshot ┌──────────────────────────────┐
 │ components + reconciler│ ──────▶ │ validate, cap, apply (arena  │ ───────▶ │ layout (flex subset), draw   │
 │ (longshot/ui, JS)      │         │ per mod), compose across     │ pointer  │ (the Insert menu's look),    │
 │                        │ ◀────── │ mods, one immutable snapshot │ ◀─────── │ focus, controller, mouse,    │
 └────────────────────────┘ events  └──────────────────────────────┘  events  │ text entry, scrolling        │
                                                                              └──────────────────────────────┘
```

A mod never gets ImGui, a Vulkan handle, a font atlas or a pixel: it sends plain data and gets events.

## The channel

### From the mod: one batch a frame

The reconciler commits at most one batch a frame: an array of ops, plain JSON-like data. The host applies a batch whole or
not at all: it is applied op by op with an undo journal, and the first op that breaks a rule (or a cap) rolls the whole
batch back. **A refused batch is a fault** (`modrt_fault`, "fault in longshot/ui commit: op 3 (insert): ..."), counted
like a thrown error: three in a minute stop the mod.

| Op | Does |
|---|---|
| `["create", id, type, props]` | a node of an element (the table below), its props (`null` for none) |
| `["set", id, props]` | the props given replace the node's; a prop set to `null` is taken off |
| `["text", id, string]` | a Text's text |
| `["insert", parentId, id, beforeId \| 0]` | the node made (or moved to be) a child of parent, before `beforeId` (0: last) |
| `["remove", id]` | the node and its subtree gone (unmounted first if mounted) |
| `["reset"]` | every node of the mod's gone, as `remove` of each root: the reconciler starts a resync with it (after a refused batch, or a flush an interrupt or out-of-memory cut short, whose commit it may never have seen answered) |
| `["mount", id, surface, opts]` | a root on a surface: `"hud"`, `"world"`, `"window"`, `"settings"` or `"slot"` (below) |
| `["unmount", id]` | off its surface (the node stays: the reconciler removes it) |
| `["slot", id, name \| null]` | the node is an extension point other mods may fill, by name (null: no longer) |

Node ids are integers from 1 to 2^31 - 1, the reconciler's, unique in the mod. An id removed in a batch can be used again
only in a later batch: the commit that removed it returning is the host's ack.

Event handlers are never sent: the reconciler sends `"onPress": true` for a handler it holds (and `false` or `null` when
it no longer does), and keeps the functions itself.

### To the mod: events at its next frame

The renderer posts events as the player acts; the host hands each mod its own at the next frame phase, before the
`frame` event, in the order they came, as `[nodeId, eventName, payload]`:

| Event | Comes from | Payload |
|---|---|---|
| `press` | Button (`onPress`); a List's item chosen with confirm | null; a List: the item's index |
| `change` | Toggle (bool), Choice (the option's index), Slider (number), TextInput (its text, as typed), Keybind (the key's name: `"F6"`, `"A"`, `"Num1"`), List (the item's index, as the selection moves), Tabs (the tab's index) | the value |
| `submit` | TextInput (`onSubmit`): Enter or the controller's confirm | the text |
| `focus`, `blur` | inputs with `onFocus` / `onBlur` | null |
| `close` | a window closed by the player (its close box, Esc, the controller's back): a notice, after the fact | null |
| `layout` | any node with `onLayout`: its laid-out size, when it changes | `{width, height}` (virtual px) |

A node gets an event only when it asked for it (its `on*` prop). The renderer never changes a value itself (the value
shown is the mod's until it sends another): a Toggle pressed is a `change` with the new value, which the reconciler gives
to the component, which sets the prop. A text field's text while it is typed into is the one exception: it is shown at
once and sent as `change` events; Esc puts it back as it was (with a last `change`). A window the player closes is hidden
by the renderer at once (before any round trip), and the host marks its mount closed when the event reaches it (not in
the snapshot, and no event of its nodes after the `close`, in the order they came; a second `close` is dropped), whatever
the mod does with `close`: a mod cannot keep a window open, and mounting it again opens it again. The reconciler marks its
handle closed before the Window's `onClose` runs.

At most 256 events wait for the next frame, all mods together; more are dropped and the log says how many.

### The host's entry points

- `modui_commit_json(m, text, len, why, cap)` (`host/modapi/ui.h`): a batch as JSON text. The script's side is
  `modui_js_define(m, obj)`, which puts three functions on an object of the mod's context (the native part of
  `longshot/ui`, [Modules implemented in JavaScript](api-schema.md#modules-implemented-in-javascript)):
  - `commit(ops)`: ops an array (or its JSON text); `true` when applied, `false` when refused (a fault; the log says why).
    The array is turned into JSON text by the engine's own `JSON.stringify` and read by the host's strict reader
    (`host/mod_json.c`: UTF-8 checked, no key twice, 64 deep): one reader the host already trusts for untrusted text, one
    size that bounds everything (1 MiB a batch), and the script's getters (`toJSON`) run once, inside the callback's
    budget, not at arbitrary points of a walk in C.
  - `onEvents(fn)`: `fn([[nodeId, eventName, payload], ...])` once a frame with the frame's events, under the callback
    budget (a throw is a fault, as any callback's).
  - `requestFlush(fn)`: `fn()` once, at the end of this frame's update round (`modui_update_end`, after the `update`
    event's listeners and before the frame's writes are made and `modui_frame_end` builds the snapshot), under the
    callback budget. Asked again before then, the newest `fn` is called, still once; asked while `fn` runs (an effect
    that sets state), it is the next frame's. The reconciler commits one batch a frame this way; the fake game does the
    same (`lib/prelude.js`).
- `modrt_ui_set_event_sink(m, sink, user)`: the C callback that gets a mod's events, for a JS side written in C.

**Not wired yet:** the UI's permissions (`ui.hud`, `ui.window`, `ui.settings`, spec 12.4) are not checked until the
schema has them, and the settings registry (`native.settings`, which `useSetting` needs) comes with the settings
service: until then `useSetting` throws `NotAvailableError` in the game (the fake game has one).

## The caps

Checked by the host before anything is kept; a batch over one is refused whole (a fault). Values to be tuned
(`host/modapi/ui.h`):

| Cap | Value |
|---|---|
| nodes a mod has | 2,000 |
| ops in a batch | 8,192 (4 a node and some: a whole tree, made, given its text, inserted and mounted, fits one batch) |
| a batch's JSON text | 1 MiB |
| a Text's text, a TextInput's value | 4 KiB |
| one node's props | 8 KiB (their strings' bytes and 16 for each prop given) |
| a tree's depth | 64 (also the depth composed across slots: deeper is not shown, and logged once) |
| windows a mod has mounted | 4 |
| HUD roots a mod has mounted | 8 |
| World roots a mod has mounted | 64 |
| the settings page | 1 a mod |
| roots a mod has in slots | 16 |
| slots a mod declares | 64 |

The nodes are the spec's 12.6, 2,000 elements a mod (the Text nodes of strings count). A whole tree still has to fit
the batch's 1 MiB of JSON: 2,000 nodes with long texts may not, and that batch is refused (the reconciler does not split
one yet).

## The elements and their props

The closed list (spec 11.4). An element given a prop it does not take is refused, as is a value of the wrong kind or out
of range. Sizes are virtual px of a 1920x1080 screen (below). Style is tokens, not CSS.

Every element but the surfaces takes `width`, `height` (0 to 8192), `grow` (true, or 0 to 64: its share of the free room
along its parent's axis) and `onLayout`.

| Element | Its own props | Children | Drawn as (the Insert menu's look) |
|---|---|---|---|
| `Row` | `gap`, `padding`, `align`, `justify`, `wrap`, `outline` | any | children across; `align` default center |
| `Column` | `gap`, `padding`, `align`, `justify`, `wrap`, `outline` | any | children down; `align` default stretch |
| `Stack` | `gap`, `padding`, `align` (across), `justify` (down), `outline` | any | children over each other |
| `Grid` | `columns` (1 to 32, default 2), `gap`, `padding`, `align`, `outline` | any | cells of equal width, rows as tall as their tallest |
| `Scroll` | `gap`, `padding`, `align`, `justify`, `outline` | any | a column that scrolls (the wheel; the focus kept in view) |
| `Spacer` | `size` (its length along the axis, 0 to 4096) | none | nothing; with no size it grows |
| `Divider` | `color` | none | a fine line across its parent |
| `Tabs` | `selected` (index), `gap`, `padding`, `align`, `onChange` | `Tab` only | a strip of the tabs' titles, the one shown in gold |
| `Tab` | `title`, `gap`, `padding`, `align`, `justify` | any (inside `Tabs`) | a column |
| `Section` | `title`, `color`, `gap`, `padding`, `align`, `justify`, `outline` | any | a titled column (the title in the accent colour, a line under it) |
| `Text` | `color`, `size`, `weight`, `outline`, `wrap` (default true); its text by the `text` op | none | the menu's font |
| `Image` | `src` (a file of the mod's) | none | **not yet**: its place, empty |
| `Icon` | `name`, `color`, `size` | none | **not yet**: a mark in its place |
| `Badge` | `color`, `padding`, `outline` | its label | a pill, its text small |
| `Progress` | `value`, `max` (default 1), `color` | none | a track and its fill |
| `ButtonPrompt` | `action` (`"confirm"`, `"back"`, `"updown"`, `"leftright"`, `"tabs"`, `"key"`), `key` | none | the player's own controller's glyph, or a key cap |
| `Canvas` | (its size) | none | **not yet**: its draw list (spec 11.2) is a later piece; it keeps its place |
| `Button` | `padding`, `disabled`, `help`, `focusKey`, `autoFocus`, `onPress`, `onFocus`, `onBlur` | its label | the menu's button, gold when focused |
| `Toggle` | `label`, `value` (bool), `disabled`, `help`, `focusKey`, `autoFocus`, `onChange`, `onFocus`, `onBlur` | none | the menu's row: name cell, Off / On halves |
| `Choice` | `label`, `options` (at most 64 texts of 128 bytes), `value` (index), and the input props | none | the menu's row with arrows |
| `Slider` | `label`, `value`, `min`, `max`, `step`, `unit`, and the input props | none | the menu's slider cell |
| `TextInput` | `label`, `value` (4 KiB), `placeholder`, `maxLength`, `onSubmit`, and the input props | none | the menu's text cell, a caret while typed into |
| `Keybind` | `label`, `value` (a key's name), and the input props | none | a key cap; "Press a key" while it waits |
| `List` | `selected` (index), `gap`, `padding`, `align`, `onPress`, `onChange`, the input props | its items | a column that scrolls, each item focusable |
| `Hud` | `region`, `anchor`, `margin`, `gap`, `padding`, `align`, `justify`, `outline` | any | (mounted on the HUD) |
| `Window` | `id`, `title`, `width`, `height`, `gap`, `padding`, `align`, `justify`, `onClose` | any | (mounted as a window) |
| `SettingsPage` | `gap`, `padding`, `align`, `justify` | any | (mounted as the settings page) |
| `World` | `at` (`{x, y, z}`, metres, each within 1e6 of the origin; or `{actor: {id, generation}}`, an Actor handle's), `offset` (`{x, y, z}`, metres, each -100 to 100), `maxDistance` (0.5 to 1000 m, default 30), `fade` (0 to 1000 m, default a fifth of maxDistance), `occlude` (`"hide"`, the default, `"fade"` or `"none"`; `true` is `"hide"`, `false` `"none"`), `gap`, `padding`, `align` (default center), `justify`, `outline` | any | (mounted on the World surface) |

"The input props": `disabled`, `help` (shown in the help box while it has the focus, 1 KiB), `focusKey`, `autoFocus`,
`onFocus`, `onBlur` (and `onChange` where it has a value).

Values: `align` is `"start"`, `"center"`, `"end"` or `"stretch"` (the children across the container's axis);
`justify` is `"start"`, `"center"`, `"end"`, `"between"` or `"around"` (along it); `padding` is a number, `[vertical,
horizontal]` or `[top, right, bottom, left]`, 0 to 512; `gap` 0 to 512; `color` is `"accent"`, `"muted"`, `"danger"`,
`"ink"` or `"#rrggbb"`; a Text's `size` is `"small"`, `"body"`, `"large"`, `"title"` or 8 to 96; `weight` is
`"regular"` or `"bold"`.

### Layout

A flexbox subset (`gpu/vk/modui_layout.cpp`): a container lays its children along its axis (across for `Row`, `Button`
and `Badge`; down for the rest), each at its measured size; `grow` shares out the free room; a row too wide takes the
room back from what has no width of its own, so its text wraps; a column too tall (a window's body, the settings page)
takes it back from its `Scroll` and `List` children first; `wrap` breaks a row (or a column) into lines; `justify` places
what is left along the axis, `align` across it (stretch by default in a column, centre in a row).

The defaults are the Insert menu's at 1080 lines: text 27 px (small 21, large 32, title 36), an input's row 60 px high,
12 px between children, a window 720 px wide with 24 px of padding and a 54 px title bar. An unstyled mod looks like part
of the menu.

The layout runs on the thread that presents, under its lock, so its cost is bounded: each (node, room) is measured once
(`modui::MeasureMemo`; a Row too wide asks its children again at a narrower room, which without it cost 2^depth calls),
and the measures are kept across presents while the snapshot, the text's scale and the tabs shown are the same. A
present with nothing changed only places the tree, one walk.

### Sizes: the 1920x1080 virtual space

Every size is in virtual px of a 1920x1080 screen, scaled to the window by its shorter side (`screen_for`): on a 16:9
window exactly, on an ultrawide one the virtual screen is wider than 1920 (its height 1080) and the HUD reaches the
screen's edges, as `host/hos_wide_ui.c` places the game's HUD; with the Insert menu's HUD layout row at Middle 16:9 it keeps
to the middle 1920x1080. On a narrower screen it is taller than 1080.

## Surfaces

| Surface | Mounted with | Opts | Shown |
|---|---|---|---|
| HUD | `["mount", id, "hud", opts]` | `region` (`"top-left"`, `"top"`, `"top-right"`, `"left"`, `"center"`, `"right"`, `"bottom-left"`, `"bottom"`, `"bottom-right"`; default top-left), `anchor` (`"start"`, `"center"`, `"end"`: its place across the region; default the region's side), `margin` (from the screen's edges, default 32) | over the game, under the Insert menu; never takes input |
| Window | `["mount", id, "window", opts]` | `id` (required, unique among the mod's windows; or the Window's `id`), `title` (or the Window's), `focus` (default false; true: it takes the focus each time it opens) | floating over the game; the game draws its title bar (its title and the mod's id) and its close box |
| World | `["mount", id, "world", opts]` | `at`, `offset`, `maxDistance`, `fade`, `occlude` as the World element's props (opts over props); a root that is no World needs `at` here | over the game's picture, under the HUD, centred above its point; never takes input |
| Settings page | `["mount", id, "settings"]` | none | inside the mod's page of the Mods tab |
| Slot | `["mount", id, "slot", opts]` | `mod` (the owning mod's id), `name` (its slot) | inside another mod's (or its own) tree |

A mount needs its surface's permission (`ui.hud` for the HUD and World, `ui.window`, `ui.settings`; a slot any one of them): the host
refuses the batch without it, naming the permission (`host/modapi/ui.c`), after the reconciler has thrown
`PermissionError` at the `mount()` call. A mounted settings page is drawn by the Mods tab
(`modui_draw_settings`, focused: its controls take the menu's keys through `modui_settings_input`).

A root is the surface's own element (`Hud`, `World`, `Window`, `SettingsPage`) or any element that is not a surface; a slot's root
is never a surface. A root has no parent; a node in a tree is not mounted.

**The HUD's regions.** The screen inside the margin is a 3x3 grid; each region is one cell. The roots in a region stack
in load order (each mod's in the order mounted), from the top in the top row, from the middle in the middle row, from the
bottom in the bottom row, never over each other, each no wider than its cell; what passes its cell is cut.

**World roots.** Each frame, at the acquire phase on the main thread after the update round, the host places each running
mod's World roots (`host/modapi/ui.c` `world_resolve`): its point is `at` (an actor's position as the actor service read
it this frame, `host/modapi/actors.c` `modrt_actor_position`) plus `offset`, projected through the view the game
recorded for the frame (`host/modapi/camera.c` `modrt_camera_project`: the game's own view matrix, its projection's
vertical angle and the picture's ratio; docs/dev/reference/camera.md). The root's surface in the snapshot carries the
result: `fx`, `fy` (fractions of the picture), `depth`, `alpha`, `visible` (0 behind the camera, off the picture with a
margin of a tenth across and a fifth below, past `maxDistance`, its actor gone, no view). The renderer never reads the
game: it places the root centred above `(fx, fy)` of the picture as the present fits it in the window
(`gpu/vk/modui_layout.h` `picture_rect`, `world_place`), farther roots first, faded by `alpha`, never focusable. When
only those points moved, the snapshot is built again with the same trees (`MkwVkUiSnapshot.layout` unchanged: the
renderer keeps what it measured); with nothing moved no snapshot is built.

The surface carries `occlude` too (`MKWVK_UI_OCCLUDE_HIDE`, `_FADE`, `_NONE`; snapshot version 3). For each visible
root whose `occlude` is not `none`, the renderer copies five depth texels around `(fx, fy)` out of the frame's scene
depth at its gameplay upscale. It reads the copy back a frame or more later, never waiting for the GPU, turns each tap
into a distance through the scene's own projection, and compares that with `depth`
([architecture](../dev/reference/architecture.md#mod-ui-in-the-renderer), rule 5). The share of taps the scene does not
hide scales the root's alpha: all of it for `hide`, from a floor of 0.3 for `fade`. It eases over about 0.1 s, and a new
root starts at 0 until its first copy is read. When a root goes behind the scene (under half its taps shown) or comes
out, the renderer posts `MKWVK_UI_EVENT_OCCLUDED` for its root (bool). The host keeps that for the `mods: world:` line's
`occluded` count and never passes it to the mod.

**Windows.** A window takes input only while it has the focus, and it has the focus only when the player clicked it or its
mod mounted it with `focus: true` (it takes it at each opening): opening never takes the input from the game, its menus or
the title screen. While one has it the game gets no input (option 1), the mouse is let go (`vk_menu.cpp` tells the window's
thread, WM_APP + 8, for the menu and the mod windows together: one place, so the two never disagree), and its keys are
taken before the menu sees them: Up, Down, Left, Right (and the D-pad) move between its controls by their places, Tab and
Shift+Tab in reading order, Left and Right change a Choice, a Slider or a Toggle, Enter (the button A is bound to) presses,
Esc (B's, a right click on it, the close box) closes it, and the shoulder buttons move the focus between the mod windows
open. A click outside every window gives the input back to the game (the windows stay open, dimmed). F1, Insert and the
controller's menu button still open the Insert menu, which is always on top and then has every input.

The mouse (`modui_tick`, before anything else): the windows are drawn where `modui::window_frame` places them (a cascade
place kept from each window's first opening, so a window brought to the front does not move), and a click is tested with
`modui::window_at` against them, front first: the close box (the title bar's height square at its right end) closes that
window whether it has the focus or not, anywhere else on a window gives it the focus, and outside every window takes the
focus away. While no window has the focus the mouse is the game's (captured in play), so the renderer tells the window's
thread where the windows are (`MKWVK_UI_RECT_MSG`, WM_APP + 13, `gpu/vk/vk_api.h`: fractions of the window, when they
change, none while the Insert menu is open); a click there, when the mouse is free, is published to the renderer
(`host/display.c`, `host/posix/display_sdl.c`) instead of capturing the mouse or reaching the game's own menu.

**The settings page.** `modui_draw_settings` draws a mod's page in an area of the Mods tab, scrolled; `modui_has_settings`
says whether it has one. **Not wired yet:** the Mods tab is being reworked on its own branch, so the call from its page
area (and the page's keys) is left to that branch (a TODO in `gpu/vk/vk_modui.h`).

## Slots: mods' UI composed

A mod declares an extension point with `["slot", id, "name"]` on a container (or a Button or Badge) of its tree. Any mod
(itself too) fills it with `["mount", root, "slot", {"mod": "owner.id", "name": "name"}]`. In the snapshot the filled
slot's children are its own, then the fillers' roots: the mods in load order, each mod's in the order it mounted them.
The roots keep their own mod: their events go to the mod that filled the slot, not to the slot's owner.

A slot that no running mod declares shows nothing (the root waits for it); a mod that stops takes its roots out of every
slot, and its slots' fillers wait again. Each root is mounted once, so no root can be in two places, and the depth of the
composed tree is held to 64.

## The snapshot, and the handoff

At the end of each acquire phase (`host/modapi/loader.c` on_update, after the reap), when anything changed, the host
builds one snapshot (`gpu/vk/modui_snapshot.h`) into one block: every mounted tree, the slots filled, the mods in load
order, every string. It never changes after that. It is published with an atomic exchange; the renderer takes it with
`MkwVkHost.ui_snapshot` (version 38) once a present and reads it until its next call; the older one goes back on a
lock-free stack and is freed at the next build. With no mod UI there is no snapshot and the call is one relaxed load
that returns NULL.

Events come back through `MkwVkHost.ui_post`: copied into a queue of 256 under a short spin lock, delivered at the next
frame to the mod that owns the node (by its UI's serial: a mod gone meanwhile gets nothing).

## Where it is wired

| Where | What |
|---|---|
| `host/modapi/runtime.c` `modrt_destroy` | the mod's UI given back first (`modui_mod_gone`) |
| `host/modapi/loader.c` `on_frame`, `on_update` | the events delivered before the frame event; the mods' `requestFlush` functions after the update event's listeners (`modui_update_end`); the snapshot built after the reap |
| `host/rx_backend.c` `vk_host` | `modui_host_snapshot`, `modui_host_post` (version 38's additions to MkwVkHost, right after the Mods tab's and the code mods' 36 and 37; version 39's script mod pages and 40's texture packs follow them) |
| `gpu/vk/vk_menu.cpp` `menu_tick` | `modui_tick()` first: the snapshot, a focused window's input |
| `gpu/vk/vk_menu.cpp` `menu_record` | `modui_draw` under the menu; no ImGui frame for it when nothing is shown |
| `gpu/vk/vk_replay.cpp` option 1 | the game's input held back while a mod window has the focus |

The checks: `tests/test_modui.py` (the host's side, built alone, and the wiring in the source),
`tests/test_modui_layout.py` (the layout on synthetic trees).

## Not yet

- `Image`, `Icon`: their places are kept and drawn empty; decoding the mod's PNGs (host-side, size capped) and the icon
  set come later.
- `Canvas`: its place is kept; its draw list (`text`, `rect`, `line`, `circle`, `path`, `image`, `clip`, `measure`, spec
  11.2) is a later piece.
- `World` is depth-tested at its point only (`occlude`), not drawn inside the scene, and has no `billboard` choice or
  size in metres: it is drawn over the picture at a size of its own. Both wait for the world layer.
- The HUD is not hidden yet when the game hides its own HUD: nothing tells the renderer so yet.
- The settings page in the Mods tab, and its keys (above); `<SettingRow>` (spec 11.5) is the JS side's with the
  settings registry.
- The UI's permissions, and the settings registry (above).
