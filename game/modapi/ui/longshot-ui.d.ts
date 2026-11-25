// The types of "longshot/ui" and "longshot/ui/jsx-runtime", written by hand: the modules are JavaScript Longshot ships
// (modapi/ui/runtime.js), not schema functions. modapi/generate.py includes this file in @longshot/api's longshot.d.ts.
// The elements are components (there are no tag names: JSX.IntrinsicElements is empty), each with its props; the props
// are the host's (docs/modding/ui-channel.md), and the guide is docs/modding/ui.md.

declare module "longshot/ui" {
  import type { Actor, ActorEvent, ActorInfo, Event, Frame, Handle, SettingId, SettingValue } from "longshot";

  /** A key: what tells siblings apart across renders (`key={item.id}`). */
  export type Key = string | number;

  /** What `h()` and JSX make: a component and its props. Plain data; a component turns it into what is shown. */
  export interface UiElement<P = any> {
    readonly type: Component<P>;
    readonly props: P;
    readonly key: Key | null;
  }

  /** What a component returns and what children are: elements, text, nothing, or lists of them. */
  export type UiNode = UiElement | string | number | boolean | null | undefined | readonly UiNode[];

  /** A function component: props in, what to show out. It runs again when its state, a useGame selection or its
   *  props change. */
  export type Component<P = {}> = (props: P) => UiNode;

  /** Children of a Text: text only. */
  export type TextNode = string | number | boolean | null | undefined | readonly TextNode[];

  // ---- style: tokens, not CSS (spec 11.4) ----

  /** The menu's colours ("ink" is the text's own), or "#rrggbb". */
  export type Color = "accent" | "muted" | "danger" | "ink" | `#${string}`;
  /** A text's size: the menu's tokens, or 8 to 96 virtual px. */
  export type TextSize = "small" | "body" | "large" | "title" | number;
  export type Weight = "regular" | "bold";
  /** The children across a container's axis. */
  export type Align = "start" | "center" | "end" | "stretch";
  /** The children along a container's axis. */
  export type Justify = "start" | "center" | "end" | "between" | "around";
  /** 0 to 512: all sides, [vertical, horizontal], or [top, right, bottom, left]. */
  export type Padding = number | readonly [number, number] | readonly [number, number, number, number];
  export interface Size {
    readonly width: number;
    readonly height: number;
  }

  /** What every element takes: its size (virtual px of a 1920x1080 screen) and its share of the free room. */
  export interface LayoutProps {
    width?: number;
    height?: number;
    /** true, or 0 to 64: its share of the free room along its parent's axis. */
    grow?: boolean | number;
    /** Its laid-out size, when it changes. */
    onLayout?: (size: Size) => void;
  }

  /** A container's own layout. */
  export interface BoxProps {
    /** 0 to 512 between children. */
    gap?: number;
    padding?: Padding;
    align?: Align;
  }

  export interface ChildrenProps {
    children?: UiNode;
  }

  /** What every input takes: focus is the game's (controller, keyboard, mouse), a mod only hints. */
  export interface InputProps {
    disabled?: boolean;
    /** Delete (or the controller's clear) on it: the player asks for its default. */
    onReset?: () => void;
    /** Shown while it has the focus (1 KiB): in the menu's help box by a window, in a fullscreen window's status bar. */
    help?: string;
    focusKey?: string;
    autoFocus?: boolean;
    onFocus?: () => void;
    onBlur?: () => void;
  }

  // ---- elements: layout ----

