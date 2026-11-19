# The System page's controller guide

Pause menu → System shows the controller with a label for each action: the action's name, the icon of the input bound to
it, and a line from the label's bar to that input on the picture. The game draws it for its own Pro Controller and its own
controls. Longshot changes the picture (the controller in use, `nx2/prompt_faces.py`) and the controls (the Insert menu's
Controls page), so the lines, the labels' places and the frames round grouped buttons are worked out again at run time by
a solver, `host/prompt_guides.c` (issue 1211).

This page says what the solver is given, what it gives back, how it gets there, and what the host does with it.

## What the page is made of

All of it is in `PaSystemController_00` (`UI/Layout2Archive/Common.*.blarc`) and the textures it shows:

- **The guide textures** `ControllerGuide_Pro_00` to `_04` (BC4, 1555 × 1511, white on black): the bars beside the labels,
  the lines and the frames, drawn over the picture by `P_ControllerGuide_00`. Of them, only what is inside the capture pane
  `N_CapGuide_00` shows (guide y 215 to 1437); the title `A_Title_00` covers the top down to guide y 309.
- **The label rows**: one per Switch button (`N_ZL_00`, `N_BtnA_00` ...), each a `PaControllerKeyL_00` or `_R_00` part with
  the input's icon and the action's name, 8 a side. A's row has a second line under it (Dash, `T_GuideBtnA_00`), RS's too
  (Reset Camera). Each row shows once its action is unlocked (the game's progress): a new game shows 7 of them.
- **The stacks**: A with Dash, B X Y, the d-pad's four and RS with Reset Camera sit in alignment panes (`A_ABXY_00`,
  `A_ABXY_01`, `A_CrossKey_00`, `A_RStick_00`). The game stacks their shown rows by height, 5 apart, centred on the stack's
  y: a stacked row's own y is not used, its height is.
- **The texts**: each row's icon and name are strings of `LayoutMsg/PlusMenu_00.msbt`, found by label
  (`Pa_System_00-Pa_SystemController_00-Pa_BtnZL_00-T_GuideL_00` ...). B's and X's names are the labels `EndUp` and
  `Jump`, which the game's code asks for by name.
- **The strips** behind the labels (`P_Line*_01`), one per group of rows.
- **The five guide textures** show with their rows: `_00` from the start (ZL, LS, +, A B X Y, RS), `_01` with −, `_02`
  with ZR, `_03` with the d-pad, `_04` with L and R.

The solver works in the guide texture's pixels (x right, y down) for everything drawn, and in the layout's own units
(y up, one row 100) for the rows and strips. A label row's layout y maps to the guide's as `gy = 825.7 − 1.1107 · ly`.

## The solver's input and output

```c
int pg_solve(const PgFace *face, const int *bind, const PgArea *area, PgLayout *out);
void pg_draw(const PgLayout *l, uint8_t *img);
size_t pg_bc4(const uint8_t *img, int w, int h, int gobs, uint8_t *out);
```

- **`face`**: where each pad input is on this controller's picture, in guide pixels (`nx2/prompt_faces.py` `parts`, taken
  to the guide by `prompt_assets.guide_at`). A button or stick is round (centre and radius); a shoulder, trigger or back
  paddle is a point on the outline a line comes to from above (or, for a paddle behind a grip, from below). Boxes the lines
  keep off: a touchpad, a screen.
