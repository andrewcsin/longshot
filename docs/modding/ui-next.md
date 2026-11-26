# Mods' UI, next: UI2

UI2 is the next version of the mods' UI: the same components, hooks and reconciler as [`longshot/ui`](ui.md), over a
small set of **primitives** whose layout, text, focus and drawing the game does in Rust, styled by **interned styles**
with **states** and the player's **theme tokens**, and a **kit** of ready controls written in TypeScript over them. Its
modules are `longshot/ui/next`, `longshot/ui/next/jsx-runtime` and `longshot/ui/next/kit`.

> **Status: a spike, off by default.** UI2 runs only with the switch `LONGSHOT_UI2=1`; without it (every player's
> game today) its commits throw `NotAvailableError` and nothing of it runs. It is built beside `longshot/ui`, which is
> unchanged and is what to use for a mod you ship. Its surface is not frozen: the mod API has not shipped, and UI2 will
> replace `longshot/ui` (the plan is [game/DESIGN.md](../../game/DESIGN.md), "The mods' UI in Rust"). Not in it yet:
> nothing the old one has.

## A first HUD and window

`tsconfig.json` as [the guide's](scripting.md#typescript-settings), with `"jsxImportSource": "longshot/ui/next"` (the
game compiles every `.tsx` the same way whatever it says; the line is for the type checker):

```tsx
import { Box, Text, Window, mount, styles, useGame } from "longshot/ui/next";
import { Button, Card, Row, Progress } from "longshot/ui/next/kit";
import player from "longshot/player";

const s = styles({
  hud: { padding: "$space.3", gap: "$space.2", background: "$shade", borderRadius: "$radius" },
  hearts: { color: "$danger", fontSize: "$text.large", fontWeight: "bold" },
});

function Hearts() {
  const life = useGame(() => player.state()?.life ?? 0);
  return (
    <Box style={s.hud}>
      <Text style={s.hearts}>{life / 4} hearts</Text>
      <Progress value={life} max={80} />
    </Box>
  );
}
mount(<Hearts />, { surface: "hud", region: "top-left" });

const tools = mount(
  <Window title="Tools" width={600}>
    <Card>
      <Row justify="end"><Button onPress={() => tools.close()}>Close</Button></Row>
    </Card>
  </Window>,
);
```

