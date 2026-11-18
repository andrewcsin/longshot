# System page guide lines and controller mapping (issue 1211)

Status: design and implementation on `fix/system-guide-lines` (based on upstream `main`).

**Implemented:**
- All five `ControllerGuide_Pro_00..04` textures are built from each face's parts; the Switch face
  keeps the game's images byte-identical.
- `GUIDE_PAGES` is the generic page table (slot → texture, bar, row, Switch button, group). For
  every slot and every pad input a line is built and written in `prompts/<face>/guide.bin`;
  `host/prompts.c` picks the line of the bound input and writes it into the texture pool, so a
  rebind of ZR, L, R or a d-pad direction follows. Groups frame their members; a control bound
  outside its group gets a line to that input itself.
- `PAGE_LAYOUTS` is the generic layout-variant table. The keyboard face gets a bindings panel:
  the controller picture, shadows and all guide panes move off the page, and the label groups
  move into two columns with the bound key/mouse icons (the font already shows those on the
  keyboard face). `prompts/<face>/page.bin` holds the pane runs; the browser applies the file of
  the face in use, including after a live face change. Another page is another table row.

**Still open:** moving labels to the physical order of each face (the lines no longer cross a
wrong part, but a crossing can remain where the face's order differs) and art for other faces.

## Dynamic groups: boxes instead of lines

A label bound to an input that belongs to a physical group (d-pad, face buttons, a shoulder/trigger pair) should not
get its own leader line when another label already points into the same group. A **box replaces the lines**: one frame
around exactly the members that are in use, with one leader to that frame.

- **Build**: for each group, enumerate the non-empty subsets of its members (15 for a four-way d-pad/face group, 3 for a
  two-input L1/L2 or R1/R2 pair). For each subset, draw a frame around just those members' parts and route one line to
  it; encode it as a run in a `groups.bin` entry keyed by (group id, member mask). A member bound outside its group keeps
  its existing individual line in `guide.bin`.
- **Runtime**: compute each group's mask from the current bindings (which members are on their group's inputs) and write
  the run for that mask. The groups are data in the file, so adding a group or changing its members needs no new code.
- **Shoulders**: L1/L2 (and R1/R2) use the same mechanism, but the two labels are on different rows. When both are in the
  group, the box is written from one row and the other row's line is blanked by a run of zeros, so one frame replaces two
  lines. This is the "boxes are a way to remove lines" case.
- **Keyboard**: no pad groups exist; the bindings panel already shows one boxed key/mouse icon per action.

This is the next slice after the current fix. It reduces crossing and overlap in exactly the wild rebinding cases shown
in the PR screenshots, at the cost of more encoded runs and one more runtime selector.

## Control rebind page (F1 menu): per-row "reset to default"

Planned with the bindings panel: every row of the control rebind page gets a **Reset to default**
button for that row alone, next to the key/pad input it shows. It restores only that Switch
button's default binding (`host/nn_hid.c` `pad_default`/`key_default`), leaves the other rows and
the active face untouched, and is applied through the same live layout/font/texture update path as
a rebind. The row's icon and its System-page guide line follow the restored binding at once.
This is a separate change to the F1 menu layout; it does not change the System page's routing.

## Problem

On Pause menu -> System (controller picture / basic controls), leader lines are built from fixed
Pro Controller rows and routed to Pro Controller part layout (`nx2/prompt_assets.py`
`GUIDE_LINES`, `nx2/prompt_faces.py` `SWITCH_PARTS`/`parts`). Faces with different control
placement (PS5/PS4/Xbox/Steam Deck/others), rebound inputs, and runtime face changes produce
wrong line targets, crossings, and picture/line mismatches.

Observed symptoms (issue 1211):
- PS5: d-pad label line ends on left stick; L2 and L1 share a dot on L1 edge; R2 ends in empty
  space above R1; d-pad can have no label/line in the fixed-row scheme.
- After live face change, labels/lines can change while the controller picture stays the previous
  face, so lines are drawn over the wrong picture.
- Fixed rows/order assume Pro Controller label sides/order and do not adapt to face layout,
  rebinding, language text width, or all guide textures.

