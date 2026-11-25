# Mods' UI: the channel, for contributors

How a script mod's UI gets from its script to the screen and back (the Modding API spec, section 11).
This page is for people working on Longshot: the game side's (`api::services::ui`, `game/crates/api/src/services/ui/`), the renderer's
(`gpu/vk/vk_modui.cpp`, `gpu/vk/modui_layout.cpp`) and the contract between them and the JavaScript side (the module
`longshot/ui`, its reconciler, `longshot/ui/jsx-runtime`, the elements and hooks), which is written against this page.
The renderer's rules are [architecture: mod UI in the renderer](../dev/reference/architecture.md#mod-ui-in-the-renderer).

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
batch back. **A refused batch is a fault** (`CallHost::fault`, "fault in longshot/ui commit: op 3 (insert): ..."), counted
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
| `["draw", id, commands]` | a Canvas's draw list, whole (`[]`: nothing): [Canvas](#canvas) below |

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
| `close` | a window or a debug page closed by the player (its close box, Esc, the controller's back, a right click, a key its mod binds): a notice, after the fact | null |
| `open` | a debug page opened by the player (its Debug line in the Mods tab, or its key): the renderer posts `MKWVK_UI_EVENT_OPEN` on its node (`MkwVkUiSurface.node`), the host opens it (one notice; on anything else, no event) | null |
| `layout` | any node with `onLayout`: its laid-out size, when it changes | `{width, height}` (virtual px) |
| `move` | a Window with `onMove`, dropped where the player dragged it by its title bar (once, as the drag ends) | `{x, y}`: its frame's top-left as drawn, kept on the screen (virtual px) |
| `resize` | a `resizable` Window with `onResize`, resized by the player by its corner (once, as the drag ends) | `{width, height}`: its width and its body's height (the `height` prop's) |
| `pointer` | a Canvas with `onPointer`, while the pointer is over it and its window has the input: `"move"` (at most 30 a second, and only a frame's last reaches the mod), `"down"` and `"up"` of the left button (each after the move it was at), `"leave"` as it goes off it, the window loses the input or the menu opens | `{x, y, kind}`: in the canvas's own virtual px |

A node gets an event only when it asked for it (its `on*` prop). The renderer never changes a value itself (the value
shown is the mod's until it sends another): a Toggle pressed is a `change` with the new value, which the reconciler gives
to the component, which sets the prop. A text field's text while it is typed into is the one exception: it is shown at
once and sent as `change` events; Esc puts it back as it was (with a last `change`). So is a window's place or size while
the player drags or resizes it: the renderer keeps where it was dropped, and its size, until the mod gives other `x`, `y`,
`width` or `height` props (it hears `move` and `resize` to keep them). A window the player closes is hidden
by the renderer at once (before any round trip), and the host marks its mount closed when the event reaches it (not in
the snapshot, and no event of its nodes after the `close`, in the order they came; a second `close` is dropped), whatever
the mod does with `close`: a mod cannot keep a window open, and mounting it again opens it again. The reconciler marks its
handle closed before the Window's `onClose` runs. A debug page is the same both ways: mounted closed, opened by `open`
and closed by `close`, a notice each, nothing from its nodes while it is closed; the reconciler's handle says open or
closed before `onOpen` or `onClose` runs, and keeps it mounted.

At most 256 events wait for the next frame, all mods together; more are dropped and the log says how many.

### The host's entry points

- `Services::ui_commit_text(main, id, grants, text)` (`api::services::ui`): a batch as JSON text. The script's side is
  three members of `script::natives`' `Ui` group, the native part of `longshot/ui`
  ([Modules implemented in JavaScript](api-schema.md#modules-implemented-in-javascript)):
  - `commit(ops)`: ops an array (or its JSON text); `true` when applied, `false` when refused (a fault; the log says why).
    The array is turned into JSON text by the engine's own `JSON.stringify` and read by the game's strict reader
    (`api::json`, `mod.json`'s rules: UTF-8 checked, no key twice, 64 deep): one reader the game already trusts for untrusted text, one
    size that bounds everything (1 MiB a batch), and the script's getters (`toJSON`) run once, inside the callback's
    budget, not at arbitrary points of a walk over the value.
  - `onEvents(fn)`: `fn([[nodeId, eventName, payload], ...])` once a frame with the frame's events, under the callback
    budget (a throw is a fault, as any callback's); `onEvents(null)` lets it go.
  - `requestFlush(fn)`: `fn()` once, at the end of this frame's update round (`ui_update_end`, after the together step
    and before the frame's writes are made and `ui_frame_end` builds the snapshot), under the
    callback budget. Asked again before then, the newest `fn` is called, still once; asked while `fn` runs (an effect
    that sets state), it is the next frame's. The reconciler commits one batch a frame this way; the fake game does the
    same (`lib/prelude.js`).
- `ModApi::ui_commit(ops)`: the same batch from a native system mod, checked against its grants.

`script::natives` (`define_settings`) also gives the reconciler `native.settings` (`longshot/settings`' `get` and `set`, and
`onChange` over its `changed` event), which `useSetting` reads; a build without it makes `useSetting` throw
`NotAvailableError`.

## The caps

Checked by the host before anything is kept; a batch over one is refused whole (a fault). Values to be tuned
(`api::services::ui`'s constants):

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
| a Canvas's commands | 10,000 (the spec's 11.6) |
| a mod's canvases' commands together | 20,000 (its live canvases: a reset that sends them again counts them once) |
| a path's points; a canvas's paths' points | 1,024; 40,000 |
| a text command's bytes; a canvas's texts' | 1 KiB; 64 KiB |
| clips inside each other | 16 |
| image files a mod shows at once | 64 (refused past it) |
| an image: its file, a side, decoded | 4 MiB, 2,048 px, 4 MiB (failed past them: not refused) |
| a mod's images decoded together | 16 MiB (the spec's 11.6; the image that would pass it fails) |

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
| `Scroll` | `gap`, `padding`, `align`, `justify`, `outline`, `follow` (`"none"`, `"end"`: kept at its end while it is there, `MKWVK_UI_FLAG_FOLLOW_END`), `selected` (a child's index: scrolled into view, the least scroll that shows it whole, each time it changes; `MKWVK_UI_FLAG_HAS_SELECTED`, `modui::reveal_delta`) | any | a column that scrolls in its content rect, inside its padding (the wheel; the focus kept in view) |
| `Spacer` | `size` (its length along the axis, 0 to 4096) | none | nothing; with no size it grows |
| `Divider` | `color` | none | a fine line across its parent |
| `Tabs` | `selected` (index), `gap`, `padding`, `align`, `onChange` | `Tab` only | a strip of the tabs' titles, the one shown in gold |
| `Tab` | `title`, `gap`, `padding`, `align`, `justify` | any (inside `Tabs`) | a column |
| `Section` | `title`, `color`, `gap`, `padding`, `align`, `justify`, `outline` | any | a titled column (the title in the accent colour, a line under it) |
| `Text` | `color`, `size`, `weight`, `outline`, `wrap` (default true, but false for a `Button`'s or `Badge`'s label: one line, cut with an ellipsis past its box), `textAlign` (`"start"`, `"center"`, `"end"`: its lines across its box, `MkwVkUiNode.text_align`); its text by the `text` op | none | the menu's font |
| `Image` | `src` (a PNG of the mod's folder), `fit` (`"contain"`, `"cover"`, `"fill"`, `"none"`), `tint` (a colour) | none | its picture ([Images](#images)); its place, a dark cell, while it loads or when it failed |
| `Icon` | `name` (a built-in icon) or `item` (an item's name), `color`, `size` | none | the icon's shapes (`gpu/vk/modui_icons.cpp`) in a square; an item's, the game's own picture there ([Images](#images)), nothing while it loads |
| `Badge` | `color`, `padding`, `outline` | its label | a pill, its text small |
| `Progress` | `value`, `max` (default 1), `color` | none | a track and its fill |
| `ButtonPrompt` | `action` (`"confirm"`, `"back"`, `"updown"`, `"leftright"`, `"tabs"`, `"key"`), `key` | none | the player's own controller's glyph, or a key cap |
| `Canvas` | (its size), `onPointer`; its list by the `draw` op | none | its draw list, cut to its box ([Canvas](#canvas)) |
| `Button` | `padding`, `disabled`, `help`, `focusKey`, `autoFocus`, `onPress`, `onFocus`, `onBlur` | its label | the menu's button, gold when focused |
| `Toggle` | `label`, `value` (bool), `disabled`, `help`, `focusKey`, `autoFocus`, `onChange`, `onFocus`, `onBlur` | none | the menu's row: name cell, Off / On halves |
| `Choice` | `label`, `options` (at most 64 texts of 128 bytes), `value` (index), and the input props | none | the menu's row with arrows |
| `Slider` | `label`, `value`, `min`, `max`, `step`, `unit`, and the input props | none | the menu's slider cell |
| `TextInput` | `label`, `value` (4 KiB), `placeholder`, `maxLength`, `onSubmit`, and the input props | none | the menu's text cell, a caret while typed into |
| `Keybind` | `label`, `value` (a key's name), and the input props | none | a key cap; "Press a key" while it waits |
| `List` | `selected` (index), `gap`, `padding`, `align`, `follow` (as `Scroll`'s), `onPress`, `onChange`, the input props | its items | a column that scrolls, each item focusable (Up and Down item by item, past its view: `modui::nav_focus`), its items cut to its content rect |
| `Hud` | `region`, `anchor`, `margin`, `gap`, `padding`, `align`, `justify`, `outline` | any | (mounted on the HUD) |
| `Window` | `id`, `title`, `width`, `height` (its body's), `x`, `y` (its frame's top-left, 0 to 8192: kept on the screen; left out, the cascade's place), `resizable` (bool: a grip in its bottom-right corner), `fullscreen` (bool: the whole screen, its body between its title bar and a status bar the renderer draws at the bottom, the prompt strip's height at the menu's size (`modui::kStatusBar`, 86 at the default: a 1920 x 940 body on 16:9), with the focused control's help and the prompts; `x`, `y`, `width`, `height` and `resizable` unused, never dragged or resized), `gap`, `padding`, `align`, `justify`, `onClose`, `onMove`, `onResize` | any | (mounted as a window) |
| `SettingsPage` | `gap`, `padding`, `align`, `justify` | any | (mounted as the settings page) |
| `DebugPage` | `title`, `gap`, `padding` (a window's by default), `align`, `justify`, `onOpen`, `onClose` | any | (mounted as the debug page) |
| `World` | `at` (`{x, y, z}`, metres, each within 1e6 of the origin; or `{actor: {id, generation}}`, an Actor handle's), `offset` (`{x, y, z}`, metres, each -100 to 100), `maxDistance` (0.5 to 1000 m, default 30), `fade` (0 to 1000 m, default a fifth of maxDistance), `occlude` (`"hide"`, the default, `"fade"`, `"none"` or `"depth"`; `true` is `"hide"`, `false` `"none"`), `billboard` (bool), `metres` (0.05 to 100 m: its height in the world), `gap`, `padding`, `align` (default center), `justify`, `outline` | any | (mounted on the World surface) |

"The input props": `disabled`, `help` (shown while it has the focus, 1 KiB: in the help box by a window, in a fullscreen window's status bar), `focusKey`, `autoFocus`,
`onFocus`, `onBlur` (and `onChange` where it has a value).

Values: `align` is `"start"`, `"center"`, `"end"` or `"stretch"` (the children across the container's axis);
`justify` is `"start"`, `"center"`, `"end"`, `"between"` or `"around"` (along it); `padding` is a number, `[vertical,
horizontal]` or `[top, right, bottom, left]`, 0 to 512; `gap` 0 to 512; `color` is `"accent"`, `"muted"`, `"danger"`,
`"ink"` or `"#rrggbb"`; a Text's `size` is `"small"`, `"body"`, `"large"`, `"title"` or 8 to 96; `weight` is
`"regular"` or `"bold"`.

### Images

An Image's `src`, or a draw list's image command, names a PNG of the mod's folder (`api::services::ui::images`). Its path is
checked when the op is applied (1 to 256 bytes of `a-z A-Z 0-9 . _ -` parts split by `/`, no `.` or `..` part, ending
`.png`; else the batch is refused); its file is read later, as a module is (inside the folder, no link).
Every node and draw list of the mod naming one file shares one image, decoded once and let go when the last lets go.

- **Off the main thread.** An image made in a frame is queued at that frame's end (`ui_frame_end`), read and decoded
  by `content::assets::png::decode_rgba` on one thread of the game side's (`lsmod-images`), made at the first
  image, below normal priority. The main thread takes the results at a later frame's end and makes each image ready or
  failed there, so a snapshot's view of an image never changes; a change publishes a new snapshot.
- **Caps.** A file past 4 MiB, a side past 2,048 or an image past 4 MiB decoded fails, as do a missing file and one that
  is not a PNG: it is not refused (the batch is kept), its place is shown, and the log says why once. Decoded images count
  against the mod's 16 MiB while its tree shows them; the one that would pass it fails. A 65th file in use is refused.
- **Two more sources.** An Icon's `item` is an image of the set too: the game's icon of that item, read on the same thread
  through the host's `ItemIcons` (`longshot-game`'s `textures.rs`: the file the game is served for
  `UI/Tex/Icon/<item>.bntx.zs`, its first plain 2D texture's level 0 through the renderer's decoder). A `src` of
  `capture:<n>` is one of the mod's thumbnails (`longshot/capture`, `api::services::capture`), whose pixels the capture
  service holds: loading until the renderer took it, then ready, or failed. Both count against the caps above, and
  neither ever reaches a script.
- **To the renderer.** A snapshot lists the images its nodes and draw lists name (`MkwVkUiSnapshot.images`, by id), and
  holds their pixels until it is freed; an Image node gives its index there (`MkwVkUiNode.image`). The renderer copies a
  ready image into a texture once, by id (`ui::user_texture`, Dear ImGui's own texture path in `gpu/vk/vk_imgui.cpp`,
  uploaded on the present's command buffer as the logo is, its copy of the pixels let go once it is up), and gives it
  back when no snapshot names the image or the mods' UI is gone (`ui::user_texture_release`: destroyed once no present in
  flight samples it). At most 256 such textures at once; past them an image shows its place.

### Canvas

`["draw", id, commands]` gives a Canvas its draw list, whole: the reconciler sends it when the canvas renders and its list
differs from the last (`modapi/ui/runtime.js` `record`). Each command is an array, its name first, every part given:

| Command | Parts |
|---|---|
| `rect` | `x, y, w, h, fill, stroke, lineWidth, radius` |
| `line` | `x1, y1, x2, y2, color, lineWidth` |
| `circle` | `x, y, r, fill, stroke, lineWidth` |
| `path` | `[x0, y0, x1, y1, ...], fill, stroke, lineWidth, closed` |
| `text` | `x, y, text, color, size (8 to 96), align ("start", "center", "end"), bold` |
| `image` | `src, x, y, w, h, tint, fit` |
| `clip` | `x, y, w, h` (inside the clips open) |
| `unclip` | (the last clip open closed) |

A colour is `null` (none), a token, `"#rrggbb"` or `"#rrggbbaa"`; coordinates are -16,384 to 16,384 virtual px from the
canvas's top-left; widths, heights and radii 0 up; a line's width 0 to 64. The host checks every command and refuses the
batch at the first that breaks a rule (`command 3 (circle): r is a number from 0 to 8192`), then makes the list one block
(`MkwVkUiDrawList`: its commands, points and texts) that never changes: the node holds it and each snapshot that lists it,
so a snapshot the renderer holds keeps the list it was built with after a newer one replaced it. The renderer draws it in
order into ImGui's draw list inside the canvas's box (`vk_modui.cpp` `draw_canvas`), each clip inside the box and the clips
before it, the clips left open closed at the end; a colour token is the menu's, an image its texture as an Image's.

### Layout

A flexbox subset (`gpu/vk/modui_layout.cpp`): a container lays its children along its axis (across for `Row`, `Button`
and `Badge`; down for the rest), each at its measured size; `grow` shares out the free room; a row too wide takes the
room back first from its inputs (`Toggle`, `Choice`, `Slider`, `TextInput`, `Keybind`, which fill what they are given),
down to 240 px each, so a `Button` or a `Text` beside one keeps its size, then from what has no width of its own, so
its text wraps; a column too tall (a window's body, the settings page)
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
| HUD | `["mount", id, "hud", opts]` | `region` (`"top-left"`, `"top"`, `"top-right"`, `"left"`, `"center"`, `"right"`, `"bottom-left"`, `"bottom"`, `"bottom-right"`; default top-left), `anchor` (`"start"`, `"center"`, `"end"`: its place across the region; default the region's side), `margin` (from the screen's edges, default 32), `hideWithGame` (`false`: shown while the game hides its own HUD; default `true`, hidden with it) | over the game, under the Insert menu; never takes input |
| Window | `["mount", id, "window", opts]` | `id` (required, unique among the mod's windows; or the Window's `id`), `title` (or the Window's), `focus` (default false; true: it takes the focus each time it opens) | floating over the game; the game draws its title bar (its title and the mod's `name`, followed by its id where another mod showing a UI has the same name) and its close box |
| World | `["mount", id, "world", opts]` | `at`, `offset`, `maxDistance`, `fade`, `occlude` as the World element's props (opts over props); a root that is no World needs `at` here | over the game's picture, under the HUD, centred above its point; never takes input |
| Settings page | `["mount", id, "settings"]` | none | inside the mod's page of the Mods tab |
| Debug page | `["mount", id, "debug"]` | none; one a mod, `ui.settings`'s | closed until the player opens it (`open`); then over the whole screen as a fullscreen window with the focus. The snapshot (version 10) lists it whether open or not (`MKWVK_UI_SURFACE_DEBUG`, after the settings pages): closed, its `root` is -1 and nothing of its tree is in it, `node` naming it for the renderer's `MKWVK_UI_EVENT_OPEN`; open, its root with `fullscreen`, `focus`, `title` (the DebugPage's) and `key` `MKWVK_UI_DEBUG_KEY` set, drawn and closed as a window (`vk_modui.cpp` `is_window`) |
| Slot | `["mount", id, "slot", opts]` | `mod` (the owning mod's id), `name` (its slot) | inside another mod's (or its own) tree |

A mount needs its surface's permission (`ui.hud` for the HUD, `gfx.world` for a World, `ui.window`, `ui.settings`; a slot any one of them): the host
refuses the batch without it, naming the permission (`api::services::ui`), after the reconciler has thrown
`PermissionError` at the `mount()` call. A mounted settings page is drawn by the Mods tab
(`modui_draw_settings`, focused: its controls take the menu's keys through `modui_settings_input`).

A root is the surface's own element (`Hud`, `World`, `Window`, `SettingsPage`) or any element that is not a surface; a slot's root
is never a surface. A root has no parent; a node in a tree is not mounted.

**The HUD's regions.** The screen inside the margin is a 3x3 grid; each region is one cell. The roots in a region stack
in load order (each mod's in the order mounted), from the top in the top row, from the middle in the middle row, from the
bottom in the bottom row, never over each other, each no wider than its cell; what passes its cell is cut.

**World roots.** Each frame, at the acquire phase on the main thread after the update round, the host places each running
mod's World roots (`api::services::ui` `world_resolve`): its point is `at` (an actor's position as the actor service read
it this frame) plus `offset`, projected through the view the game
recorded for the frame (`api::services::camera` `project`: the game's own view matrix, its projection's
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

`MKWVK_UI_OCCLUDE_DEPTH` (snapshot version 7, with `point` and `metres`) draws the root in the scene instead. `point` is
its `at` plus its `offset` this frame (metres, 0 while hidden) and `metres` its prop (0 none). The renderer lays the root
out and draws it as it would over the picture, but into a cell of its own in one atlas (`gpu/vk/world_layer.h` `Atlas`:
2048 x 1024 texels, 64 cells at most), on the present's command buffer before the window's pass (`gpu/vk/vk_imgui.h`
`offscreen`). The world layer draws each cell as a quad standing on `point` and facing the camera, in its pass on the
gameplay upscale's picture: as high as the root is drawn over the picture, or `metres` high in the world, each pixel tested
against the scene's depth at the point's ([architecture](../dev/reference/architecture.md#the-world-layer), rule 7). Such a
root is not copied for the point test above and posts no `OCCLUDED`. One that finds no cell, or a renderer that cannot
draw it in the scene (an HDR window, `RX_VK_WORLD=0`), draws it over the picture as `hide`.

The surface carries `billboard` and `metres_px` too (snapshot version 5). `metres_px` is, for a root with `metres`, that
height in virtual px at its point this frame (the camera service's `project`: the picture's lines over the height in
metres its view spans at the point's depth), 0 without; the renderer lays the root out at its own size and scales what it
drew (its vertices and its clips) about its point by `metres_px` over its measured height, from 0.05 to 8
(`modui_layout.h` `world_scale`), and draws nothing under 2 px. `billboard` is the prop as given: every World root faces
the camera.

**Windows.** A window takes input only while it has the focus, and it has the focus only when the player clicked it or its
mod mounted it with `focus: true` (it takes it at each opening): opening never takes the input from the game, its menus or
the title screen. While one has it the game gets none of the player's input (option 1; Skip title screen's own presses go
on), the mouse is let go (`vk_menu.cpp` tells the window's
thread, WM_APP + 8, for the menu and the mod windows together: one place, so the two never disagree), and its keys are
taken before the menu sees them: Up, Down, Left, Right (and the D-pad) move between its controls by their places, Tab and
Shift+Tab in reading order, Left and Right change a Choice, a Slider or a Toggle, Enter (the button A is bound to) presses,
Back closes it (Esc, B's button, a right click on it; the close box too), as does any key its mod binds (`menu_mod_keys`:
its keybind settings' keys and its debug page's, read as it takes the input, the press that opened it dropped; never the
window's own keys nor F1 and Insert), after what is open inside it (a text field typed into ends, a Keybind waiting gives
up: `modui::window_step`, the one place that decides), and the shoulder buttons move the focus between the mod windows
open; in a fullscreen window, or one alone, they (and PageUp and PageDown) switch the Tabs that holds the focus, else its
first shown (`shoulder_tabs`), and the prompts say so. A click outside every window gives the input back to the game (the windows stay open, dimmed). F1, Insert and the
controller's menu button still open the Insert menu, which is always on top and then has every input.

The mouse (`modui_tick`, before anything else): the windows are drawn where `modui::window_frame` places them (a cascade
place kept from each window's first opening, so a window brought to the front does not move), and a click is tested with
`modui::window_at` against them, front first: the close box (the title bar's height square at its right end) closes that
window whether it has the focus or not, anywhere else on a window gives it the focus, and outside every window takes the
focus away. While no window has the focus the mouse is the game's (captured in play), so the renderer tells the window's
thread where the windows are (`MKWVK_UI_RECT_MSG`, WM_APP + 13, `gpu/vk/vk_api.h`: fractions of the window, when they
change, none while the Insert menu is open); a click there, when the mouse is free, is published to the renderer
(`host/display.c`, `host/posix/display_sdl.c`) instead of capturing the mouse or reaching the game's own menu.

**The settings page.** `modui_draw_settings` draws a mod's page in an area of the Mods tab, scrolled (`gpu/vk/vk_menu.cpp`
`draw_mod_page_view`: a line of the mod's page opens it, drawn in the generated rows' place); `modui_has_settings` says whether it has one, and
`modui_settings_input` takes the menu's keys while the page has the focus. A focused `TextInput` is typed in the menu's own
field (`modui_settings_text`, drawn in its place by `modui_settings_typing`), and its Enter posts a change and a submit
as a window's does (`modui_settings_text_set`). Its Scrolls and Lists scroll as a window's do, and the focused control
is kept in view: its Scroll moved, or the page's own scroll (`modui_draw_settings`' `*scroll`) when it is in none, so a
line the keys reach below the area's end is scrolled to (`tests/test_modui_scroll.py`). The Insert menu hosts the menu system mod's (`system/menu`) page as
its body the same way (`vk_menu.cpp` `menu_host_draw`): the tab keys move the
page's first `Tabs` (`modui_settings_tab`), Back presses its control whose `focusKey` is `@no` or `@back`
(`modui_settings_back`, else the menu closes), and the help box shows the focused control's `help`
(`modui_settings_help`).

## Slots: mods' UI composed

A mod declares an extension point with `["slot", id, "name"]` on a container (or a Button or Badge) of its tree. Any mod
(itself too) fills it with `["mount", root, "slot", {"mod": "owner.id", "name": "name"}]`. In the snapshot the filled
slot's children are its own, then the fillers' roots: the mods in load order, each mod's in the order it mounted them.
The roots keep their own mod: their events go to the mod that filled the slot, not to the slot's owner.

A slot that no running mod declares shows nothing (the root waits for it); a mod that stops takes its roots out of every
slot, and its slots' fillers wait again. Each root is mounted once, so no root can be in two places, and the depth of the
composed tree is held to 64.

## The snapshot, and the handoff

At the end of each acquire phase (`Services::frame`'s `ui_frame_end`), when anything changed, the game side
builds one snapshot (`gpu/vk/modui_snapshot.h`) into one block: every mounted tree, the slots filled, the mods in load
order, every string, the images its nodes name (their pixels held for it) and the canvases' draw lists (held for it, not
copied: a list never changes once made). It never changes after that (`MKWVK_UI_SNAPSHOT_VERSION` 6 since a window's place
and resizing, `MkwVkUiSurface.placed`, `x`, `y`, `resizable` and `fullscreen`, appended; 10 since a debug page, its
surface kind and `MkwVkUiSurface.node`, the `open` event and `MKWVK_UI_DEBUG_PAGE` appended; 11 since the thumbnails
asked of the picture, `MkwVkUiSnapshot.captures` with `MKWVK_UI_EVENT_CAPTURED` and `MKWVK_UI_VALUE_PIXELS` for the
answer; the structs only grow at their ends). It is published with an atomic exchange; the renderer takes it with
`MkwVkHost.ui_snapshot` (version 45) once a present and reads it until its next call; the older one goes back on a
lock-free stack and is freed at the next build, letting go of the pixels and lists it held. With no mod UI there is no snapshot and the call is one relaxed load
that returns NULL.

Events come back through `MkwVkHost.ui_post`: copied into a queue of 256 under a short spin lock, delivered at the next
frame to the mod that owns the node (by its UI's serial: a mod gone meanwhile gets nothing).

A thumbnail (`longshot/capture`) is asked in the snapshot: `captures` lists each ask the renderer has not answered (its id,
its size, the part of the picture as fractions). The renderer hands each new id to the present once (`vk_modui.cpp`
`thumbs_tick`, `vk_replay.cpp` `thumb_ask`): the part is blitted from the picture the control bridge's shots are taken
from (the scene, no overlay) into an image of its own, read back once the GPU is past it, and posted as
`MKWVK_UI_EVENT_CAPTURED` (node: the ask's id; value `MKWVK_UI_VALUE_PIXELS` with its RGBA8 rows, or none when it could
not). The game side keeps such an answer apart from the mods' events (at most 8 waiting) and takes it at the next
frame's start (`Services::capture_frame`); an ask unanswered for 4 s fails.

## Where it is wired

| Where | What |
|---|---|
| `game/crates/api/src/services/ui/` | the channel: a mod's arena (`tree.rs`), a batch checked and applied whole (`ops.rs`), the elements and props (`props.rs`), draw lists (`canvas.rs`), images and their decoding thread `lsmod-images` (`images.rs`), the snapshot (`snapshot.rs`) |
| `Services::frame` (`services/frame.rs`) | `ui_frame_begin` before the `frame` event (the events to each mod's `onEvents`); `ui_update_end` after the together step (each mod's `requestFlush`); `ui_frame_end` at the frame's end (the snapshot, when anything changed) |
| `Services::mod_stopped` | the mod's UI given back (`ui_gone`); its journal entry does the same |
| `script::NATIVES` (`game/crates/script/src/natives.rs`) | `commit`, `onEvents`, `requestFlush`: an array crosses as its `JSON.stringify` text |
| `game/crates/longshot-game/src/ui.rs` | `game_ui_snapshot`, `game_ui_post` (`game/game.h`): the snapshot written as `gpu/vk/modui_snapshot.h`'s block, the events kept |
| `host/rx_backend.c` `vk_host` | `game_ui_snapshot`, `game_ui_post` as `MkwVkHost.ui_snapshot`, `ui_post` (version 52) |
| `gpu/vk/vk_menu.cpp` `menu_tick` | `modui_tick()` first: the snapshot, a focused window's input |
| `gpu/vk/vk_menu.cpp` `menu_record` | `modui_draw` under the menu; no ImGui frame for it when nothing is shown |
| `gpu/vk/vk_replay.cpp` option 1 | the game's input held back while a mod window has the focus |

A native system mod draws through the same batches: `ModApi::ui_commit(ops)`.

## The next channel: UI2

UI2 (`longshot/ui/next`, a spike behind `LONGSHOT_UI2`; for authors [ui-next.md](ui-next.md)) is a second channel beside
this one, which it is to replace. Its design, its wire format (the ops, with `style` beside these, the primitives and
their props, the style properties and tokens, the events, with `range`) and the plan to retire this page's renderer
are [game/DESIGN.md](../../game/DESIGN.md)'s "The mods' UI in Rust"; the draw list its renderer implements is
[docs/dev/reference/ui2-draw-list.md](../../docs/dev/reference/ui2-draw-list.md).

On the script's side it is the same `game/modapi/ui/runtime.js`, evaluated a second time in each mod that imports
`longshot/ui/next`: `script::modules` makes `longshot/ui/next` and its jsx-runtime a group of their own, `"ui-next"`,
whose `native` is `script::natives`' `UiNext` members (`commit`, `onEvents`, `requestFlush` as this channel's, over
`api::services::ui2`; `measure(text, style, def)`, a text's size as UI2 lays it out; `project`, `hideGameHud`,
`showGameHud`, `settings` and `actorRef` as the UI group's) and `next: true`. With it the source makes UI2's elements,
interns styles (`styles()`, a node's `style` prop: each sent as `["style", sid, def]` before the first op of a batch
that names it, again after a `reset`, and dropped with a torn-down root's ops), sends a HUD root's surface and region in
its `mount` op, and wraps the host `List` in the virtualised one (its `first`, `count` and `itemSize`; the rows of the
host's last `range`). One element marker, `Symbol.for("longshot/ui element")`, serves both instances, so TSX, which the
game compiles to `longshot/ui/jsx-runtime` whatever the mod's `tsconfig.json` says, makes elements UI2 takes; the
other instance's `Fragment` is known by its own marker. The kit, `longshot/ui/next/kit`, is `game/modapi/ui/kit.tsx`: a
module the schema names with a TypeScript source, which `script::modules` compiles as an ES module with the game's
compiler at its first import in a run (a trusted compile, kept in memory) instead of evaluating it as a group.

## Not yet

- A Canvas draws in its own box only.
- This build has no world layer in the renderer yet: a `World` root is drawn over the picture, never hidden by the
  scene's depth, and `occlude="depth"` draws it over the picture too.
- `d.measure` is an estimate in JavaScript (the renderer's fonts are not the mod's to read); a text's `align` places it
  exactly.
- `World` is UI over the picture, depth-tested at its point (`occlude`), scaled to its `metres` when it has them; with
  `occlude="depth"` it is drawn in the scene by the world layer, cut by a wall's edge ([World drawing](world.md)). A
  fixed orientation (not `billboard`) is not built.