A HUD root, the settings page and any root that is not a `Window` or a `World` say their surface in `mount()`'s options
(`surface: "hud"`, `"settings"`, `"slot"`); a `Window` is a window unless it says `"debug"` (a
[debug page](ui.md#a-debug-page)), and a `World` goes on the world. A HUD root's options: `region`, `id` and `title`
(its name and label in the Mods tab's HUD layout, where the player may move it to another region or hide it), `anchor`
and `margin`, `hideWithGame`. A slot's: `mod` and `name` (the slot's owner and its name). Permissions are
`longshot/ui`'s: `ui.hud`, `ui.window`, `ui.settings`, and `gfx.world` for a `World`.

## The primitives

| Primitive | What it is |
|---|---|
| `Box` | a flex (or grid) container; everything a box looks like is its style |
| `Text` | text (its children), shaped by the game: complex scripts, bidirectional text, emoji; `maxLines` cuts it with an ellipsis |
| `Image`, `Icon` | a PNG of the mod's folder (`src`, `fit`, `tint`); a built-in icon (`name`) in the text's colour and size, or the game's picture of an item (`item`: `"Item_Bomb"`), `tint` either's |
| `Pressable` | what the focus reaches and the player presses (`onPress`), with any children; its states are its styles' |
| `List` | a virtualised list: `items` (or `count`), `itemSize`, `render(item, index)`, `keyOf`, `selected`, `onPress`, `onChange`, `onRange` |
| `Slider`, `Choice`, `Keybind`, `TextInput` | the inputs: controlled (`value`, `onChange`), each with `disabled`, `label`, `help`, `focusKey`, `autoFocus`, `onFocus`, `onBlur`, `onReset` |
| `Scroll` | its children scrolled (`axis`: `"block"`, `"inline"`, `"both"`; `follow: "end"` for a log) |
| `Canvas` | free drawing, `onDraw(d)` as [longshot/ui's](ui.md#free-drawing-canvas), its colours tokens too (`"$accent"`) |
| `ButtonPrompt` | the player's controller's glyph for an action, or a key cap (`action`, `keyName`) |
| `Window` | a window: `title`, `x`, `y`, `width`, `height`, `resizable`, `dock` (`"top"`, `"bottom"`, `"start"`, `"end"`), `passInput`, `onClose`, `onMove`, `onResize` |
| `Tabs` | `titles` and its panels as children, the `selected` one shown (`onChange`; without `selected` it keeps its own) |
| `World` | a label over a point of the world: `at` (a point, or an actor the game follows), `offset`, `maxDistance`, `fade`, `occlude` (`"hide"`, `"fade"`, `"none"`, `"depth"`: drawn in the scene), `metres`; display only |
| `Slot` | a place other mods fill by its `name` (`mount(el, { surface: "slot", mod, name })`), as tall as they are; their controls join its window's focus |
| `ModPage` | another mod's settings page drawn in its place (`of`: its id), with its own events |
| `Compare` | a before and after split: its two children over each other, each on its side of a divider the player drags (`value`, 0 to 1, `onChange`; Left and Right while it has the focus) |

A `Slider` shows its value at its end: its own text of the step (`options`: `"Native"`, `"Auto"`) or the number and its
`unit`. A `Window` with `fullscreen` fills the screen and is never dragged. A `Scroll` keeps its `selected` child (an
index) in view, and a `Scroll` or a `List` with `follow: "end"` stays at its end until the player scrolls back from it.

The game does the behaviour of each in Rust: hovering and pressing, dragging a slider or a window, typing into a text
field (with the IME's composition), scrolling, the focus. The mod hears what the player did as events, as with
`longshot/ui`, and the values shown are the mod's.

## Styles

`styles({...})` makes styles once and gives their ids; a node's `style` names one, or a list (later ones win), or
gives a plain object, which is interned the same way the first time it is seen:

```tsx
const s = styles({
  item: {
    flexDirection: "row", gap: "$space.2", padding: { left: "$space.4", right: "$space.4" },
    minSize: { height: "$row" }, borderRadius: "$radius", border: 2, borderColor: "#00000000",
    hover: { background: "$selected" },
    focus: { borderColor: "$focus" },
    press: { background: "$accent", color: "$accentInk" },
    selected: { fontWeight: "bold" },
    disabled: { opacity: 0.45 },
  },
});
<Pressable style={[s.item, done && { color: "$muted" }]} selected={chosen} onPress={pick}>...</Pressable>
```

- **States.** `hover`, `focus`, `press`, `selected` and `disabled` are blocks of properties that apply, in that order
  over the base, while the node is in that state: a `Pressable`'s own, or for anything inside one, its nearest
  `Pressable`'s (a `Text` in a button turns the button's pressed colour). Nothing runs in the mod for them: the game
  resolves them as the player moves.
- **Interned.** Each distinct definition is one id, sent to the game once with the first node that names it. Those of
  `styles()` are kept for the run; a plain object given as a `style` is counted by the nodes that name it, and let go
  (the game told, at the end of the frame's batch) once none does. A mod holds 4,096 at a time: make the lasting ones
  with `styles()` at the top of a module, and give widgets their changing numbers as props (`value`) rather than a new
  style each frame, which costs a definition sent and resolved each time.
- **Tokens.** A colour is `"#rrggbb"`, `"#rrggbbaa"` or a theme token: `$ink`, `$inkBright`, `$muted`, `$accent`,
  `$accentInk`, `$danger`, `$surface`, `$surfaceRaised`, `$surfaceSunken`, `$border`, `$focus`, `$shade`,
  `$selected`. A length is virtual px of the 1920 x 1080 screen, `"n%"`, `"auto"` or a size token: `$text.small`,
  `$text.body`, `$text.large`, `$text.title`, `$space.0` to `$space.8`, `$radius`, `$row`. Tokens are sent as tokens
  and resolved by the game against the theme the player chose (the Menu theme: Modern dark or Classic), so a mod
  styled by tokens follows it, and a theme change costs the mod nothing.
- **The keys are the libraries' own.** A resolved style is taffy's `Style` (the layout), parley's text properties and a
  small visual of UI2's (fill, border colour, corners, shadow, opacity); each key is one of those fields by its own name,
  camelCase, so what taffy's and parley's documentation say of a field holds here. The sides (`padding`, `margin`,
  `inset`, `border`) are physical: one length, or `{ left, right, top, bottom }`, a side left out keeping what it had;
  sizes (`size`, `minSize`, `maxSize`, `gap`) one length or `{ width, height }`. `direction: "rtl"` (inherited) runs a
  row from the right, puts `start` alignment on the right and lays Arabic or Hebrew out as it should. A CSS name is
  refused with UI2's (`width` is `size: { width }`, `borderWidth` is `border`).

The properties, by what they are part of (their values and ranges are [the wire format's](../../game/DESIGN.md),
game/DESIGN.md, "Styles"; the types say each):

- **taffy's layout**: `display`, `boxSizing`, `position`, `direction`, `overflow`, `inset`, `margin`, `padding`,
  `border`, `size`, `minSize`, `maxSize`, `aspectRatio`, `alignItems`, `alignSelf`, `justifyItems`, `justifySelf`,
  `alignContent`, `justifyContent`, `gap`, `flexDirection`, `flexWrap`, `flexBasis`, `flexGrow`, `flexShrink`,
  `gridTemplateRows`, `gridTemplateColumns`, `gridAutoFlow`, `gridRow`, `gridColumn`. A `Box` runs its children
  across (taffy's and CSS's `row`); a `Window`'s and a `Scroll`'s run down unless their style gives `flexDirection`;
- **parley's text** (inherited): `color`, `fontSize`, `fontWeight`, `fontStyle`, `lineHeight`, `letterSpacing`,
  `wordSpacing`, `textAlign`, `textWrapMode`;
- **the visual**: `background`, `borderColor`, `borderRadius` (one length, or `{ topLeft, topRight, bottomRight,
  bottomLeft }`), `boxShadow` (`{ x, y, blur, spread, color }`), `opacity`, `accent`.

## The kit

`longshot/ui/next/kit` is TypeScript Longshot ships, each control a composition of the primitives and `styles()` a mod
could write itself: `Row`, `Column`, `Stack` (its first child in the flow, the rest over it), `Grid` (`columns`),
`Spacer`, `Divider`, `Section` (`title`), `Card`, `Badge` (`tone`), `Progress`, `Button`, `Toggle`, `Field` (a label and
a control in the menu's row) and `SettingRow` (one of the mod's [declared settings](settings.md) as its standard row,
bound to its value). The containers take `gap`, `padding`, `align`, `justify`, `wrap` and `grow` as props; every control
takes a `style` given after its own, so a mod restyles one without copying it. The game compiles the kit the first time a
mod imports it in a run, as it compiles a mod's own TSX.

## Lists: only the rows that show

```tsx
<List items={log} itemSize={44} keyOf={(e) => e.id} render={(e) => <Text>{e.text}</Text>} selected={at}
  onChange={(i) => setAt(i)} style={{ size: { height: 600 } }} />
```

Every row is `itemSize` virtual px along the list, so the game knows where each is without making it: it says which
rows show (with some to spare) as the list scrolls, and the `List` renders those alone. Ten thousand rows cost the
twenty that show, in the mod's script and in the game. Each row is a component of its own (it may use hooks). Up and
Down walk the list row by row, past its view too, which scrolls the row reached into it.

## Measuring

`measure(text, style?)` is a text's size as the game lays it out, `{ width, height }` in virtual px: its fonts, its
shaping (a ligature, an Arabic word's joined letters), its line height, one line a line of the text. `onLayout` on any
node gives its laid-out size, from the game's own layout, when it changes. A `Canvas`'s `d.measure` is the same
measure.

## The focus: the controller's navigation

There is one focus model, the Insert menu's: the arrows and the D-pad move the focus to the nearest control that way on
the screen (a `List` row by row), Enter and A press, Left and Right change a `Slider` or a `Choice`, the shoulders and
PageUp and PageDown switch a window's `Tabs`, Back closes what is open inside before the window. The mouse hovers and
clicks; typing goes to the text field with the focus. A mod hints with `focusKey` and `autoFocus`; it cannot break the
order, which is the layout's.

## Testing it: game.ui2

`Longshot.exe mod test` runs UI2 headless with the game's own layout and text, so a test reads real sizes:

| `game.ui2.` | Does |
|---|---|
| `tree()` | the mod's mounted roots as the game has them: each `{ mod, root, surface, closed, node }`, a node `{ id, kind, text, value, children }` (`text` a Text's, `value` an input's) |
| `layout(target)` | a node's laid-out box (`{ x, y, width, height }`, virtual px): what its `onLayout` hears |
| `press(target)` | the player presses a `Pressable` (or a kit control) by its text or a query, as `game.ui.press` |
| `nav(dir)` | the player's arrow or D-pad (`"up"`, `"down"`, `"left"`, `"right"`): the focus moves as in the game |
| `snapshot()` | the screen drawn by the reference renderer, as PNG bytes: compare against a file of the mod's |

Actions are events the mod gets at its next frame, as with `game.ui`: step a frame after one. The fake game turns
UI2 on whatever `LONGSHOT_UI2` says. [ui-next-demo](../examples/ui-next-demo) has a test of each.

## The switch

`LONGSHOT_UI2=1` turns UI2 on for a run: the game side checks and keeps the mods' UI2 trees, a UI thread lays them out
and draws them at each present, and the renderer draws its list over the game, after frame generation, under the
Insert menu. Off (the default), `longshot/ui/next`'s imports work and its components render, but its commits throw
`NotAvailableError`, so a mod can tell: use `longshot/ui` for anything a player should see.