  export interface RowProps extends LayoutProps, BoxProps, ChildrenProps {
    justify?: Justify;
    wrap?: boolean;
    outline?: boolean;
  }
  /** Children across. */
  export function Row(props: RowProps): UiNode;
  /** Children down. */
  export function Column(props: RowProps): UiNode;
  export interface StackProps extends LayoutProps, BoxProps, ChildrenProps {
    justify?: Justify;
    outline?: boolean;
  }
  /** Children over each other. */
  export function Stack(props: StackProps): UiNode;
  export interface GridProps extends LayoutProps, BoxProps, ChildrenProps {
    /** 1 to 32 (default 2). */
    columns?: number;
    outline?: boolean;
  }
  /** Cells of equal width. */
  export function Grid(props: GridProps): UiNode;
  /** "end": kept at its end while it is at its end, so what is added there shows (a log's newest line); scrolled back
   *  by the player (the wheel, the focus), it stays where they left it until they scroll to the end again. Default
   *  "none": it stays where it is. */
  export type Follow = "none" | "end";
  export interface ScrollProps extends StackProps {
    follow?: Follow;
    /** A child kept in view, by its index among the Scroll's children: scrolled to (the least scroll that shows it whole)
     *  each time it changes, so a list's selected line never sits below its end; the wheel moves it freely between. */
    selected?: number;
  }
  /** A column that scrolls (the wheel; the focus kept in view; its `selected` child kept in view). */
  export function Scroll(props: ScrollProps): UiNode;
  export interface SpacerProps extends LayoutProps {
    /** Its length along the axis, 0 to 4096; with none it grows. */
    size?: number;
  }
  export function Spacer(props: SpacerProps): UiNode;
  export function Divider(props: LayoutProps & { color?: Color }): UiNode;
  export interface TabsProps extends LayoutProps, BoxProps {
    /** The tab shown. Leave it out and Tabs keeps it itself. */
    selected?: number;
    onChange?: (index: number) => void;
    /** Tab elements only. */
    children?: UiNode;
  }
  export function Tabs(props: TabsProps): UiNode;
  export interface TabProps extends LayoutProps, BoxProps, ChildrenProps {
    title?: string;
    justify?: Justify;
  }
  /** One tab of Tabs: a column. */
  export function Tab(props: TabProps): UiNode;
  export interface SectionProps extends LayoutProps, BoxProps, ChildrenProps {
    title?: string;
    color?: Color;
    justify?: Justify;
    outline?: boolean;
  }
  /** A titled column. */
  export function Section(props: SectionProps): UiNode;

  // ---- elements: content ----