## Requirements (must hold)

1. **Any controller/face:** Switch, Xbox, PS4, PS5, Steam Deck, generic SDL pad fallback, and
   keyboard/mouse as a first-class prompt face.
2. **Any mapping:** a control rebound to another pad input (Controls/Input 1/2 or equivalent)
   shows its line to that input’s part on the current face; runtime rebind updates immediately.
3. **Any language:** label text width varies; line anchor/bar start aligns to the label’s edge/bar
   for that language without drifting.
4. **Any resolution/aspect:** correct at all output sizes (720p–4K, ultrawide); no drift between
   picture, labels, and lines (layout-space correctness).
5. **Picture/lines consistency:** controller picture and guide lines always correspond to the same
   active face, including live face/prompt changes (swap together or keep lines for shown picture;
   preferred: atomic per-face state).
6. **No crossing/ambiguity by layout:** labels placed on the side and in the order matching their
   target parts on that face; grouped controls (d-pad directions, face buttons, shoulders L1/L2 &
   R1/R2, stick + L3/R3 click) framed/routed clearly.

## Current architecture (relevant)

- **Build-time (`nx2/prompt_assets.py`)**: decodes game `UI/Layout2Archive/Common*.bntx`/`blarc`,
  generates per-face images/layers (notes, key letters, controller pictures, guide lines), encodes
  BC4/ASTC blocks, writes `prompts/<face>/textures.bin` keyed by `(Switch button, pad input)`,
  plus font/layout helpers. `GUIDE_LINES` is a fixed list of 6 moving slots + implicit fixed
  textures; only `ControllerGuide_Pro_00/01` are routed (`GUIDES`), while game has
  `ControllerGuide_Pro_00..04` (and Console/Grip variants exist in assets/layout references).
- **Face data (`nx2/prompt_faces.py`)**: per-face icon/font mapping, optional procedural drawing,
  and hardcoded `parts` in picture pixels (`SWITCH_PARTS`, `_parts`) used by router and grouping.
  Switch uses game’s own Pro Controller art by default.
- **Runtime (`host/prompts.c`)**: selects face/bindings, chooses texture runs for current
  `(button -> pad/key)` and patches `Common.bntx` pool, `Common.blarc` layout (ring/hint), and
  font/cmap for live updates. Keyboard face currently uses Switch textures/default bind mapping for
  textures (`texture_face` -> switch, `texture_bind` -> defaults).
- **Layout (`UI/Layout2Archive/Common*.blarc`, `PaSystemController_00`)**: fixed panes for
  controller picture/guide overlays (`P_ControllerGuide_*`, `P_Guide_*`, `P_Line*`), label/icon/text
  slots (`N_*`, `Pa_Btn*`, `T_*`), title/base. Line visuals come from guide textures; label
  positions/line-pane placements are layout-defined per slot.
