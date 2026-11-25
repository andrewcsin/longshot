# Mods' UI

A script mod draws its own UI with **components written in TSX** (or plain JavaScript), a closed set of elements, and
six places to show them: the **HUD**, **labels in the world** (`World`), **windows**, the mod's **settings page** in the
Mods tab, its **debug page** (the whole screen, opened by the player), and **slots** other mods (or the mod itself)
declare. It is the Modding API spec's section 11. This page is for mod authors; how the UI gets to
the screen (the ops, the host's rules and caps, the renderer) is [the channel, for contributors](ui-channel.md).

> **Status:** the modules `longshot/ui` and `longshot/ui/jsx-runtime`, their reconciler, and the fake game's UI are
> here. In the game the host keeps each mod's tree and the renderer draws it in the Insert menu's style
> ([the channel](ui-channel.md)): pictures of the mod's own (`Image`), the built-in icons and the game's item icons
> (`Icon`), thumbnails of the picture (`longshot/capture`) and free drawing (`Canvas`) included. `World` labels are drawn over the picture and tested against the scene's depth at their point
> ([World](#world-labels-over-the-world)); shapes drawn inside the scene are the world layer's ([World drawing](world.md)).
> Its successor, UI2 (`longshot/ui/next`: primitives laid out and drawn by the game in Rust, interned styles, a kit), is
> a spike behind `LONGSHOT_UI2`: [Mods' UI, next](ui-next.md).

It is **not React**, though it is shaped like it on purpose: function components, the hooks you know, keys. There is
no DOM, no CSS, no class components, no context, no portals, no suspense, and no third-party React library works.

## A first HUD

`mod.json` (a HUD needs `ui.hud`, and this one reads Link, so it needs `state.read` too):

```json
{ "id": "you/link-hud", "name": "Link HUD", "version": "0.1.0", "api": "0.1", "runtime": "js", "entry": "src/main.tsx",
  "permissions": ["state.read", "ui.hud"], "requires": ["player.state.life", "player.state.maxLife", "player.state.rupees"] }
```

`tsconfig.json` is [the guide's](scripting.md#typescript-settings), with the two lines that tell the type
checker TSX compiles to `longshot/ui`'s JSX runtime (the game compiles every `.tsx` that way, whatever they say):

```json
{ "compilerOptions": { "target": "ES2023", "lib": ["ES2023"], "module": "ESNext", "moduleResolution": "Bundler",
    "moduleDetection": "force", "types": [], "strict": true, "isolatedModules": true,
    "verbatimModuleSyntax": true, "noEmit": true,
    "jsx": "react-jsx", "jsxImportSource": "longshot/ui" },
  "include": ["src", "test", "types"] }
```

`src/main.tsx`:

```tsx
import { Badge, Hud, Row, Text, mount, useGame } from "longshot/ui";
import player from "longshot/player";

function LinkHud() {
  // read at each `update`; the component renders again only when the value changes
  const link = useGame(() => {
    const p = player.state();
    return p ? { life: p.life, rupees: p.rupees } : null;
  });
  return (
    <Hud region="top-left">
      {link && (
        <Row gap={12}>
          <Text color={link.life <= 4 ? "danger" : "ink"}>{link.life / 4} hearts</Text>
          <Badge color="accent">{link.rupees} rupees</Badge>
        </Row>
      )}
    </Hud>
  );
}

mount(<LinkHud />);
```

The game compiles `src/main.tsx` as it loads it, its JSX to calls of `longshot/ui/jsx-runtime` (React's automatic
runtime: nothing to import for it), and `Longshot.exe mod test` runs it the same way, with nothing built. [Your first mod](getting-started.md)
builds such a HUD step by step ([first-mod](examples/first-mod)); a larger example, with a window, a list
and its tests, is [link-hud](examples/link-hud); every example with a UI is TSX.

**Without a compiler**, `h(type, props, ...children)` makes the same elements (TSX compiles to exactly this shape):

```js
import { h, Hud, Text, mount } from "longshot/ui";
mount(h(Hud, null, h(Text, { color: "muted" }, "No compiler needed")));
```

## Components and elements

A component is a function from props to what to show: elements, strings, numbers, `null` (nothing), or arrays of them.
Elements are components too, imported by name; there are no tag names (`<div>` does not exist, and the types say so).

| Kind | Elements |
|---|---|
| Layout | `Row`, `Column`, `Stack`, `Grid`, `Scroll`, `Spacer`, `Divider`, `Tabs` / `Tab`, `Section` |
| Content | `Text`, `Badge`, `Progress`, `ButtonPrompt`, `Image`, `Icon`, `Canvas` (below: [Pictures and icons](#pictures-and-icons), [Free drawing](#free-drawing-canvas)) |
| Input | `Button`, `Toggle`, `Choice`, `Slider`, `TextInput`, `Keybind`, `List`, `SettingRow` (one of the mod's [declared settings](settings.md) as its standard row) |
| Surfaces (a mount's root) | `Hud`, `Window`, `SettingsPage`, `World` |
| Extension points | `Slot` |

Each element's props are typed in the API's types (`types/longshot.d.ts`, module `"longshot/ui"`); an unknown prop is a type
error, and in the game the host refuses it (below, Errors). The ones to know:

- **Every element**: `width`, `height` (virtual px), `grow` (`true` or 0 to 64: its share of the free room), `onLayout`
  (its laid-out size).
- **Containers** (`Row`, `Column`, `Stack`, `Grid`, `Scroll`, `Section`, `Tab`, `List`, the surfaces): `gap`,
  `padding`, `align`, and most `justify`; `Row` and `Column` `wrap`; `Grid` `columns`; `Section` and `Tab` `title`.
- **Text** holds text only: strings and numbers (`<Text>{n} rupees</Text>`), at most 4 KiB. Put other elements beside
  it, in a `Row`. It wraps to its box, but with `wrap={false}` each of its lines stays one line, cut with an ellipsis
  where it passes its box (a name in a table's column); a `Button`'s or a `Badge`'s label is one line that way unless it
  says `wrap`. `textAlign` (`"start"`, the default, `"center"` or `"end"`) places its lines across its box: a number in a
  column of a fixed `width` with `textAlign="end"` ends at the column's right edge, as a table's numbers do. A string anywhere else (`<Button>OK</Button>`, `<Badge>3</Badge>`) is a `Text` of its own; strings and numbers side
  by side are one (`<Badge>{n} rupees</Badge>` is one `Text`, "5 rupees").
- **Inputs are controlled**: the value shown is the mod's (`value`), and `onChange` says what the player wants; the mod
  sets it, and the game shows it from the next frame. `Toggle` (`value: boolean`), `Choice` (`options`, `value`: the
  index), `Slider` (`value`, `min`, `max`, `step`, `unit`), `TextInput` (`value`, `placeholder`, `maxLength`,
  `onSubmit`; the text being typed shows at once), `Keybind` (`value`: a key's name such as `"F6"`). Each takes
  `label`, `disabled`, `help` (shown in the menu's help box; in a fullscreen window's status bar), `focusKey`, `autoFocus`, `onFocus`, `onBlur`.
  Each also takes `onReset`: Delete on it, the player asks for its default (the mod sets it). A `Slider` takes `options`,
  its own value texts, one for each step from `min` (`"Native"`, `"Auto"`), shown in its number's place, and
  `commitOnRelease` for a heavy setting (set once a drag ends; the arrows still step it). A `TextInput` with
  `multiline` is drawn wrapped, as tall as its lines. A `Keybind` with `pad` takes a gamepad's button, by the game's
  name of the Switch button the player's bindings put it on (`"a"`, `"zl"`, `"dpadUp"`); without it, a key.
- **Compare** (`value` 0 to 1, `onChange`): a before and after split. Its two children (an `Image` of a thumbnail, any
  element) are drawn over each other, the first left of a divider and the second right of it; the player drags the
  divider (a click on it, or Left and Right while it has the focus), and `onChange` says where. For an effect's look
  before and after, a picture's two versions.
- **ModPage** (`of`: a mod's id): that mod's own settings page drawn in its place, its events that mod's. Longshot's Mods
  tab uses it for a mod that draws its own page.
- **Window** also takes `dock` (`"top"`, `"bottom"`, `"left"`, `"right"`: at that edge of the screen, centred along it)
  and `passInput`: while it is open the game keeps its input (the keys and the controller) and its picture undimmed, and
  only the window's own clicks are its: a strip of controls over the live game.
- **Button**: `onPress`, its label as children.
- **List**: `items`, `keyOf(item, index)`, `render(item, index)`, `selected`, `onPress(item, index)` (an item
  chosen), `onChange(index, item)` (the selection moved). The game scrolls it and draws only the items that show, each
  cut to its view (inside its padding); Up and Down go item by item, past the view too, which scrolls the item reached
  into it. Each item is a component of its own, so `render` may use hooks.
- **Keeping a child in view** (`Scroll`): `selected` is the index of one of its children, scrolled into view (the least
  scroll that shows it whole) each time it changes, as a `List` scrolls to the item reached: a long column of lines
  whose chosen one the mod knows (`<Scroll selected={chosen}>`) never leaves it below the view's end. Between changes
  the wheel moves it freely. A settings page keeps its focused control in view the same way, inside its Scrolls or the
  page itself.
- **Following the end** (`Scroll`, `List`): `follow="end"` keeps it at its end while it is at its end, so what is
  added at the end shows, as a log's view does: it starts at its end, stays there as items come, and stays where the
  player leaves it once they scroll back (the wheel, or the focus moved up to an earlier item) until they scroll to the
  end again. The default, `"none"`, stays where it is. The mod inspector's Log tab is one:
  `<List items={lines} render={line} follow="end" />`.
- **Tabs**: `Tab` children with a `title`; `selected` and `onChange(index)`, or leave `selected` out and Tabs keeps the
  tab itself. On a settings page the menu shows, Tabs is drawn as the menu's own tab bar: its titles centred, the tab
  keys' caps (Q and E, a controller's L and R) at its ends; the tab keys or a click choose a tab, and the arrow keys
  never stop on a title, so the focus is on the shown tab's controls.
- **ButtonPrompt**: `action` (`"confirm"`, `"back"`, `"updown"`, `"leftright"`, `"tabs"`, `"key"`) shows the player's own
  controller's glyph; with `"key"`, `keyName` is the key (JSX keeps `key` for itself).

**Keys.** Children are matched to the last render's by `key` (`<Row key={p.id}>`), or by their place when they have
none. Give a key to anything in a list that can be reordered, added to or removed from: a keyed child keeps its state
and its nodes when it moves (the game moves it, nothing is made again). Keys are unique among siblings.

## Pictures and icons

`<Image src>` shows a **PNG of the mod's own folder**, `src` its path there (`"images/badge.png"`: `/` between folders,
letters, digits, `.`, `_` and `-`, no `..`). The game reads and decodes it on a thread of its own, so it shows from a
frame or two after the first one that names it; until then, and when it cannot be shown, its place is a dark cell (with a
cross when it failed, and the log says why). Each file is decoded once, whatever shows it, and let go when nothing does.

```tsx
<Row gap={8}>
  <Image src="images/badge.png" width={32} />          {/* 32 wide, its height in proportion */}
  <Image src="images/map.png" width={200} height={120} fit="cover" tint="#c0c0ff" />
  <Icon name="heart" color="danger" size={24} />
</Row>
```

- **Size**: with neither `width` nor `height` an image is its own size, a pixel a virtual px (no wider than its room);
  with one, the other in proportion; with both, `fit` says how it fills the box: `"contain"` (all of it, the default),
  `"cover"` (the box all covered, its middle shown), `"fill"` (stretched) or `"none"` (its own size), centred and cut to
  the box.
- `tint` (`"accent"`, `"#rrggbb"`...) multiplies its pixels: a white picture takes the colour.
- **Caps**: a side at most 2,048 pixels, 4 MiB decoded (1,024 x 1,024), the file 4 MiB; a mod's images 16 MiB decoded
  together and 64 files at once. A file past them, missing or not a PNG is not shown (a cell, and the log says why); a
  src that is no path of the mod's folder, or a 65th file, is refused like any wrong prop. Any PNG works (every colour
  type and bit depth, not interlaced).

`<Icon name>` draws one of the **built-in icons**, vector shapes in one colour (`color`, default the text's) at a text's
size (`size`, default `"body"`): `heart`, `heart-empty`, `rupee`, `arrow-up`, `arrow-down`, `arrow-left`, `arrow-right`,
`check`, `cross`, `plus`, `minus`, `gear`, `star`, `map-pin`, `info`, `warning`, `clock`, `eye`, `lock`, `bell`,
`home`, `search`, `person`, `flag`, `sword`, `shield`, `key`, `dot`, `circle`, `square`. Another name is refused (and a
type error).

`<Icon item>` draws **the game's own icon of an item** instead, by the item's name as `items.held()` and `content.read`
give it (`<Icon item="Item_Bomb" size={48} />`; a mod's new item's icon too): the picture of the pause menu, in the
Icon's square, tinted only when `color` is given. The game reads it from its own files and hands it to the renderer; the
mod never sees its pixels. While it loads nothing is drawn; an item with no icon is an empty place, and the log says why.
It counts among the mod's 64 images. A name that is no item's (letters, digits and `_`) is refused.

### Thumbnails of the picture: longshot/capture

`thumbnail()` of `longshot/capture` (permission `ui.window`) takes a part of the game's picture as a small image the mod
shows but **never reads**: its pixels are the game's (spec 12.5), so the handle has no read, only its `src` for an
`<Image>`:

```tsx
import { thumbnail, load } from "longshot/capture";

const shot = thumbnail({ rect: { x: 0.25, y: 0.25, width: 0.5, height: 0.5 }, size: { width: 128, height: 128 } });
<Image src={shot.src()} width={128} />;      // its place until it is taken, then the picture
if (shot.state() === "ready") shot.save("octorok-1");
const again = load("octorok-1");             // a later session: ready at once (NotFoundError: none saved)
```

- The renderer copies the part asked for at a later present (a frame or two), the scene as the player sees it without the
  game's overlays above it, the Insert menu or any mod's UI, scaled to `size` (16 to 256 pixels a side; 128 by 128 left
  out). `rect` is in fractions of the picture from its top left (all of it left out).
- `state()` is `pending`, then `ready` or `failed` (`failure()` says why: not copied within 4 seconds, say).
- `save(name)` keeps it among the game's files for the mod (`<user>/modstore/captures/`, a folder no mod reads), at most
  64 a mod; `load(name)`, `saved()` and `remove(name)` give them back, list and delete them. A `src` is the mod's own:
  another mod's `<Image>` of it shows nothing.
- A mod holds at most 16 thumbnails, 4 of them pending; each counts among its images' caps once shown.

### A live before and after

`Compare` with no children is a divider alone, over the game: for an output effect of `longshot/gfx`, its value drives
the effect's split (`effect.setSplit`), and the renderer draws the frame itself without the effect left of the line
and with it right of it ([gfx.md](gfx.md#output-effects)). Nothing is captured or copied for the mod: the picture is
the live one.

```tsx
<Compare value={split} onChange={(v) => { split = v; crt.setSplit(v); }} />
```

Closing the window sets the split back to `null` (`crt.setSplit(null)`): the effect over the whole picture again.

## Free drawing: Canvas

For what elements cannot say, a map, a graph, markers: `<Canvas onDraw>` is an element like any other, so its box sits in
the layout, and `onDraw(d)` draws in it, in the canvas's own virtual px from its top-left. What passes the box is cut.

```tsx
<Canvas width={200} height={200} onDraw={(d) => {
  d.circle({ x: 100, y: 100, r: 96, fill: "#00000080", stroke: "accent" });
  for (const e of enemies) d.circle({ x: e.x, y: e.y, r: 5, fill: "danger" });
  d.text("N", { x: 100, y: 8, align: "center", size: "small" });
  d.image("images/pin.png", { x: 100, y: 100, size: 16 });   // (x, y its middle)
}} />
```

| `d.` | Draws |
|---|---|
| `rect({ x, y, w, h, radius, fill, stroke, lineWidth })` | a rectangle, its corners rounded by `radius` |
| `line({ x1, y1, x2, y2, color, lineWidth })` | a line |
| `circle({ x, y, r, fill, stroke, lineWidth })` | a circle |
| `path({ points, closed, fill, stroke, lineWidth })` | lines through `points` (`[[x, y], ...]` or `[x0, y0, x1, y1, ...]`, 2 to 1,024), back to the first when `closed`; `fill` fills the shape it makes |
| `text(text, { x, y, color, size, weight, align })` | a line of text, `y` its top, `x` its start, middle or end (`align`: `"start"`, `"center"`, `"end"`) |
| `image(src, { x, y, w, h, fit, tint })` | a PNG of the mod's folder in the box; with `size` instead of `w` and `h`, a square of that side with `(x, y)` its middle |
| `clip({ x, y, w, h }, fn)` | what `fn(d)` draws, cut to the rectangle (16 deep at most) |
| `measure(text, { size, weight })` | `{ width, height }`: an estimate (the game's font is the game's), to place things beside a text; `align` centres a text exactly |

Colours are the tokens, `"#rrggbb"` or `"#rrggbbaa"` (with alpha). A shape given neither `fill` nor `stroke` is filled
with the ink (a path: stroked); `lineWidth` is 2 unless given; `d.width` and `d.height` are the canvas's props.

**When it draws.** `onDraw` is called when the Canvas renders: when its props change (a new `onDraw` function counts, so a
canvas inside a component that renders again draws again), and the list it makes is sent only when it differs from the
last. A still scene costs nothing a frame. To animate, render it each frame (`useFrame` in the component around it); to
draw only on real change, make what it draws with `useGame` and an equality of its own, as the
[minimap example](examples/minimap) does with its dots rounded to the pixel.

**The pointer.** `onPointer(e)` hears the mouse over the canvas, in its own virtual px (`e.x`, `e.y`), while its window
has the input: `e.kind` is `"move"` (at most 30 a second; a frame gets the last one), `"down"` and `"up"` of the left
button, and `"leave"` as it goes off the canvas (or the window loses the input). Show the value under the pointer, or let a
click pick a point; the HUD and World roots take no input, so a canvas there hears nothing. A controller has no pointer:
give the same choice a `Slider` or a `List` too (the [mod inspector](system-mods.md#the-mod-inspector)'s graphs have a
"Frames ago" slider beside the hover). Keep what a hover changes in a small component of its own, so a move renders it
alone:

```tsx
function Graph({ values }: { values: number[] }) {
  const [at, setAt] = useState(-1);
  return <Canvas width={400} height={120}
    onPointer={(e) => setAt(e.kind === "leave" ? -1 : Math.floor(e.x / (400 / values.length)))}
    onDraw={(d) => { /* bars... */ if (at >= 0) d.text(String(values[at]), { x: 4, y: 4 }); }} />;
}
```

**Caps.** 10,000 commands a canvas and 20,000 a mod's canvases together; 1,024 points a path and 40,000 a canvas; 1 KiB
a text and 64 KiB a canvas's texts; coordinates from -16,384 to 16,384. Past a canvas's commands, a path's points or the
clips' depth, the `d` call throws at once, naming the cap; an `onDraw` that throws is a fault of the component around the
Canvas (its mount goes, as for any component that throws).

## Surfaces: mount()

```ts
mount(element, options?): Mounted
```

shows a tree. Its surface is its root's: a `Hud`, a `World`, a `Window`, a `SettingsPage` or a `DebugPage` (a component
that returns one counts).
What it shows is sent at the end of the frame's `update`, so it is on the screen from the next frame.

| Surface | Root | Notes |
|---|---|---|
| HUD | `<Hud region anchor margin>` | over the game, under the Insert menu, in a cell of the screen's 3x3 grid (`region`: `"top-left"` ... `"bottom-right"`); hidden while the game hides its own HUD, unless mounted with `{ hideWithGame: false }` ([below](#the-hud-with-the-games)); never takes input; 8 roots a mod |
| World | `<World at offset maxDistance fade occlude billboard metres>` | over the game's picture, above a point of the world or an actor the game follows ([below](#world-labels-over-the-world)); never takes input; 64 roots a mod |
| Window | `<Window id title width height onClose>` | floating (or the whole screen, `fullscreen`), with a title bar the game draws (with the mod's name) and a close box; input only while it has the focus ([Windows and the game's input](#windows-and-the-games-input)); 4 a mod, each `id` unique |
| Settings page | `<SettingsPage>` | inside the mod's page of the Mods tab, under the frame the game draws; one a mod |
| Debug page | `<DebugPage title onOpen onClose>` | the whole screen, as a fullscreen window with the input, opened by the player alone: its **Debug** line at the bottom of the mod's page in the Mods tab, or its key in play ([below](#a-debug-page)); one a mod |
| Slot | any element but a surface | `mount(el, { surface: "slot", mod: "owner/mod", name: "its-slot" })` (below) |

Each surface needs its permission in `mod.json`: `ui.hud` for a HUD, `gfx.world` for a World, `ui.window` for a window, `ui.settings`
for a settings page or a debug page, and any one of the three to fill a slot. A mount without it throws `PermissionError` (naming it), as
every call does; the game refuses the batch too. A mod that only sometimes shows a surface can list it in
`optionalPermissions` and ask for it with `permissions.request` ([Permissions](scripting.md#permissions)) before it
mounts. A settings page opens from a line of the mod's page in the Mods tab, beside its
[declared settings](settings.md), and is drawn in their place; there the Up and Down keys (and the controller) move its focus, Left and Right change a `Choice`, `Slider` or `Toggle`, Enter
presses, and Esc goes back to the generated rows. A `TextInput` is typed there in the menu's own field (printable
ASCII, up to 63 characters or its `maxLength`; the controller's Up and Down choose a character at the caret, its
shoulders add and remove one): Enter sends a change and a submit, as a window's Enter does. Longer text, or text that
is not plain ASCII, is typed in a window, and the page says so. A `Keybind` on a settings page the Insert menu hosts as
its body (Longshot's own menu) waits for a key on Enter (the first pressed; Esc or ten seconds give up); on a mod's page
in the Mods tab it is bound only in a window, for now. In a window, a `TextInput` takes a keyboard's typing; opened with the controller, its prompts say so.

`<SettingRow id>` places one of the mod's declared settings on a page as its standard row: its label and the input its
type takes (a toggle a `Toggle`, a choice a `Choice`, a slider a `Slider`, a keybind a `Keybind`; a number, a text and a
color a `TextInput` that sets it on Enter, a secret's value never shown), bound to the setting as `useSetting` is. A
custom page built of them keeps the rows the generated page and the launcher show:

```tsx
mount(
  <SettingsPage>
    <Section title="Server"><SettingRow id="server" /><Button onPress={connect}>Connect</Button></Section>
    <Section title="Display"><SettingRow id="corner" /><SettingRow id="scale" /></Section>
  </SettingsPage>,
);
```

An id `mod.json` does not declare is `UnknownNameError`, as `settings.get`'s.

The handle: `update(element)` shows another element in the same place (components keep their state where they match),
`unmount()` takes it away (effects cleaned up, subscriptions ended), and `[Symbol.dispose]` is `unmount`, so
`using hud = mount(...)` ends with its block. A **window starts closed**: `open()` shows it, `close()` hides it (its tree
and state are kept), `isOpen` says which, and `mount(el, { open: true })` opens it at once.

Mount from the top of the module, a handler or an effect; not while a component renders.

### A debug page

A `DebugPage` is a page of the mod's own for what it shows while you test it (a table of what it sees, switches to show
more), without a window of its own or a key of its own to manage. Mount it once; it **starts closed**, and only the
player opens and closes it:

- **Mods > the mod > Debug**, a line at the bottom of its About section, there while the page is mounted. Enter (or a
  click) opens it over the whole screen; Back (Esc, B, a right click, its close box) comes back to the mod's page in the
  Mods tab, on its Debug line.
- **Its key in play.** While the page is mounted, the mod's page has an **Open debug page** keybind under its Settings,
  set by the player (no key and no button until then). The key opens the page; Back, or the key again, closes it back to
  the game. It is kept with the mod's settings (the host's row `$debugKey`, as the Sound volume is), not by the mod.

Back and its key close it as they close any window with the input ([Windows and the game's
input](#windows-and-the-games-input)). It is drawn as a fullscreen window: the game's title bar (its `title`, the mod's name), its body under it, the help of the
control with the focus and the prompts in the status bar at the bottom; it has the input while open (the game gets none).
`onOpen` and `onClose` hear the player, and the handle's `isOpen` follows them (`open()` and `close()` do nothing for it).
**Render its contents only while it is open**, so that a closed page costs no frame: closed, nothing of its tree is sent
to the renderer or drawn, but a component that polls (`useGame`, `useFrame`) still runs while it is rendered.

```tsx
function Debug() {
  const [open, setOpen] = useState(false);
  return (
    <DebugPage title="Enemies" onOpen={() => setOpen(true)} onClose={() => setOpen(false)}>
      {open ? <EnemyTable /> : null}
    </DebugPage>
  );
}
mount(<Debug />);
```

[enemy-names](examples/enemy-names) has one: the enemies it sees in a table, and a toggle for those it gives
no label.

### The HUD with the game's

A HUD root is shown **with the game's own HUD**: while the game hides its HUD (a cutscene, a movie, or the game's own
hiding of its 2D layer), the mods' HUD roots are hidden too, as the hearts are, and shown again with them. A root that
must stay, a speedrun timer or a recording overlay, is mounted with `hideWithGame: false`:

```tsx
mount(<Hud region="top-right"><Timer /></Hud>, { hideWithGame: false });
```

A mod's own [`hideGameHud()`](camera.md#pausing-the-game-and-hiding-the-hud) does not hide the mods' HUD (it is how a
photo mode keeps its own controls). The tree stays as the mod has it while hidden: nothing is unmounted, its state is
kept, and it is drawn again the frame the game's HUD is back. World roots and windows do not follow the game's HUD.

### The player's HUD layout

The player can move each HUD root of each mod to another region of the screen, or hide it, on the Mods tab's **HUD
layout** page ([Longshot's own registries](mods-together.md#longshots-own-registries)). The place is kept with the mod,
by the root's `<Hud id>` (or its place among the mod's HUD roots in the order mounted, when it gives none), and applied
as the UI is drawn: the mod's tree is not told, and nothing in it changes. Give each root an `id` and a `title` so the
page names it, and the player's choice stays when the mod mounts its roots in another order:

```tsx
mount(<Hud id="tracker" title="Item tracker" region="top-right"><Tracker /></Hud>);
```

### Windows and the game's input

A window open on the screen does not take the game's input: the player keeps playing (or using the title screen and the
game's menus) with it open, and the game gets its keys, controller and mouse as usual. A window **has the focus** (the
player's input) only when

- the player clicks it (its body or its title bar), or
- its mod mounted it with `focus: true` (`mount(el, { open: true, focus: true })`): it takes the focus each time it
  opens. Keep that for a window the player asked for that moment (a key of the mod's own that opens it), never for one
  that opens by itself.

While it has the focus the game gets none of the player's input and the mouse is free: the arrows (and the controller's
D-pad) move between its controls, Enter (and the button A is bound to) presses, the shoulder buttons move to the mod
windows open beside it (in a fullscreen window, or a window alone, they switch its `Tabs` instead, as PageUp and PageDown
do), and Esc (and B's button, a right click) closes it. A click outside every window gives the input
back to the game; the window stays open, dimmed, until the player clicks it again. The Insert menu (F1, Insert, the
controller's menu button) is over everything and has every input while it is open.

**Its place and size.** A window opens in the game's place for it (a cascade from the middle) unless it gives `x` and `y`,
its frame's top-left in virtual px; the game keeps it on the screen either way. The player drags it by its title bar, and
with `resizable` resizes it by its bottom-right corner (no smaller than 320 x 120). Where the player drops it, and its new
size, are the game's until the mod gives other `x`, `y`, `width` or `height` props; `onMove({ x, y })` and
`onResize({ width, height })` (its body's height, as the `height` prop) tell the mod once, as the drag ends, so it can keep
them and open the window there next time:

```tsx
const [view, setView] = useState(() => storage.global.get("window") ?? { x: 100, y: 80, width: 900, height: 600 });
const save = (v) => { setView(v); storage.global.set("window", v); };
<Window id="main" title="Notes" x={view.x} y={view.y} width={view.width} height={view.height} resizable
  onMove={(at) => save({ ...view, ...at })} onResize={(size) => save({ ...view, ...size })}>
```

**Fullscreen.** A window with `fullscreen` fills the whole screen (an ultrawide's too, past 1920 wide) between the title
bar the game draws, with the mod's name and its close box, and a **status bar** at the bottom where the game shows the
focused control's `help` on one line and the prompts (Choose, Select, Tab, Close): nothing the game draws for it is over its
body. The player can neither drag nor resize it, and `x`, `y`, `width`,
`height` and `resizable` are not used while it is set (they are again when it is taken off). It covers the game, so keep
it for a window the player opened on purpose to work in, such as a tool or a debugger behind a key of the mod's own, and
mount it with `focus: true`, so the game takes no input while it is open and Back (or its key again) closes it. Its body's size is the
screen's less the title bar and the status bar (1920 x 940 on a 16:9 screen at the default menu size; a larger menu size
makes the status bar taller): an `onLayout` on the Window (or on its content) says it, so the content can use the room
instead of a size of its own, and keeps its height inside it (what is taller scrolls). Its shoulder buttons (PageUp and
PageDown) switch the `Tabs` that holds the focus, or its first. The focus follows the same rules as any window's. The
[mod inspector](system-mods.md#the-mod-inspector) is one.

**The player closing a window always closes it.** Its close box, or **Back** while it has the input (Esc, the
controller's B, a right click), hides it at once, as the game draws it (nothing waits for the mod); the game keeps it
hidden and hands it no input; then `isOpen` is false and the Window's `onClose` is called once, as a notice: a mod cannot
keep it open, and `open()` (from `onClose` too) shows it again. The same holds for every window that has the input, a
fullscreen one and a [debug page](#a-debug-page) too, and the status bar (or the prompt strip under a floating window)
shows Close on Back for each.

- **A key the mod binds closes it too.** While one of its windows has the input, each key the mod binds (a keybind
  setting's, which its actions are on, and its debug page's key) closes that window, as Back does: the key that opened
  it closes it again, with no code of the mod's. Its action does not fire on that press, nor when the game has the input
  back while the key is still held: an action's key or chord held through the close presses nothing until it is let go.
  The window's own keys (the arrows, Enter, Esc, Tab, PageUp, PageDown) and the menu's (F1, Insert) never close it this
  way. A controller chord does not: B does.
- **What is open inside goes first.** Back in a text field being typed into ends the field (its text as it was before),
  and in a `Keybind` waiting for a key it gives up; the next Back closes the window. A key the mod binds is the field's
  text, or the key the `Keybind` binds, then.
- **Where the input goes.** Back to the game, or for a debug page opened from the Mods tab, back to the mod's page there.
  The press that closed it reaches neither the game nor the Insert menu: Esc closes the window and never opens the menu
  too, and a button held through the close reaches the game only once it is let go.
- **No confirming.** A mod cannot refuse or delay a close. A window with something not yet saved keeps it in the mod's
  state (or saves it in `onClose`) and shows it again the next time it opens.

[`link-hud`](examples/link-hud) opens its window by a key the player binds (a keybind setting and
`longshot/input`'s `action`, [Input](input.md#actions-keys-and-buttons-the-player-binds)), closed at the start and
without the focus:

```tsx
export const rupeeLog = mount(<RupeeLog />);
action("rupee_log").pressed.on(() => (rupeeLog.isOpen ? rupeeLog.close() : rupeeLog.open()));
```

A mod's keys reach its actions only while the game has the input; while the window has the focus its key closes it
anyway (as Back does: above), so the same key opens and closes it, and the action is not pressed again by the key that
closed it.

## World: labels over the world

```tsx
import { list } from "longshot/actors";
import { Column, Progress, Text, World, mount } from "longshot/ui";

const [enemy] = list({ type: "Enemy_Octorok" });
if (enemy && enemy.life !== null && enemy.maxLife !== null) {
  mount(
    <World at={enemy.actor} offset={{ x: 0, y: 1.5, z: 0 }} maxDistance={40}>
      <Column align="center">
        <Text size="small" weight="bold">Octorok</Text>
        <Progress value={enemy.life} max={enemy.maxLife} width={120} />
      </Column>
    </World>,
  );
}
```

(`life` and `maxLife` are null for an actor that has none, or when they could not be read.)

A `World` root is drawn over the game's picture, centred above where its point is on the screen (its bottom edge's
middle on the point), the same size at any distance, and under the HUD. **The game places it each frame, with no script
running**: `at` is a point (`{ x, y, z }` or `[x, y, z]`, metres, the game's axes with y up) or an actor (its handle, a
snapshot or event of it from `longshot/actors`, or its `key`), whose position the game reads each frame; `offset` is
added to it (an enemy's position is at its feet). A mod that keeps one label per enemy only says which enemies have one:
[enemy-names](examples/enemy-names) mounts a label as an enemy comes near and unmounts it as the enemy goes,
and sends nothing while the enemies only move.

It is hidden while its point is behind the camera or off the picture, while it is farther from the camera than
`maxDistance` (30 m by default, at most 1,000), while its actor is gone, and while there is no gameplay camera (the title
screen, a load); it fades out over its last `fade` metres (a fifth of `maxDistance` by default; 0 none).

**Behind walls.** The game tests each World root against the scene's own depth, the same picture the game drew, and
`occlude` says what happens when something of the scene is in front of it:

| `occlude` | Behind a wall, a hill, a pillar |
|---|---|
| `"hide"` (the default, or `occlude` / `true`) | hidden as a whole, tested at its point |
| `"fade"` | dimmed as a whole to under a third, still readable: a waypoint you want through walls but not over them |
| `"none"` (or `false`) | drawn as if nothing were there |
| `"depth"` | drawn in the scene: each of its pixels hidden where the scene is nearer than its point, so a pillar in front cuts it at the pillar's edge ([below](#in-the-scene-occludedepth)) |

```tsx
<World at={chest.position} offset={{ x: 0, y: 1, z: 0 }} occlude="fade">
  <Badge color="accent">Chest</Badge>
</World>
```

For `"hide"` and `"fade"` the test is the point itself and four around it, so a label half behind a corner is half
faded; it comes a frame or two late and eases over about a tenth of a second, so a label passing a pillar does not blink. A root that just appeared
fades in once the first test of it is in. The point is where the label stands, not the label itself: a label above an
enemy behind a low wall still shows when the enemy's head clears the wall. A frame with no 3D scene to test against (a
menu over the game, a movie) leaves the roots as they were.

While any mod has a World root, the game's log says once a second how many there are, how many are drawn, and why the
others are not, each by its first reason:

```text
mods: world: 3 roots, 1 visible; hidden: 0 behind, 1 off screen, 0 far, 0 gone, 0 no view, 1 occluded (the view: the game's matrix)
```

`far` is past `maxDistance` (or faded out), `gone` an actor no longer in the game's list, `no view` no gameplay camera,
`occluded` placed on the picture but behind the scene by the last depth test (hidden, or dimmed with `occlude="fade"`);
the end says what the frame's view was made from (the game's own view matrix, or its eye and target), or why there was
none. A label that never shows is then one line away from its cause.

- **Permission `gfx.world`** (the spec's 11.6): a World root is drawing in the scene, tested against its depth, as the
  world layer's shapes are ([World drawing](world.md)); `ui.hud` alone does not mount one. Following an actor needs
  `actors.read` too, as its handle comes from `longshot/actors`.
- **Display only**: a World never takes input or the focus, as the HUD. 64 roots a mod.
- **Depth-tested at its point, over the picture** (but with `occlude="depth"`): it is hidden or dimmed behind the scene as
  a whole, never cut by a wall's edge across the label, and it is drawn over the game's own picture, under the mods' HUD.
- Where it is comes from the game's own view and projection of that frame, read by the game at the frame's start
  (`docs/dev/reference/camera.md`), so a label is never more than the frame's own camera behind.

**Sized in the world.** `metres` gives the root a height in the world (0.05 to 100 metres): the game measures what that
height is on the screen at the root's point each frame, through the same view, and the root (laid out at its own size)
is scaled to it about its point, so it is smaller the farther it is, as a sign would be. Left out, the root is its own
size on the screen at any distance. Scaled below 5% or past 8 times its own size it stays at that; a root under 2 pixels
high is not drawn. `billboard` says it faces the camera, which is how every World root is drawn: a fixed orientation (a
sign on a wall, seen at an angle) is not built yet, so `billboard` changes nothing drawn today.

```tsx
<World at={signpost.position} offset={{ x: 0, y: 2, z: 0 }} billboard metres={0.6} occlude="fade">
  <Text weight="bold" outline>Kokiri Shop</Text>
</World>
```

The text is drawn at its own size and scaled, so a root a great deal larger than its own size is softer than one drawn at
it. The world layer's billboards ([World drawing](world.md)) are a single picture or line of text drawn inside the scene;
a World root with `occlude="depth"` is a whole layout drawn there.

### In the scene: occlude="depth"

```tsx
<World at={enemy.actor} offset={{ x: 0, y: 1.5, z: 0 }} occlude="depth">
  <Text weight="bold" outline>Octorok</Text>
</World>
```

The root is laid out and drawn as over the picture, but into a picture of its own, and the game draws that picture inside
the 3D scene as the world layer's billboards are drawn: standing on its point and facing the camera, its bottom edge's
middle on the point, as large on the screen as it would be over the picture (the same at any distance), or `metres` high
in the world. Each of its pixels is tested against the scene's depth at the depth of its point (with the world layer's
small bias, so the ground under it or the surface it stands on does not cut it): a pillar in front of the point cuts the
label at the pillar's edge, in the same frame, with no easing. A label over an enemy behind a low wall shows above the
wall and is cut where the wall is.

Being part of the scene, it is drawn where the world layer draws ([World drawing](world.md#where-they-are-drawn)): after
the upscaler and under the game's own HUD, under the mods' screen effects after the upscale (a colour grade applies to
it), in frame generation's made frames, and not at all on a frame with no 3D scene (a menu over the game, a movie).
`maxDistance` and `fade` work as for the others. With `metres` it is exactly that high in the world (no 5% to 8 times
limit), drawn from its picture at its own size, so a label seen near is softer.

**What it costs.** Nothing while no mod has such a root. From the first one: one picture of 2048 x 1024 texels (8 MB of
video memory) that every such root of every mod shares, a cell each, let go about 600 frames after the last one goes;
each frame the game clears it and draws the labels into it (one small render pass), and the world layer draws one quad a
label. Nothing is read back, so it is not a frame late as `"hide"` is.

**When to pick it.** For a label that should look like part of the world: a name over an enemy, a sign by a door, a tag on
a chest. Keep `"hide"` or `"fade"` for a marker that must stay whole and readable, and for a great many labels: at most
64 roots are drawn in the scene at once (and fewer when they are large); a root that finds no room, or a game that cannot
draw it in the scene (an HDR window, or the world layer turned off with `RX_VK_WORLD=0`), is drawn over the picture as
`"hide"`, said once in the log.

### What a game run must confirm

`occlude="depth"` and the depth test of `"hide"` and `"fade"` are drawn by the renderer and tested without the game
(the game side's prop and snapshot, the renderer's placement math and its atlas, the depth test's math, the fake game),
not yet seen in a game run. One run with [enemy-names](examples/enemy-names) in
Kokiri Forest and at the Deku Tree, on the game's own upscale and on DLSS or FSR:

1. **The cut**: a label behind a tree trunk or a pillar is cut at its edge, in the frame the camera moves, and is whole
   when nothing is in front of its point (the bias: neither the ground nor the enemy's own head cuts it).
2. **The place and size**: with `occlude` switched between `"hide"` and `"depth"`, the label is in the same place and
   the same size (its bottom edge's middle on the point; the picture's scale on the window and its bars).
3. **The colours**: its text, outline and bar the colours they are over the picture, with no dark fringe at their edges
   (the atlas's colour unmultiplied, sRGB made linear), on an sRGB window image and on a UNORM one.
4. **Appearing and changing**: a label that appears, changes size (its health) or goes shows no stray picture, at most
   a frame missing; the same with frame generation on.
5. **The cost**: the frame time with 32 labels in the scene against 32 with `"hide"`, inside the 2% band; with none,
   nothing (the log has no `their atlas made` line); the atlas let go after the last one (`their atlas let go`).
6. **An HDR window**: the labels drawn over the picture as `"hide"`, said once.
7. **`"hide"` and `"fade"`**: a label over the picture whose point goes behind a wall is hidden (or dimmed) a frame or two
   later, eased, and the `mods: world:` line counts it `occluded`.

`project(position)` gives a point's place on the screen yourself, for a marker of your own on the HUD: `{ x, y, visible,
behind }` in the 1920x1080 virtual space ([Style and layout](#style-and-layout); a picture wider than 16:9 is 1080 high
and wider than 1920), `visible` false behind the camera or off the picture, `behind` true behind the camera (`x` and `y`
are then far off the picture on the side the point is on, for an arrow at the screen's edge), or `null` with no gameplay
camera. It needs `state.read`, and is the frame's view: call it in `update` or a `useGame` selector.

## Slots: mods' UI together

A mod declares an extension point with `<Slot name="...">` (a `Column` unless `as` says `"Row"`, `"Stack"`, `"Grid"`,
`"Scroll"`, `"Section"`, `"Button"` or `"Badge"`). Any mod fills it:

```tsx
// in "mooki/coop-room"
<Window id="room" title="Room"><Slot name="player-extras" as="Row"><Text>Players</Text></Slot></Window>

// in another mod
mount(<Badge color="accent">Voice on</Badge>, { surface: "slot", mod: "mooki/coop-room", name: "player-extras" });
```

The slot shows its own children first, then the fillers' roots, the mods in load order. A filler's tree stays its own:
its handlers are called in its own runtime, and the owner never sees them. A slot no running mod declares shows nothing
(the root waits for it); a mod that stops takes its roots out of every slot. A mod declares at most 64 slots and fills
at most 16.

## Hooks

Hooks are called only while a component renders, at its top, **in the same order every render**: never in an `if`, a
loop, a callback or after an early `return`. A different order is a fault that says which hook moved.

| Hook | Does |
|---|---|
| `useState(initial)` | `[value, set]`; `set(v)` or `set(prev => next)`; a value that is the same (`Object.is`) changes nothing |
| `useReducer(reducer, initial, init?)` | `[state, dispatch]` |
| `useRef(initial)` | `{ current }`, the same object every render |
| `useMemo(fn, deps)` | `fn()` again only when a dep changed |
| `useEffect(fn, deps?)` | `fn` after the frame's batch is committed; the function it returns is its cleanup, run before it runs again and when the component goes. No deps: after every render; `[]`: once |
| `useGame(selector, isEqual?)` | `selector()` now, and again at each `update`; the component renders again only when the value changed: by default `Object.is`, or for two plain objects or two arrays their own keys' values one level deep, so a new `{ life, rupees }` each update is fine. `isEqual(previous, next)` decides instead when given (`true`: the same, no render), for a deeper value or a coarser test. The selector's calls need their permissions (`state.read`) |
| `useSetting(id)` | `[value, set]` of one of the mod's [declared settings](settings.md) (`longshot/settings`' `get`, `set` and `changed`, typed from `mod.json` by `Longshot.exe mod types`; `set(null)` puts back its default); renders again when it changes, by the player, the mod or a loaded save |
| `useEvent(event, fn)` | `event.on(fn)` for the component's life, for any event of the API (`update` of `"longshot/game"`); `fn` may change between renders without subscribing again |
| `useFrame(fn)` | `fn(frame)` every game frame (`{ frame, dt }`), for animation: the one hook that costs every frame |

A component renders again when its state changes, when a `useGame` value or a `useSetting` it reads changes, or when
its parent renders it with different props (compared shallowly: a component given the same props is skipped).

Props made anew each render (a row read from the game every frame, `{ ...row }`) are never the same shallowly. Wrap
such a component in **`memo(component, isEqual?)`**: it renders again only when its props changed **by their parts**
(plain objects and arrays a few levels deep, a function by itself), or when `isEqual(before, now)` says so when given
(`true`: the same, no render). Its own state, `useGame` and `useSetting` still render it. A callback prop must be the
same function each render for this to skip (`useMemo(() => fn, [])`). The Insert menu draws each row this way: a frame
with no change draws none again.

```tsx
const Line = memo(function Line({ row }: { row: { name: string; value: number } }) {
  return <Text>{`${row.name}: ${row.value}`}</Text>;
});
```

## Style and layout

Style is **tokens, not CSS**, and an unstyled mod already looks like the Insert menu:

- `color`: `"accent"`, `"muted"`, `"danger"`, `"ink"` (the text's own) or `"#rrggbb"` (`Text`, `Badge`, `Progress`,
  `Divider`, `Icon`, `Section`);
- `size` (`Text`, `Icon`): `"small"`, `"body"`, `"large"`, `"title"` or 8 to 96; `weight`: `"regular"` or `"bold"`;
  `outline` (`Text`, `Badge`, the containers): a fine border, or a text outline over the game.

**Layout is a flexbox subset**: `Row` lays its children across, `Column` (and most containers) down, `Stack` over each
other, `Grid` in equal cells. `gap` and `padding` (a number, `[vertical, horizontal]` or `[top, right, bottom, left]`,
0 to 512), `align` (across: `"start"`, `"center"`, `"end"`, `"stretch"`), `justify` (along: and `"between"`,
`"around"`), `grow`, `width`, `height`, `wrap`. Sizes are virtual px of a 1920x1080 screen, scaled to the picture and
ultrawide-aware. **Focus and controller navigation are automatic**: the game builds the order from the layout; a mod
can hint (`focusKey`, `autoFocus`) but not break it.

## Performance

- **An idle tree costs nothing a frame.** Nothing runs and nothing is sent until state changes. The reconciler listens
  to `update` only while a `useGame` is mounted (and then runs just the selectors), and to `frame` only while a
  `useFrame` is.
- **One batch a frame at most.** State set anywhere in a frame (handlers, listeners, effects of the last frame) is
  rendered together at the end of the frame's `update`, and only what changed is sent: a changed text is one op.
- Keep `useGame` selectors cheap and return what you show, not the whole record: `useGame(() => player.state()?.rupees)`
  renders again only when the rupees change.
- `useFrame` renders every frame if it sets state: use it for animation only, and unmount what is not shown.
- Give lists keys. A `List` is drawn virtualised, but every item is a component the reconciler keeps: thousands are fine,
  tens of thousands are not (a mod has at most 2,000 nodes).
- **Budgets.** The flush that renders a frame's changes is a callback: 5 ms of CPU time, as any. Most of it is the
  reconciler's JavaScript, not the host: a `<List>` row renders again only when its item's own fields, its index (when
  `render` takes it) or `render` changed, so a list made anew each update with one row changed costs one row; a HUD
  whose every row changes each frame costs some 30 us a row (in the C harness: a 200-row one is past 5 ms). The **first** one (every tree the
  mod mounted as it started, rendered when the reconciler's code runs for the first time) is part of the mod's start,
  as its entry module is: it may take 50 ms (`MODUI_FIRST_FLUSH_NS`), and its time is not counted in the frame's 8 ms. A
  first render over 2 ms is said in the log with how much of it was the game applying the batch. A large UI that builds
  up later (a window opened with hundreds of rows) is a later flush: build it over a few frames, or keep it mounted
  closed from the start.

## Errors

- A component that throws while it renders, an effect, a handler or a `useFrame` function that throws, is a **fault of
  the mod**, logged with the component's name and where it was (`longshot/ui: <Bomb> threw while it rendered:
  RangeError: boom (in App > Bomb)`). A component that throws while it renders takes its mount down (the other mounts
  stay); three faults in a minute stop the mod, as for any callback.
- What the game's host refuses (a prop an element does not take, a value out of range, a cap passed) refuses the whole
  frame's batch: nothing of it is shown, the log says which op and why, and it is a fault. The reconciler then sends its
  trees again from the start the next frame.
- Hooks out of order, a hook called outside a component, two siblings with one key, and an element called as a function
  (`Text({})`) throw at once with what to do instead.

## Limits

Per mod: 2,000 nodes (a string's `Text` counts), 4 windows, 8 HUD roots, 64 World roots, one settings page, 64 slots
declared and 16 filled, a tree 64 deep, 4 KiB of text a node, 8 KiB of props a node, 8,192 ops and 1 MiB a batch; 64
image files and 16 MiB of them decoded (an image 2,048 px a side and 4 MiB at most); 10,000 draw commands a canvas,
20,000 a mod's canvases. Text is plain text: no markup, no links.

## Testing in the fake game

`Longshot.exe mod test` runs a mod's UI as the game would: its batches are applied with the game's host's rules (a batch the
game would refuse is refused here too, as a fault), and `game.ui` reads the tree and acts as the player. Actions are
events the mod gets at its next frame, so step a frame after one; the UI itself shows from the end of the first frame.

```js
export default {
  "the window lists rupee changes": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    assert.equal(game.ui.text(game.ui.hud()[0]), "3 / 3 hearts 5 rupees");
    game.input.holdKey("F7");           // the window's key (its keybind setting)
    await game.frames(2);
    game.ui.click("rupee-log");         // the player gives it the input
    game.ui.press("Clear");             // a Button by its label
    await game.frames(1);
  },
};
```

| `game.ui.` | Does |
|---|---|
| `text(node?)` | the text under a node, or on the whole screen, joined by spaces |
| `find(query)`, `findAll(query)`, `query(query)` | nodes shown: a string matches a `Text`'s text or a `Button`'s or `Badge`'s label, a RegExp tests it, `{ type, text, label, title, id, placeholder, props }` matches fields; `find` wants exactly one and prints the screen when not |
| `debugPage()`, `openDebugPage(from?)`, `closeDebugPage()`, `setDebugKey(key)`, `debugBackTo` | the debug page: `{ root, title, open, from }` (null without one); the player opens it from its Debug line (`"mods"`, the default) or by its key (`"key"`, once `setDebugKey("F9")` set one; `game.input.holdKey("F9")` does too, and closes it again); `closeDebugPage()` says where the player is then: `"mods"` (the mod's page in the Mods tab) or `"game"` |
| `hud()`, `window(id)`, `windows()`, `settingsPage()`, `fills()`, `mounts()` | the surfaces (`hud()` the roots shown: while `game.setGameHudShown(false)` says the game hides its own HUD, only those mounted with `hideWithGame: false`) |
| `worlds()` | the World roots, each placed as the game places it this frame: `{ root, at, offset, maxDistance, fade, occlude, visible, billboard, metres, metresPx, point, x, y, fx, fy, depth, distance, alpha }` (`metresPx`: its `metres` as the height on the screen at its point, which the game scales it to; 0 without; `point`: its `at` plus its `offset`, where an `occlude="depth"` root stands in the scene, null while hidden), through the fake camera (`game.camera.set({ position, target, fov, aspect })`: from (0, 1.6, 3) toward (0, 1, 0), 50 degrees, 16:9 until set) and the actors a test placed (`game.setActor(key, { position })`) |
| `press(target, index?)`, `change(target, value)`, `submit(target, text?)`, `focus`, `blur`, `layout(target, size?)` | the player's actions (`layout`: the size the game laid a node out at, which its `onLayout` hears; left out for a `fullscreen` Window, the screen's: 1920 x 940, between the title bar and the status bar); each throws when the game could not send it (no handler for it, disabled, on the HUD, in a closed window) |
| `batch(windowId)` | a window's tree as it is now, as one batch of ops (JSON text: create, text, insert, mount) the game's host takes: `tests/test_modui_layout.py` lays the mod inspector's out with the game's own host and layout |
| `close(windowId)` | the player closes a window (its close box, Esc): hidden at once, the game has the input back, and the mod hears `close` at its next frame |
| `back()` | the player's Back (Esc, B, a right click): the window or the debug page with the input closes, as `close` and `closeDebugPage` do; says what closed (its id, `"debug"`, or null when none has the input). `game.input.holdKey` of a key the mod binds closes it the same way while it has the input, and its action is not pressed by it |
| `move(windowId, { x, y })`, `resize(windowId, { width, height })` | the player drags a window and drops it (kept on the 1920x1080 screen), or resizes a `resizable` one (320 x 120 at least): its `onMove` or `onResize` hears it at its next frame; a `fullscreen` window throws, as the player cannot |
| `pointer(target, { x, y, kind })` | the pointer over a Canvas (the one shown when target is undefined) of the window with the input, in its own virtual px; `kind` `"move"` (the default), `"down"`, `"up"` or `"leave"` |
| `click(windowId)`, `clickOutside()`, `focused()` | the player clicks a window (it has the focus from then on: the game reads no input and no key reaches an action, as in the game) or outside every window (the game has it back); the id of the window with the focus, or null |
| `canvas(target?)` | a Canvas's draw list as the game draws it, its commands as objects in order (`{ op: "circle", x, y, r, fill, stroke, lineWidth }`...); the one Canvas shown when no target |
| `image(target?)`, `images()` | an image as the game would show it, read from the mod's folder with the game's caps: `{ src, state: "ready" or "failed", width, height, bytes, why }`; by an Image node, a query or its src |
| `commits`, `lastBatch`, `refused` | the batches applied, the last one, and why each refused one was refused |
| `toString()` | the screen as indented text, for messages |

The fake game reads the images at once (the game a frame or two later) and checks each PNG's header, not its pixels.

`game.setSetting(id, value)` changes a declared setting as the player does (before `start()` too: a test picks a
setting the mod reads at its first render), and `game.setting(id)` reads one. The examples
[link-hud](examples/link-hud), [minimap](examples/minimap) (a Canvas, an Image and an Icon) and
[ui-cases](examples/ui-cases) (the reconciler's own cases: keys, effects, faults, slots, settings, canvases)
show each helper.

## How it works

`longshot/ui` is JavaScript Longshot ships (`game/modapi/ui/runtime.js`), run inside the mod's own runtime the first time
the mod imports it, so a bug in it harms only that mod and it adds no trusted native code. It keeps a tree of fibers
(one per element), runs the components that changed, compares their output with the last render's (by key, or place),
and turns the difference into the channel's ops: `create`, `set` (only the props that changed), `text`, `insert` (the
fewest moves), `remove`, `reset`, `mount`, `unmount`, `slot`, `draw` (a Canvas's list). Handlers never leave the mod: a
node gets `"onPress": true`, and the game's events (`[nodeId, "press", payload]`) come back at the next frame to the
function the reconciler holds. The fake game evaluates the same source. Contributors: [the channel](ui-channel.md) and
[the API schema](api-schema.md#modules-implemented-in-javascript).