  export interface TextProps extends LayoutProps {
    color?: Color;
    size?: TextSize;
    weight?: Weight;
    outline?: boolean;
    /** Default true, but for a Button's or a Badge's label: one line. With false, each line of it on one line, cut with an
     *  ellipsis where it passes its box. */
    wrap?: boolean;
    /** Its lines across its box (default "start"): "end" for a number in a column, its right edge on the column's. */
    textAlign?: "start" | "center" | "end";
    /** Plain text: strings and numbers (4 KiB). */
    children?: TextNode;
  }
  export function Text(props: TextProps): UiNode;
  /** How a picture fills its box: all of it inside (contain, the default), the box all covered (cover), stretched (fill),
   *  or at its own size (none), each centred and cut to the box. */
  export type Fit = "contain" | "cover" | "fill" | "none";
  export interface ImageProps extends LayoutProps {
    /** A PNG of the mod's own folder, as "images/badge.png" (at most 2048 px a side and 4 MiB decoded; a mod's images
     *  16 MiB together). With neither width nor height it is its own size (a pixel a virtual px); with one, in proportion. */
    src: string;
    fit?: Fit;
    /** Its pixels multiplied by this colour ("#ffffff": as it is). */
    tint?: Color;
  }
  /** A PNG of the mod's own folder, decoded by the game (its place is shown while it loads). */
  export function Image(props: ImageProps): UiNode;
  /** The built-in icons: vector shapes drawn by the game in one colour. */
  export type IconName = "heart" | "heart-empty" | "rupee" | "arrow-up" | "arrow-down" | "arrow-left" | "arrow-right" |
    "check" | "cross" | "plus" | "minus" | "gear" | "star" | "map-pin" | "info" | "warning" | "clock" | "eye" | "lock" |
    "bell" | "home" | "search" | "person" | "flag" | "sword" | "shield" | "key" | "dot" | "circle" | "square";
  /**
   * A built-in icon (`name`), size a text's (default "body", 27 virtual px), in color (default the text's); or the game's
   * own icon of an item (`item`, the item's name as `items.held()` and `content.read` give it: "Item_Bomb", a mod's new
   * item's too), drawn as the game's picture in that square, tinted only when color is given. The game reads it from
   * its own files and the mod never sees its pixels; one that cannot be read is drawn as an empty place.
   */
  export function Icon(
    props: LayoutProps & ({ name: IconName; item?: never } | { item: string; name?: never }) & { color?: Color; size?: TextSize },
  ): UiNode;
  export interface BadgeProps extends LayoutProps, ChildrenProps {
    color?: Color;
    padding?: Padding;
    outline?: boolean;
  }
  /** A pill with its label (its children). */
  export function Badge(props: BadgeProps): UiNode;
  /** A track and its fill: value of max (default 1). */
  export function Progress(props: LayoutProps & { value: number; max?: number; color?: Color }): UiNode;
  export interface ButtonPromptProps extends LayoutProps {
    action: "confirm" | "back" | "updown" | "leftright" | "tabs" | "key";
    /** For action "key": the key's name, such as "F6". */
    keyName?: string;
  }
  /** The glyph of an action on the player's own controller, or a key cap. */
  export function ButtonPrompt(props: ButtonPromptProps): UiNode;
  /** A draw command's colour: a token, "#rrggbb" or "#rrggbbaa" (with alpha). */
  export type DrawColor = Color | `#${string}`;
  export interface Paint {
    /** Neither fill nor stroke: filled with the ink. */
    fill?: DrawColor | null;
    stroke?: DrawColor | null;
    /** The stroke's width, 0 to 64 (default 2). */
    lineWidth?: number;
  }
  /** What a Canvas's onDraw draws with: coordinates are the canvas's own virtual px from its top-left, and what passes
   *  its box is cut. Each call is one command (10,000 a canvas at most, 20,000 a mod's canvases together). */
  export interface Draw {
    /** The canvas's width and height props (null when not given). */
    readonly width: number | null;
    readonly height: number | null;
    rect(o: { x: number; y: number; w: number; h: number; radius?: number } & Paint): void;
    line(o: { x1: number; y1: number; x2: number; y2: number; color?: DrawColor; lineWidth?: number }): void;
    circle(o: { x: number; y: number; r: number } & Paint): void;
    /** Points as [x, y] pairs or x0, y0, x1, y1... (2 to 1,024); neither fill nor stroke: stroked with the ink. */
    path(o: { points: readonly (readonly [number, number])[] | readonly number[]; closed?: boolean } & Paint): void;
    /** y is the text's top; x its start, middle or end (align). */
    text(text: string | number, o: { x: number; y: number; color?: DrawColor; size?: TextSize; weight?: Weight;
      align?: "start" | "center" | "end" }): void;
    /** A PNG of the mod's folder: in the box x, y, w, h, or of `size` with (x, y) its middle (a marker's). */
    image(src: string, o: { x: number; y: number; w?: number; h?: number; size?: number; fit?: Fit; tint?: DrawColor }): void;
    /** What fn draws cut to the rectangle (16 deep at most). */
    clip(o: { x: number; y: number; w: number; h: number }, fn: (d: Draw) => void): void;
    /** An estimate of a text's size (the game's font is not the mod's to read): to place things beside a text, or use
     *  text's align to centre it exactly. */
    measure(text: string | number, o?: { size?: TextSize; weight?: Weight }): Size;
  }
  /** Free drawing (spec 11.2): onDraw(d) is called when the Canvas renders (its props changed, or what holds it rendered
   *  it again), and what it draws is sent when it changed. Give it a width and a height (or grow). */
  /** The pointer over a Canvas: in its own virtual px from its top-left. "move" at most 30 a second, "down" and "up" of the
   *  left button, "leave" as it goes off the canvas (or its window loses the input). */
  export interface PointerEvent {
    readonly x: number;
    readonly y: number;
    readonly kind: "move" | "down" | "up" | "leave";
  }
  export function Canvas(props: LayoutProps & {
    onDraw?: (d: Draw) => void;
    /** The mouse over it, while its window has the input (never on the HUD or a World root, which take no input): to show
     *  the value under the pointer, or pick a point. A controller has no pointer: give it a Slider or a List as well. */
    onPointer?: (e: PointerEvent) => void;
  }): UiNode;