- **Existing partial work (open PR #1589)**: hand-drawn DualSense for PS4/5, hand-given guide
  textures 02-04 for that picture, tint fix, parts adjusted; does not generalize to all faces,
  all bindings, label placement, or keyboard/mouse.

## Design overview

Separate the problem into: (A) **authoritative per-face geometry source**, (B) **complete guide
content generation per face and per bindable input**, (C) **layout/label placement model**, and
(D) **runtime atomic application** for face + bindings + language.

### A. Authoritative per-face geometry (Switch extracted from game, invisible button map)

**Goal:** eliminate hand-measured/hardcoded part drift and make any face texture (game-extracted or
hand-drawn) self-describing.

1. **Switch controller extracted from game (build input of record):**
   - At prompt build time, decode Switch/Pro controller picture and guide-related textures from the
     user’s RomFS (`Common*.bntx`) as today, but treat the **game’s Switch Pro art** as the extracted
     canonical source for the Switch face (no repo-baked controller bitmap). Any measurements for
     Switch guides/parts must be derived from extracted assets or from an extracted/validated map,
     not stale constants.
   - Keep `SWITCH_PARTS` only as a fallback/validation seed until replaced by map-derived geometry;
     add a build check that map-derived anchors match expected regions on the extracted Switch image
     within tolerance.

2. **Invisible button/part map per face texture (`ButtonMap`, not rendered):**
   - Add an optional per-face map asset, e.g. `nx2/prompt_faces/<face>/ButtonMap.png` (same pixel
     dimensions/registration as `Controller_Pro.png` / face picture space) and/or a machine-readable
     sidecar `parts.json` generated/validated from it. For faces without an override map, generate a
     map during build from known drawing primitives (`prompt_draw` placements) or from validated
     defaults; for Switch, derive from extracted art + map (hand-authored map aligned to extracted
     image, stored as data-only mask/metadata in repo under `prompt_faces/switch/` if allowed as
     non-game asset, or generated deterministically).
   - **Encoding:** invisible to players (never composited into shipped picture): separate file used
     only by tooling/build. Use distinct exact colors/indices per physical input id
     (`ltrigger,lshoulder,back,lstick,up/down/left/right,...,rstick,start,a/b/x/y or
     south/east/west/north,guide`, and group ids/boxes like touchpad/screen/mute) plus metadata
     (anchor point, edge/normal hints, radius, group membership). Example convention:
       - `R,G,B = input_id` in a hidden PNG, or palette-indexed; `A` unused/0 in-game.
       - Alternatively store anchors/boxes in `parts.json` and use colored regions only for
         validation/authoring; prefer explicit anchors + bounds for deterministic routing.
   - **Build uses map to:** compute `parts(face)` geometry (centers, radii, edge targets, boxes),
     per-input facing/side, and keep-out areas; validate that each required input exists; detect
     mismatches when art changes (fail with actionable error like existing size checks).
   - **Hand-drawn faces (PS4/5 etc.):** require/provide `ButtonMap` (or checked-in derived
     `parts.json`) alongside overrides so lines always target the drawn controls; PR-style hand-given
     guide textures become outputs/overrides validated against the same map.

3. **Single geometry API:** `prompt_faces.parts(face)` becomes map/drawing-derived (with cache) and
   returns, per input: anchor/center, radius/extent, preferred approach side, group id, and keep-out
   boxes. All routing/label placement consumes this API.

### B. Complete per-face, per-input guide generation (all slots, all guide textures)

**Goal:** any bindable action/label can point to any physical input on the active face.

1. **Enumerate System page label slots from layout/content:**
   - Inventory all controls shown on `PaSystemController_00` (ZL,L,Minus,LStick,d-pad dirs/groups,
     Plus,RStick,A/B/X/Y or face cluster,ZR,R, etc.) and map each slot to:
       - Switch button/action id(s) (`HOS_SW_*`) and/or pad input semantics,
       - its layout panes (label container, icon/text panes, line pane/guide texture region),
       - current guide texture index (`ControllerGuide_Pro_00..04` / Console/Grip) and bar/row anchor.
   - Replace fixed `GUIDE_LINES`-only handling with a **complete slot table** covering every line/label
     present on the page (including slots currently baked in textures 02-04). Source of truth:
     extracted layout pane geometry/names + game texture analysis, recorded in code/data with tests.

2. **Per-face guide sets:**
   - For each face, produce base textures: controller picture, tinted copy, shadow, and guide bases
     containing only static elements safe for all bindings on that face (bars/background as needed).
   - For each **slot** and each **pad input** valid on that face, precompute a line/frame layer
     routed from that slot’s label anchor side to the input’s part/group using `parts(face)` and
     router (extend `guide_route/guide_line/guide_frame`). Store in `textures.bin` as
     `(slot_or_sw, pad_input -> runs/layer)` so runtime selects by current binding.
   - **Groups:** keep/extend `GUIDE_GROUPS` semantics (d-pad, ABXY/symbols cluster, shoulders,
     stick+click as applicable). A slot bound to any member of a group may target the member or the
     group frame per ambiguity/UX rule; default: point to specific input when distinct, else group
     frame (and ensure icon/label clarifies). Sticks/clicks: target stick center or click marker per
     face map.
   - **All 5 guide textures (00-04) and Console/Grip modes:** generate or select correct per-mode
     texture sets; if Console/Grip share geometry rules, derive from mode-specific pictures/parts.
     No slot left as “game’s fixed Pro line” unless proven identical by map/geometry.

3. **Labels placed by face (side/order):**
   - Compute per-face label layout plan: for each slot, preferred side and vertical/order index
     derived from target part position clusters (left-side parts -> left column top-to-bottom by
     y/physical order, right-side -> right), minimizing crossings. Encode as per-face slot placement
     metadata (build artifact) consumed by runtime/layout patching.
   - **Binding-dependent placement (when required to avoid wrong-side/crossing):** allow slot anchor
     to follow the bound input’s side/group on faces where fixed slot placement cannot satisfy all
     rebinds; represent as alternative placements per (slot,input/side-class) if needed. Document and
     test cases (e.g. action rebound across halves).

4. **Language and text width:**
   - Keep bar connection aligned to label edge in layout space: runtime/layout logic must offset line
     start/label-bar relation based on measured/rendered text width or pane metrics (not fixed pixel
     assumptions). If line start is texture-space, ensure texture bar region covers width range or
     adjust anchor pane/UV/line endpoint accordingly; prefer layout-pane alignment so texture bars
     remain stable. Add tests across short/long localized strings.

5. **Resolution/aspect:**
   - All positions in layout units / normalized picture coords; no screen-pixel constants at runtime.
     Verify mapping from picture pixels -> guide/layout space (`GUIDE_SCALE/AT` equivalents) per face
     and per guide texture/mode.

### C. Keyboard/mouse face (complete, explicit design)

Keyboard/mouse has no physical controller silhouette with pad parts; bindings are action -> key/mouse
button (and chords/modifiers as supported). “True mapping of the controller in use” means showing
the actual bound keys/inputs per action.

**Design (recommended): dedicated keyboard/mouse presentation on the same System page, data-driven**

1. **Presentation mode:** for `HOS_PROMPT_KEYBOARD` (and Auto resolving to keyboard/no pad),
   System page switches to a **keyboard/mouse bindings layout** instead of controller picture+leader
   lines:
   - Show action list grouped logically (movement/camera, actions, menu/system) with the current
     bound key/mouse icon(s) per action (using existing key icons/font/glyph mechanism).
   - Two-column responsive arrangement in layout units; no leader lines to non-existent pad parts.
   - Optional decorative keyboard/mouse illustration is secondary; correctness of displayed bindings
     is mandatory.
2. **Layout implementation options:**
   - **Preferred:** add/use a keyboard-specific layout variant/panes in `Common.blarc`
     (`PaSystemController_Keyboard` or conditional panes in `PaSystemController_00`) toggled by face
     at runtime (host patches visibility/names like existing layout handling), reusing text/icon
     rendering and `current_binds`/key font codes.
   - **Fallback:** hide controller picture/guide panes and repurpose label panes into a grid when in
     keyboard mode (less clear; only if layout variant not feasible).
3. **Build/runtime data:**
   - `textures.bin` for keyboard can remain Switch/default controller textures unused by keyboard
     presentation (current behavior) or include keyboard illustration assets; guide-line routing not
     used. Runtime must never show controller lines/picture for keyboard face except an intentional
     keyboard diagram.
   - Live updates: rebinding keys or switching to/from keyboard updates icons/text/layout mode
     atomically (same path as `PART_*`/layout/font updates).
4. **Extraction/invisible map applicability:** no pad button map; instead provide a **keyboard input
   atlas/map** only if a keyboard illustration with key highlights is later added (map key regions to
   virtual-key ids). Initial design requires correct per-action key display, not routed leader lines.

**Non-goal:** forcing keyboard bindings onto Pro Controller pad parts/lines.

### D. Runtime application and live sync

1. **Atomic face state:** treat `(face, picture_set, guide_set, layout_variant, bindings, language)`
   as a coherent state. On change, update font/layout/textures in an order that avoids mixed frames
   (or double-buffer via existing cache/write mechanisms), ensuring picture and its guide lines swap
   together.
2. **`host/prompts.c` changes (expected):**
   - Select correct texture/layout sets for active face (including keyboard mode) instead of forcing
     Switch textures for keyboard presentation.
   - Apply per-binding guide selection for all slots (not just 6 rows), and apply per-face/ per-bind
     label placements when layout patching is required (extend `layout_runs`/live layout handling for
     `PaSystemController_00` or keyboard variant).
   - Handle d-pad-as-group labels and any slot whose icon/line depends on grouped binding.
3. **Mods/custom assets:** never patch mod-owned files incorrectly; preserve existing precedence rules.

## Data/art artifacts

- `nx2/prompt_faces/<face>/Controller_Pro.png` (+ tinted/shadow overrides as today).
- `nx2/prompt_faces/<face>/ButtonMap.png` and/or `parts.json` (tooling data, invisible in game).
- Optional `GuideMap`/slot metadata per face if needed; prefer derived from layout+parts.
- Switch: extracted-from-game controller art at build + validated map/parts data.
- Keyboard: layout variant assets/definitions and key icon coverage via existing font pipeline.

## Testing strategy (must include multiple layouts/faces)

Add/extend game-free tests (no romfs required unless explicitly skipped with reason):

1. **Geometry/map tests (`tests/test_prompt_system_parts.py`):**
   - For every face in `prompt_faces.FACES` + `switch` + `keyboard` (as applicable), `parts(face)`
     exists, contains all required pad inputs/groups/boxes, anchors inside picture bounds, no NaN,
     and group members consistent. Validate multiple layouts/faces in one run.
2. **Guide coverage/routing tests (extend `tests/test_prompt_guide_lines.py`):**
   - For **multiple faces** (switch/xbox/ps4/ps5/steamdeck/generic fallback as available), every
     System-page slot resolves to a valid line target for **every bindable pad input** on that face;
     endpoints lie on correct part edge/center/group frame; d-pad and ABXY grouping correct.
   - Verify all guide textures/slots (00-04 equivalents) covered, not only legacy 6 rows.
3. **Label side/order tests (`tests/test_prompt_system_label_layout.py`):**
   - Per face, computed label sides/orders place left-cluster controls on left and right-cluster on
     right in physical order; rebinding cases that move across sides choose non-crossing placement per
     design. Run across all faces.
4. **Keyboard/mouse tests (`tests/test_prompt_keyboard_system_page.py`):**
   - Binding resolution: each `HOS_SW_*` -> displayed key icon(s) follows first-bound key and
     fallback rules; movement/stick representations match `prompt_keys`/host rules; no pad guide
     lines required. Include multi-layout keyboard bindings scenarios.
5. **Runtime/layout patch tests (C harness, extend `tests/test_prompts_live.py` / new):**
   - Simulate face change + rebind updates: texture/layout/font selections coherent; picture/guide
     sets correspond; keyboard mode toggles presentation.
6. **Regression/consistency:**
   - Keep `test_prompt_font_bind.py`, `test_prompt_skip.py`, `test_prompt_speed.py`, existing guide
     tests passing/adapted; add fixtures for extracted-Switch geometry stability.

Manual/in-game validation matrix (PR/test plan): each face, live switch, multiple languages (narrow/
wide labels), multiple resolutions/aspect ratios (720p/1080p/4K/ultrawide), and rebound controls.

## Implementation plan (incremental)

1. Land geometry source: ButtonMap/parts derivation, Switch extracted-from-game anchoring, validation.
2. Expand slot/guide generation to all System-page lines and all inputs per face (00-04/modes).
3. Implement label placement metadata and runtime layout patching; align anchors to label width.
4. Implement keyboard/mouse System page mode end-to-end.
5. Wire atomic live updates, update docs/tests, measure and capture screenshots per face/layout.

## Open points to confirm during implementation

- Exact slot->pane mapping for every control in `PaSystemController_00` (extract from blarc).
- Whether any rebind requires moving a label across sides vs always keeping action on fixed side with
  line crossing minimized (prefer physical-side correctness per ticket).
- Keyboard page: dedicated blarc layout asset availability vs runtime pane reflow within existing
  layout.