- **`bind`**: for each Switch button, the pad input its Input 1 is (the prompts follow Input 1). Input 1 is never empty
  and no input is on two buttons (`hos_bind`'s swap), but any button can be anywhere: the face buttons on the shoulders,
  the d-pad on the face buttons, a paddle on A.
- **`area`**: where lines may go. The default is what of the texture shows, less the title and a margin; the host can
  give its own when another screen shape shows more or less.
- **`out`**: each row's y and side, the strips' places and heights, the bars and line pieces as filled boxes, the dots at
  single controls, the frames, each line's points (for the checks), and how many conflicts and jumps the page has.
  `as_game` says the rows are where the game has them.

`pg_draw` rasters it white on black at the texture's size; `pg_bc4` encodes that as BC4 in the Switch 2's block-linear
layout, ready to go over `ControllerGuide_Pro_00`'s bytes.

The solver has no state and calls nothing outside itself: `tests/test_prompt_guides.py` compiles it alone.

## The rules it keeps

From the spec (issue 1211), in order of weight:

1. **No line crosses another, touches a control it does not go to, or runs through a frame.** A page with any of these is
   not clean.
2. **One bar and one line per group.** The controls bound together form a group: the four face buttons, the d-pad's four,
   L with ZL, R with ZR. Their labels sit together under one bar, and one line goes to a frame round them (a diamond for
   the face buttons and the d-pad, a box for a shoulder pair). A group of one has a line to its control, ending in a dot.
3. **Lines are level and upright only**, as few bends as will do, as short as will do.
4. **A label stays on its control's side**: the controls on the picture's right half have their labels on the right. A
   group stays whole on one side. Only when a side's slots run out does a label move across.
5. **The game's own controls give the game's own page**: with the Switch face and the default controls, the rows, sides
   and lines are the game's.
6. **A jump** (a level line arcing over an upright one) is the last resort, when no clean page was found in the time
   allowed. It never freezes the game looking for one.

## How it solves

### 1. Frames and groups

`make_frames` puts a frame round each group of controls with two or more of its members bound to rows. `make_clusters`
then gathers the label rows into **clusters**: the rows bound to one frame, or to one control, share a bar and a line.
A cluster's target is a frame or a control; RS's second line and A's Dash count as rows of their own.

The LS and RS rows are Move and Rotate Camera: the sticks themselves, whatever their clicks are bound to. So the solver
takes them as bound to the sticks, and a row bound to a stick's click (Open Menu on L3, say) joins that stick's group: one
bar, one line, not a second line to the same stick from the other side.

### 2. Sides

`assign_sides` gives each cluster a side. Each side has 8 slots (A's and RS's second lines on the right: on the left they go without them). Every way of placing the units on the two
sides that fits the slots is tried (there are few). A unit's cost is its rows times the distance from its control to its
bar, plus a heavy cost when the control is on the other half of the picture. A small cost per row moved off the game's
side breaks ties, so the default controls keep the game's sides. When no placement keeps every group whole, groups are
split by control, then by row, each split costing more.

### 3. Order and places

On each side the clusters are stacked top to bottom in an **order**. `place` turns an order into row places. It centres
each group on its control's height, by least squares with the rows in order (pool-adjacent-violators), then pushes the
rows back inside the page (440 down to −460) and one pitch apart. The game's own order keeps the game's rows.

The order matters most: a line from a label above another line's crosses it unless its control is above too. The solver
tries the game's order first, then the clusters sorted by their controls' heights, each of those put first on its side,
the far-out ones first, then moves of one cluster to another place on its side, from the best so far, while that
improves things and the tries last (`PG_TRIES`). The best few orders are kept in a pool, one for each page of lines
(orders that differ only by the clusters without a line, the back paddles of a picture without them, are one page).

### 4. Lines

Each order is ranked with **quick lines**. A cluster's line leaves its bar level, and `route` tries:

- straight across;
- one bend, coming down or up to a control;
- two bends, round to a control's side;
- three bends over a coarse grid of columns and heights.

Each candidate is scored by its length, `BEND` per bend, and `CONFLICT` for anything it crosses or touches. The lines are
laid one after another, each round the ones laid before it.

The best few orders (`PG_POOL`) are then laid in full: the best ranked first, then the clusters furthest in first (from
above, such lines never cross: each turns down before the next one's end. The quick lines rank it badly when only the
maze finds its way, and the maze's work would run out on the others first), then the rest. A line still in conflict is laid again by **`maze`**: an A* search
over a grid of `MG` pixels. A state is a cell, a direction and how far it has gone straight, so no piece is shorter than
`RUN` cells and no line turns back. Controls, frames and the area's edges are walls; other lines are soft, crossing near
one costs more.

`reroute` is PathFinder's **negotiation**. Each round, every line still in conflict is laid again round all the others.
Crossing a line costs more each round, and the cells fought over keep a cost of their own (their history). The best round
is kept, and a round with no gain ends it. Lines with no conflict stay as they are, so a clean part of the page is never
undone.

Only when lines still conflict after that does the **hop pass** run. A line may then cross another upright line straight
on, away from both lines' ends and corners, at `HOP_COST`, and the crossing is drawn as a jump.

The order with the fewest conflicts, then the fewest jumps, then the shortest lines, wins; the first clean one ends the
search.

### 5. What it checks

`path_conflicts` is the one judge, used by every stage. A line:

- stays inside the area;
- keeps `CLEAR` off controls that are not its own;
- keeps `FRAME_CLEAR` off frames that are not its own, except near its own end. There it may come as close as its own
  control is (a shoulder button just over the face buttons' frame: a line to it has to);
- keeps off the keep-out boxes;
- does not come back over its own pieces or turn back along its last one;
- keeps `GAP` off every other line's pieces, except two lines to the same end, which meet there.

### 6. Limits

The search is bounded so a page never holds the game up:

- `PG_TRIES` orders ranked;
- `PG_POOL` laid in full;
- `MAZE_POPS` states per maze search;
- `MAZE_BUDGET` states for the whole page;
- 8 negotiation rounds.

On a laptop CPU (Ryzen 7 6800H):

- a face's default page: 0.3 to 30 ms;
- the test's wild pages: 0.2 s on average, under 1 s at worst;
- drawing and encoding the page: a few milliseconds more.

## The tests

`tests/test_prompt_guides.py` compiles the solver and lays out every face (Switch, Xbox, PS4, PS5, Steam Deck) under
29 sets of controls:

- the defaults;
- swaps, split groups, shoulders on the face buttons, the picture upside down, small buttons, paddles, sticks on the face
  buttons, mirrored;
- 10 random ones;
- 8 "crazy" ones, with the four paddles and the Guide button always bound.

Every set follows the Controls page's swap rule, so none binds one input twice.

It fails a page with a conflict, a slanted piece, a loop or a turn back, rows closer than a pitch or outside the page,
jumps on the default controls, or default rows off the game's sides. On the Switch's defaults it also fails anything but
the game's own rows. It notes jumps and labels away from their controls' side. With `--renders <folder>` it draws every
page to a PNG, the area's edges and the title dashed; the keyboard face's labels are drawn too, each text moved off its
key icon as the host moves it.

```
python -I -B tests/test_prompt_guides.py --renders <folder>
```

`PG_DEBUG` (`-DPG_DEBUG`) prints the solver's steps and why a line conflicts.

## The keyboard face

A keyboard and a mouse are no controller to point at, so the keyboard face's System page has no picture and no lines: its
labels alone, in two columns (`nx2/prompt_assets.py` `LABELS_ONLY`, written as `prompts/keyboard/page.bin` and applied by
`host/prompts.c` `layout_runs`). The picture, the guide textures and their shadows move off the page; the rows and their
strips move in towards the middle. The solver does not run for it.

A word key (Ctrl, PgUp, Num0 …), W A S D for Move and the mouse for Rotate Camera are wider than the icon's slot.
`hint.bin` carries each icon's extra width and the label texts' panes (`PaControllerKeyL/R_00` `T_GuideL/R_00`), and the
host moves each side's texts off their icons by the widest extra the side shows, plus `LABEL_GAP`.

## In the game

`host/prompts.c` runs the solver when the face or the controls change, on a thread of its own, and keeps the last few
pages. At the start it lays the page out at once. It writes nothing with the Switch's picture and the Switch's own controls
(the game's page), nor for the keyboard face (labels only).

- **The lines**: the page drawn into the five guide textures, each with the lines of the rows its panes show, as runs over
  `Common.bntx` like the rest of the prompts' textures (written live into the game's texture pool, put back when the
  game's own page comes back).
- **The labels' panes**: each label goes in a pane of the side the solver gave it (`guide_assign`): its own when it can,
  A and RS on the right in theirs (their second lines under them). A label moved to another pane takes its texts with it:
  that pane's message labels are pointed at the label's strings, in the game's loaded copy of the messages (found in its
  memory). On the left, A and RS go without their second line (its pane scaled to nothing).
- **Showing with the game's progress**: Y, Up, Left and Down's rows start hidden in the file (bit 0 of the byte at
  +0x38) and the game's code shows them by **name**, through the page's pane dictionary (the header's names table at
  +0x118 and hashes at +0x128; the records' table at +0x120 is also the panes' tree and is never changed). So each pane
  takes its label's name and hash, and its start bit: a label moved into another pane shows when its own action is
  unlocked, and the pane it left stays hidden until then. Only these labels take their names along (`guide_names`,
  pairwise swaps): B's and X's action texts (`EndUp`, `Jump`) are written by the game's code into the panes of those
  names, so B's and X's slots always keep theirs, and a label of the progress never goes there. A name is a pointer once
  the game has loaded the file, so these runs are written as the game's pointers (`add_ptr_run`: its base plus the
  copy's start plus the file's offset). A label of the progress goes first to a pane no `OnOff_*` state shows (a state
  names its pane by its place, not by its name, and would show it early), before the other labels take those panes.
  Known limit: with more such labels on a side than such panes (Y and Up both on the right, say), the last one goes in a
  pane a state shows, and shows before its time.
- **No input bound**, or one not on this face (a back paddle on a pad without them): no label and no line. The solver
  gives that row no side; the host hides a pane left over for it (scaled to nothing).
- **The strips** (the shade behind each group: `SystemGuideBase_00` to `_03`, drawn for 1 to 4 rows): each group its
  pane, the biggest groups first, each in the pane drawn for its rows or the nearest above, at its rows' y (the game's file
  has a strip at its rows' y, whatever its parents' places). With more groups than panes, neighbours share one.
- **The rows**: out of the game's alignment stacks (`guide_free` at the build: A B X Y, the d-pad and RS become free
  rows under `N_Basic_00`, where the game stacked them), so each row's y is where the solver put it. All as runs over `Common.blarc`, like the Talk ring's.

The build writes what the host needs: `prompts/guides.bin` (`nx2/prompt_assets.py` `write_guides`, version 3: the
textures' places in `Common.bntx`; per row its start byte, whether a state shows it, its name and hash, and their places
in every copy of the page in `Common.blarc`; the strips' places; the runs that free the rows; the rows' message labels) and each pad face's `prompts/<face>/guide.bin` (its parts in the guide's pixels).