  // ---- elements: input (controlled: the value shown is the mod's, onChange says what the player wants) ----

  export interface ButtonProps extends LayoutProps, InputProps, ChildrenProps {
    padding?: Padding;
    onPress?: () => void;
  }
  export function Button(props: ButtonProps): UiNode;
  export interface ToggleProps extends LayoutProps, InputProps {
    label?: string;
    value: boolean;
    onChange?: (value: boolean) => void;
  }
  export function Toggle(props: ToggleProps): UiNode;
  export interface ChoiceProps extends LayoutProps, InputProps {
    label?: string;
    /** At most 64 texts. */
    options: readonly string[];
    /** The option's index. */
    value: number;
    onChange?: (index: number) => void;
  }
  export function Choice(props: ChoiceProps): UiNode;
  export interface SliderProps extends LayoutProps, InputProps {
    label?: string;
    value: number;
    min?: number;
    max?: number;
    step?: number;
    unit?: string;
    /** Its own value texts, one for each step from min ("Native", "Auto"): shown in its value's place (at most 64). */
    options?: readonly string[];
    /** A heavy setting: onChange once a drag ends (the arrows still change it a step at a time). */
    commitOnRelease?: boolean;
    onChange?: (value: number) => void;
  }
  export function Slider(props: SliderProps): UiNode;
  export interface TextInputProps extends LayoutProps, InputProps {
    label?: string;
    value: string;
    placeholder?: string;
    maxLength?: number;
    /** The text as typed. */
    onChange?: (text: string) => void;
    /** Enter, or the controller's confirm. */
    onSubmit?: (text: string) => void;
    /** Several lines: drawn wrapped, its box as tall as they are; a new line is typed with Shift+Enter in a window. */
    multiline?: boolean;
  }
  export function TextInput(props: TextInputProps): UiNode;
  export interface KeybindProps extends LayoutProps, InputProps {
    label?: string;
    /** A key's name: "F6", "A", "Num1"; with pad, a gamepad button's ("A", "L", "ZR", "DpadUp"). */
    value: string;
    /** It takes a gamepad's button, not a key: the next button pressed while it waits. */
    pad?: boolean;
    onChange?: (key: string) => void;
  }
  export function Keybind(props: KeybindProps): UiNode;
  export interface SettingRowProps extends LayoutProps, InputProps {
    /** A setting mod.json's "settings" declares (with `Longshot.exe mod types`, one of its ids). */
    id: string;
  }
  /** One of the mod's declared settings as the standard row (spec 11.5): its label and the input its type takes, bound
   *  to its value as useSetting is. A toggle is a Toggle, a choice a Choice, a slider a Slider, a keybind a Keybind; a
   *  number, a text and a color a TextInput that sets it on Enter (a value that is not one of the setting's leaves it as
   *  it was; a secret's value is never shown). For a custom SettingsPage that keeps the rows the generated page and the
   *  launcher show. An id mod.json does not declare is UnknownNameError. */
  export function SettingRow(props: SettingRowProps): UiNode;
  export interface ListProps<T> extends LayoutProps, BoxProps, InputProps {
    items: readonly T[];
    /** Each item's key (default its index): give one, so an item keeps its state when the list changes. */
    keyOf?: (item: T, index: number) => Key;
    /** An item's row. Each is a component of its own, so it may use hooks. */
    render: (item: T, index: number) => UiNode;
    /** The item selected. */
    selected?: number;
    /** An item chosen (confirm, a click). */
    onPress?: (item: T, index: number) => void;
    /** The selection moved. */
    onChange?: (index: number, item: T) => void;
    /** "end": kept at its end while it is at its end (a log: its newest item in view as items are added at the end). */
    follow?: Follow;
  }
  /** A list that scrolls, each item focusable (Up and Down go item by item, scrolling the next into view); the game draws
   *  only the items that show. */
  export function List<T>(props: ListProps<T>): UiNode;

