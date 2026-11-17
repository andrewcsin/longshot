# Link's colours: the page

Longshot can draw Link's tunic and cap in a colour you choose. You pick it on a page of the Insert menu; the picture
changes while you pick, and the choice is kept for the next start. How the renderer does it, and what a game folder
needs for it, is in [Link's colours](../dev/reference/link-colours.md); this page is about using the menu.

## Open it

1. Press **Insert** (or **F1**, or **Esc**, as your Menu shortcut says) and go to the **Gameplay** tab.
2. Choose **Link's colours** and press **Enter** or **A** (a click works too).

The game keeps running behind the page, so pick a quiet place: a house, not the middle of a fight. If the page says **Not
found in this game**, this game folder has no colour table: your choice is still saved, but nothing changes on screen
until the game is built again with Longshot's builder.

## What is on the page

- **Parts** (left): what can be coloured. Today that is the Kokiri tunic, which is also Link's cap; more parts will
  join the list without changing the page.
- **Swatches**: the game's own colours first, then 23 named colours (Goron red, Zora blue, Gold, Pink, Purple, White,
  Black and more). The swatch in use has a white ring; the one the cursor is on has a gold frame and its name and code
  under the grid.
- **The square and the bar**: the square sets how much colour (across) and how bright (up); the bar sets the hue. The
  numbers beside them are H, S and V.
- **The hex box**: the colour as `#RRGGBB`. Type or paste `#RRGGBB` or `RRGGBB` (six digits, no `#abc`); a value that is
  not a colour is refused with a line saying why.
- **A warning** when the colour is very dark or very bright, since the tunic's shading is lost at the ends. It is a
  hint; you can keep the colour.

## With a controller

| Input | Does |
|---|---|
| D-pad | moves the cursor over the swatches (down from the last row reaches the hex box) |
| **A** | uses the swatch under the cursor (on the hex box: types in it, then A or Enter takes it) |
| **B** | cancels: back to the colour from before you opened the page, and closes it |
| **Start** | keeps the colour and closes (so does closing the menu) |
| **X** (hold) | shows the game's own colours; let go and yours is back |
| **Y** | resets to the game's own |
| **LB** and **RB** | the part before or after |
| **LT** and **RT** | turn the hue; hold to go faster (a tap is a fine step, a whole turn takes under two seconds) |
| **L3** (press the left stick) | the D-pad moves in the square instead (left greyer, up brighter, held to go faster); press again for the swatches |

The page has the same buttons as the rest of the menu: A and B are the buttons your Layout preset puts the Switch's A
and B on, and X and Y are the two face buttons left over (the top and the left one, as on a Switch).

## With the keyboard and mouse

| Input | Does |
|---|---|
| Arrows | the cursor over the swatches |
| **Enter** | uses the swatch under the cursor |
| **Backspace** | cancels, as B |
| **Esc**, or a right click | keeps and closes |
| **X** (hold), **Y** | compare, reset |
| **Q** and **E** | the part before or after |
| **Page Up** and **Page Down** | turn the hue |
| **Shift** and the arrows | move in the square |
| **Tab**, or a click on the box | the hex box (Enter takes the colour, Esc leaves it) |
| Click a swatch or a part | uses it |
| Drag in the square or on the bar | sets the colour while you hold the button |
| Wheel | turns the hue; with Shift, the brightness |

## Kept and undone

The colour is applied to the game as you pick, but only **Esc**, **Start**, a right click or closing the menu keeps it
(it is saved in `longshot_options.ini` as `link_tunic=RRGGBB`, or `link_tunic=off` for the game's own). **B** puts back
what you had when you opened the page; nothing is saved. For one run, `HOS_LINK_TUNIC=RRGGBB` (or `off`) is read over the
file and the file keeps your own choice.

A script can set it too: the control bridge's `link_tunic` setting takes `-1` (the game's own) or a number
`0xRRGGBB` (see [the control bridge](../dev/reference/control-bridge.md)).