  // ---- surfaces: the root of a mount ----

  export type HudRegion = "top-left" | "top" | "top-right" | "left" | "center" | "right" | "bottom-left" | "bottom"
    | "bottom-right";
  export interface HudProps extends BoxProps, ChildrenProps {
    /** Its cell of the screen's 3x3 grid (default top-left). The player may move it to another, or hide it. */
    region?: HudRegion;
    /** Its name among this mod's HUD roots, which the player's place for it (the Mods tab's HUD layout) is kept by
     *  across starts; without one, its place among them in the order mounted. */
    id?: string;
    /** What the Mods tab's HUD layout calls it (an entry of the registry "hud" for its id names it too). */
    title?: string;
    /** Its place across the region. */
    anchor?: "start" | "center" | "end";
    /** From the screen's edges (default 32). */
    margin?: number;
    justify?: Justify;
    outline?: boolean;
    onLayout?: (size: Size) => void;
  }
  /** The HUD (permission ui.hud): over the game, under the Insert menu; never takes input. */
  export function Hud(props: HudProps): UiNode;
  export interface WindowProps extends BoxProps, ChildrenProps {
    /** Unique among the mod's windows: 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':', '-'. */
    id: string;
    /** Docked at the screen's edge ("top", "bottom", "left", "right"; default "none"): drawn there, across it. */
    dock?: "none" | "top" | "bottom" | "left" | "right";
    /** The game keeps its input and its picture undimmed while it is open: a strip over the live game (the menu's
     *  tune bar). Its own controls take the mouse; the keys and the controller go to the game. */
    passInput?: boolean;
    /** In the title bar the game draws, beside the mod's name. */
    title?: string;
    width?: number;
    height?: number;
    justify?: Justify;
    /** Its frame's top-left, virtual px (0 to 8192): kept on the screen by the game. Left out, the game places it (a
     *  cascade from the middle). A window the player dragged stays where it was dropped until x or y changes. */
    x?: number;
    y?: number;
    /** The player may resize it by its bottom-right corner; its width and height are then the player's until the mod's
     *  change. */
    resizable?: boolean;
    /** It fills the whole screen (an ultrawide's too), between the title bar the game draws with the mod's name and its
     *  close box and a status bar at the bottom where the game shows the focused control's help and the prompts (1920 x
     *  940 of body on a 16:9 screen at the default menu size: its onLayout says the size); the player can neither drag nor
     *  resize it, and x, y, width, height and resizable are not used while it is set. For a window the player opened on
     *  purpose (a key of the mod's), usually mounted with focus: true. The controller's shoulder buttons (PageUp and
     *  PageDown) switch its Tabs. */
    fullscreen?: boolean;
    /** The player dropped it there (its title bar dragged): its frame's top-left, kept on the screen. Keep it (storage) and
     *  give it back as x and y to open it there again. */
    onMove?: (at: { x: number; y: number }) => void;
    /** The player resized it (resizable): its width and its body's height (the height prop's). */
    onResize?: (size: Size) => void;
    /** The player closed it: a notice, after the fact (it is hidden already and a mod cannot keep it open; the handle's
     *  isOpen is false and its open() shows it again). */
    onClose?: () => void;
    onLayout?: (size: Size) => void;
  }
  /** A floating window (permission ui.window): input while it has the focus (the player clicked it, or the mod mounted it
   *  with focus: true). */
  export function Window(props: WindowProps): UiNode;
  /** The mod's page in the Mods tab (permission ui.settings). */
  export function SettingsPage(props: BoxProps & ChildrenProps & { justify?: Justify }): UiNode;
  export interface CompareProps extends LayoutProps {
    /** Where the divider is, 0 (all "after") to 1 (all "before"): 0.5 for the middle. */
    value: number;
    /** The player dragged the divider (the mouse, or Left and Right while it has the focus). */
    onChange?: (value: number) => void;
    /** Exactly two: before (left of the divider), then after (right). An Image of a thumbnail, or any element. */
    children?: UiNode;
  }
  /** A before and after split: its two children over each other, each shown on its side of a divider the player drags
   *  (an effect's look before and after, a picture's two versions). */
  export function Compare(props: CompareProps): UiNode;
  /** Another mod's settings page (its SettingsPage), drawn in this element's place with its own events: the Mods tab's
   *  page of a mod that draws its own (needs ui.settings; system mods only use it so far). */
  export function ModPage(props: LayoutProps & { of: string }): UiNode;
  export interface DebugPageProps extends BoxProps, ChildrenProps {
    /** In the title bar the game draws, beside the mod's name. */
    title?: string;
    justify?: Justify;
    /** The player opened it: its Debug line on the mod's page in the Mods tab, or its key in play. Render what it shows
     *  from here (a state set true), so that it costs nothing while it is closed. */
    onOpen?: () => void;
    /** The player closed it (Esc, B, a right click, its close box, its key again): a notice, after the fact. Stop what it
     *  polls or subscribes to here. */
    onClose?: () => void;
    onLayout?: (size: Size) => void;
  }
  /**
   * The mod's debug page (permission ui.settings): a page of its own over the whole screen, with the input, that the player
   * opens from the Debug line at the bottom of the mod's page in the Mods tab (Back comes back there), or in play by its
   * Open debug page key on that page (none until the player sets one; Back is back to the game). One a mod; it starts
   * closed, and only the player opens and closes it: the handle's isOpen follows, and onOpen and onClose hear it.
   */
  export function DebugPage(props: DebugPageProps): UiNode;
  /** A point of the world: metres, the game's axes (y up). */
  export type WorldPoint = { x: number; y: number; z: number } | readonly [number, number, number];
  export interface WorldProps extends BoxProps, ChildrenProps {
    /** Where it is: a point, or an actor (its handle, a snapshot or event of it, or its key), which the game follows
     *  each frame with no script running; hidden once the actor is gone. Following an actor needs actors.read. */
    at: WorldPoint | Actor | ActorInfo | ActorEvent | string;
    /** Metres from at (an enemy's head: { x: 0, y: 1.6, z: 0 }). */
    offset?: WorldPoint;
    /** Shown within this many metres of the camera (default 30, at most 1000). */
    maxDistance?: number;
    /** Faded out over its last metres before maxDistance (default a fifth of maxDistance; 0 none). */
    fade?: number;
    /** Behind the scene (a wall, a hill, a pillar, by the game's own depth): "hide" (the default, or true) hides it, "fade"
     *  dims it to under a third, "none" (or false) draws it anyway: tested at its point a frame or two late, eased over
     *  about 0.1 s, the label as a whole. "depth" draws it in the scene instead, each pixel tested against the scene's
     *  depth at its point's, so a wall or a pillar in front cuts it edge by edge, in the same frame. */
    occlude?: "hide" | "fade" | "none" | "depth" | boolean;
    /** It faces the camera: as every World root is drawn (a fixed orientation, a sign on a wall, is not built yet). */
    billboard?: boolean;
    /** Its height in the world, in metres (0.05 to 100): drawn smaller the farther it is, scaled about its point. Left
     *  out, it is its own size on the screen at any distance. */
    metres?: number;
    justify?: Justify;
    outline?: boolean;
    onLayout?: (size: Size) => void;
  }
  /**
   * A label over a point of the world (permission ui.hud): its children drawn over the game's picture, centred above
   * where the point is on the screen, the same size at any distance (or `metres` high in the world); hidden behind the camera, off the screen, beyond
   * maxDistance, with its actor gone, or (occlude) behind the scene's own geometry. Display only (never takes input); at
   * most 64 a mod (docs/modding/ui.md, World).
   */
  export function World(props: WorldProps): UiNode;

  export interface SlotProps extends LayoutProps, BoxProps, ChildrenProps {
    /** Its name, unique in the mod: what other mods fill (1 to 64 of a-z, A-Z, 0-9, '.', '_', ':', '-'). */
    name: string;
    /** The element it is (default Column). */
    as?: "Row" | "Column" | "Stack" | "Grid" | "Scroll" | "Section" | "Button" | "Badge";
    justify?: Justify;
    outline?: boolean;
    title?: string;
    color?: Color;
  }
  /** An extension point other mods (and this one) fill with mount(element, { surface: "slot", mod, name }): its own
   *  children first, then theirs, in load order. */
  export function Slot(props: SlotProps): UiNode;

  // ---- making elements, mounting them ----

  /** An element, for plain JavaScript (TSX compiles to jsx() instead): h(Button, { onPress }, "OK"). */
  export function h<P extends object>(type: Component<P>, props?: (Omit<P, "children"> & { key?: Key }) | null,
    ...children: UiNode[]): UiElement<P>;
  /** Children without an element of their own: <>...</>. */
  export function Fragment(props: { children?: UiNode }): UiNode;

  export interface MountOptions {
    /** The surface; by default the root's own (Hud, Window, SettingsPage, DebugPage, World). "slot" fills another mod's
     *  slot. */
    surface?: "hud" | "window" | "settings" | "debug" | "world" | "slot";
    /** A slot's owner: its mod id. */
    mod?: string;
    /** A slot's name. */
    name?: string;
    /** A window: open at once (default closed: open() shows it). */
    open?: boolean;
    /** A window: whether it takes the focus (the game's input) when it opens (default false: the game keeps its input until
     *  the player clicks the window). */
    focus?: boolean;
    /** A HUD root: hidden while the game hides its own HUD (a cutscene, a movie; not a mod's hideGameHud), as the game's
     *  hearts are. True by default; false keeps it shown (a speedrun timer). */
    hideWithGame?: boolean;
  }

  /** A mounted tree. Unmounting runs its effects' cleanups and ends its subscriptions. */
  export interface Mounted {
    /** Shows another element in its place (its components keep their state where they match). */
    update(element: UiElement): void;
    /** A window: shown (again, after the player closed it). */
    open(): void;
    /** A window: hidden; its tree and state are kept. */
    close(): void;
    /** A window: shown (not closed). A debug page: the player has it open. Anything else: true while mounted. */
    readonly isOpen: boolean;
    readonly isMounted: boolean;
    unmount(): void;
    [Symbol.dispose](): void;
  }

  /**
   * Shows element on a surface: its root's (a Hud, a Window, a SettingsPage, a DebugPage or a World), or another mod's slot. What it shows
   * is sent at the end of the frame's update; the game draws it from the next frame.
   */
  export function mount(element: UiElement, options?: MountOptions): Mounted;

  /**
   * Hides the game's own HUD (hearts, buttons, map: everything the game draws in 2D, its text boxes and menus too) until
   * the handle is released (`release()`, a `using` block's end, the mod's stop): a photo mode's. Counted with every mod's
   * (the HUD is back when the last is released), 32 in all. The mods' own UI stays. Needs `camera.write`.
   *
   * @throws {NotAvailableError} on a game build that cannot hide its HUD for a mod (docs/dev/reference/camera.md)
   * @throws {PermissionError} without camera.write
   * @throws {LimitError} with 32 hides held by all mods together
   * @throws {ContextError} when the game's 2D layer is not there yet (the first frames), or in a worker
   */
  export function hideGameHud(): Handle;

  /** Where a point of the world is on the screen this frame. */
  export interface Projected {
    /** In the 1920x1080 virtual space of sizes (a picture wider than 16:9 is 1080 high and wider than 1920). */
    readonly x: number;
    readonly y: number;
    /** In front of the camera and within the picture. */
    readonly visible: boolean;
    /** Behind the camera (never visible): x and y are then far off the picture, on the side of the camera the point is on
     *  (left or right, above or below), for an edge marker pointing at it. Off the picture but in front: behind false. */
    readonly behind: boolean;
  }
  /**
   * Where position is on the screen, by the game's own view and projection this frame: for a marker of your own on the
   * HUD. Null when there is no gameplay camera (the title screen, a load). Needs `state.read`.
   *
   * @throws {PermissionError} without state.read
   */
  export function project(position: WorldPoint): Projected | null;

  // ---- hooks: only while a component renders, in the same order every time ----

  export function useState<S>(initial: S | (() => S)): [S, (next: S | ((previous: S) => S)) => void];
  export function useReducer<S, A>(reducer: (state: S, action: A) => S, initial: S): [S, (action: A) => void];
  export function useReducer<S, A, I>(reducer: (state: S, action: A) => S, initial: I, init: (initial: I) => S):
    [S, (action: A) => void];
  export function useRef<T>(initial: T): { current: T };
  /** The component drawn again only when `isEqual(before, now)` says its props changed; by default each prop is
   *  compared by its parts (plain objects and arrays a few levels deep, a function by itself), so a row read anew
   *  each frame with the same fields is not drawn again. Its own state set still draws it. */
  export function memo<P extends object>(component: Component<P>,
    isEqual?: (before: Readonly<P>, now: Readonly<P>) => boolean): Component<P>;
  export function useMemo<T>(fn: () => T, deps: readonly unknown[]): T;
  /** After the frame's batch is committed; its cleanup before it runs again and when the component goes. */
  export function useEffect(fn: () => void | (() => void), deps?: readonly unknown[]): void;
  /**
   * selector()'s value, read again at each `update` (it needs the permission the calls in it need, state.read for
   * player.state()); the component renders again only when the value changes. By default that is shallow: `Object.is`,
   * or, for two plain objects or two arrays, their own keys' values by `Object.is` one level deep, so a selector may
   * return a new `{ life, rupees }` or `[a, b]` each time. `isEqual(previous, next)` replaces it (true: the same, no
   * render), for a deeper value or a cheaper test.
   */
  export function useGame<T>(selector: () => T, isEqual?: (previous: T, next: T) => boolean): T;
  /** A declared setting of the mod's (mod.json "settings") and its setter; renders again when it changes. */
  export function useSetting<K extends SettingId>(id: K): [SettingValue<K>, (value: SettingValue<K> | null) => void];
  /** event.on(fn) for the component's life (fn may change between renders without subscribing again). */
  export function useEvent<T>(event: Event<T>, fn: (payload: T) => void): void;
  /** fn every game frame, for animation: the one hook that costs every frame. */
  export function useFrame(fn: (frame: Frame) => void): void;
}

declare module "longshot/ui/jsx-runtime" {
  import type { Component, Key, UiElement } from "longshot/ui";
  export { Fragment } from "longshot/ui";
  export function jsx(type: Component<any>, props: object, key?: Key): UiElement;
  export function jsxs(type: Component<any>, props: object, key?: Key): UiElement;
  export namespace JSX {
    type Element = UiElement;
    /** Elements are components: there are no tag names. */
    type ElementType = Component<any>;
    interface ElementChildrenAttribute {
      children: {};
    }
    interface IntrinsicAttributes {
      key?: Key;
    }
    interface IntrinsicElements {}
  }
}
