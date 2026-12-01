// UI's kit, the module "longshot/ui/kit": TypeScript Longshot ships over longshot/ui's primitives and
// styles, so every control here is a composition a mod could write itself (docs/modding/ui.md, The kit). The game
// compiles it with its own compiler the first time a mod imports it in a run (script::modules' shipped TypeScript),
// as it compiles a mod's own TSX; its types are modapi/ui/longshot-ui.d.ts's "longshot/ui/kit".
//
// Every look is a style of the theme's tokens ("$accent", "$space.3"): the player's Menu theme decides the colours, and
// a mod restyles a control by giving its own style after the kit's (style={[mine]} is added after the kit's own).

import {
  Box, Choice, Icon, Keybind, Pressable, Scroll, Slider, Text, TextInput, settingSpec, styles, useSetting, useState,
} from "longshot/ui";
import type { Hint, StyleRef, UiNode } from "longshot/ui";

const s = styles({
  row: { flexDirection: "row", alignItems: "center", gap: "$space.3" },
  column: { flexDirection: "column", gap: "$space.3" },
  stack: { position: "relative" },
  over: { position: "absolute", inset: 0 },
  grow: { flexGrow: 1 },
  divider: { size: { height: 2 }, alignSelf: "stretch", background: "$border", margin: { bottom: "$space.1" } },
  dividerAcross: {
    size: { width: 2 }, alignSelf: "stretch", background: "$border", margin: { left: "$space.1", right: "$space.1" },
  },
  card: {
    flexDirection: "column", gap: "$space.3", padding: "$space.4", background: "$surfaceRaised", borderRadius: "$radius",
    boxShadow: { x: 0, y: 4, blur: 12, spread: 0, color: "#00000060" },
  },
  // (a card over the live game, as the Insert menu's: partly clear, the launcher's corners; compact: clearer)
  cardOver: {
    padding: "$space.5", background: "$card", borderRadius: "$radius.card",
    boxShadow: { x: 0, y: 6, blur: 24, spread: 0, color: "$shade" },
  },
  cardOverCompact: { background: "$cardCompact" },
  // (more room above a heading than under it, no rule (the rows' spacing parts them); its title starts where the rows'
  //  labels do: a row's 12 px padding and 2 px edge)
  section: { flexDirection: "column", gap: "$space.2", margin: { top: "$space.6" } },
  sectionTitle: {
    color: "$accent", fontSize: "$text.small", fontWeight: "bold", letterSpacing: 1.5,
    padding: { left: 14, bottom: "$space.1" },
  },
  // (a collapsible section's title row: its title, its chevron floated to the row's end; lit as every row)
  sectionHead: {
    flexDirection: "row", alignItems: "center", justifyContent: "spaceBetween", border: 2, borderColor: "#00000000",
    borderRadius: "$radius", padding: { right: 12 },
    hover: { background: "$hover" },
    focus: { background: "$hover" },
  },
  sectionTitleIn: { padding: { left: 12, bottom: 0, top: "$space.1" } },
  sectionChevron: { color: "$muted", fontSize: 22, flexShrink: 0, transition: { rotate: { duration: 0.18, easing: "ease-out" } } },
  sectionChevronShut: { rotate: -90 },
  // (its rows: down, at their own height inside the part that eases open and shut)
  sectionRows: { flexDirection: "column", gap: "$space.2", flexShrink: 0 },
  // (a page: the room it is given whole, down; its body as tall as the room left and no taller, so it scrolls)
  page: { flexDirection: "column", size: { width: "100%", height: "100%" } },
  pageFill: { flexGrow: 1, flexDirection: "column", size: { width: "100%" }, minSize: { height: 0 } },
  // (its rows down, their room at the top inside the scroll (the first row clear of the header when scrolled to the
  //  top, the rows scrolling up under it after); a hosted page's room already ends at the controller bar's top)
  pageRows: {
    flexDirection: "column", gap: "$space.2",
    padding: { left: "$space.4", right: "$space.4", top: 24, bottom: "$space.4" },
  },
  // (a link to a page: a row-wide cell drawn as the inputs' wells are (their fill, edge, corners and height, by the
  //  same tokens), its name at the start and a chevron at the end, where a Choice's is: (60 - 24) / 2 less the edge)
  link: {
    flexDirection: "row", alignItems: "center", gap: "$space.3", minSize: { height: "$row" },
    padding: { left: "$space.4", right: 16 },
    background: "$surfaceSunken", border: 2, borderColor: "$border", borderRadius: "$radius", color: "$ink",
    hover: { background: "$hover" },
    focus: { background: "$hover" },
    press: { background: "$hover" },
    disabled: { opacity: 0.45 },
  },
  linkName: { flexGrow: 1, flexShrink: 1, minSize: { width: 0 } },
  linkValue: { color: "$muted", textWrapMode: "noWrap" },
  // (Back: a link mirrored, its chevron at the start with a link's chevron's inset)
  back: { padding: { left: 16, right: "$space.4" } },
  chevron: { color: "$muted", fontSize: 24, flexShrink: 0 },
  badge: {
    flexDirection: "row", alignItems: "center", borderRadius: 999, background: "$surfaceSunken",
    padding: { left: "$space.2", right: "$space.2", top: "$space.1", bottom: "$space.1" },
  },
  badgeAccent: { background: "$accent", color: "$accentInk" },
  badgeDanger: { background: "$danger", color: "$inkBright" },
  badgeText: { fontSize: "$text.small", textWrapMode: "noWrap" },
  track: { size: { width: 240, height: 12 }, background: "$surfaceSunken", borderRadius: 6, overflow: "clip" },
  fill: { size: { height: "100%" }, background: "$accent", borderRadius: 6 },
  fillDanger: { background: "$danger" },
  fillWarn: { background: "$warn" },
  fillGood: { background: "$good" },
  button: {
    flexDirection: "row", alignItems: "center", justifyContent: "center", gap: "$space.2", minSize: { height: "$row" },
    padding: { left: "$space.5", right: "$space.5", top: "$space.2", bottom: "$space.2" }, borderRadius: "$radius",
    background: "$surfaceRaised", border: 2, borderColor: "$border", color: "$ink",
    // (its edge lit by the game's one highlight, the focus's or the pointer's: hover and focus add a faint fill alone)
    hover: { background: "$hover" },
    focus: { background: "$hover" },
    press: { background: "$accent", color: "$accentInk" },
    disabled: { opacity: 0.45 },
  },
  // (secondary: the inputs' well, as a Choice's (fill, edge, corners, height), across its room, its text at the start)
  buttonSecondary: {
    alignSelf: "stretch", justifyContent: "start", padding: { left: "$space.4", right: "$space.4" },
    background: "$surfaceSunken", borderColor: "$border",
    press: { background: "$hover", color: "$ink" },
  },
  // (primary: an important action, the accent's fill)
  buttonPrimary: { background: "$accent", borderColor: "$accent", color: "$accentInk", hover: { background: "$accent" } },
  label: { textWrapMode: "noWrap" },
  // (a checkbox, the launcher's: a small rounded well, sand-edged under the pointer, sage (the theme's good colour)
  //  with a dark check when on)
  check: {
    alignItems: "center", justifyContent: "center", alignSelf: "end", size: { width: 28, height: 28 }, flexShrink: 0,
    borderRadius: 7,
    border: 2, borderColor: "$border", background: "$surfaceSunken",
    hover: { borderColor: "$muted", background: "$selected" },
    selected: { borderColor: "$good", background: "$good" },
    disabled: { opacity: 0.5 },
  },
  // (always there, shown when on: a change of the value restyles it, nothing created or removed)
  checkMark: { color: "$accentInk", fontSize: 24, opacity: 0, selected: { opacity: 1 } },
  // (a row: its label and its control; in the keys' and the pad's mode the focus lights it whole (focusRow))
  field: {
    flexDirection: "row", alignItems: "center", gap: "$space.4", minSize: { height: "$row" },
    padding: { left: "$space.3", right: "$space.3" }, border: 2, borderColor: "#00000000", borderRadius: "$radius",
  },
  // (a Field's: its text in the room its control leaves (wrapping a word a line past it))
  fieldLabel: { flexShrink: 1, flexGrow: 1, minSize: { width: 0 }, color: "$ink" },
  // (the row's end: one width for every control, 55% of the row and at least 280, so every row's control starts and
  //  ends where its neighbours' do, whatever its label; the label takes the rest, cut with an ellipsis)
  fieldControl: {
    flexDirection: "column", flexShrink: 0, size: { width: "55%" }, minSize: { width: 280 }, margin: { left: "auto" },
  },
  // (a compact control's (a checkbox's, a small button's): as wide as it is, at the row's end, the label taking all
  //  the rest)
  fieldCompact: { flexDirection: "column", flexShrink: 0, margin: { left: "auto" } },
  // (a Field with no label: its control across the whole row, from where the labels start to where the controls end)
  fieldWhole: { flexDirection: "column", flexGrow: 1, minSize: { width: 0 } },
});

/** A style ref given after the kit's own, as an array the host takes: the kit's first, the mod's winning */
function withStyle(own: StyleRef, given: StyleRef | undefined): StyleRef {
  return given === undefined || given === null ? own : [own, given];
}

/** What every container of the kit takes: gap, padding, align and justify as a style of their own, and a mod's style */
export interface FlexProps {
  gap?: number | string;
  padding?: number | string;
  align?: "start" | "center" | "end" | "stretch" | "baseline";
  justify?: "start" | "center" | "end" | "between" | "around" | "evenly";
  wrap?: boolean;
  grow?: number;
  style?: StyleRef;
  onLayout?: (size: { width: number; height: number }) => void;
  children?: UiNode;
}

/** Frozen style objects by their text: made once, so the reconciler does not write the same definition again each render
 *  (a frozen definition's text is kept by the object) */
const made = new Map<string, StyleRef>();
function once(o: Record<string, unknown>): StyleRef {
  const k = JSON.stringify(o);
  let v = made.get(k);
  if (v === undefined) {
    for (const [name, x] of Object.entries(o))   // (a copy of a mod's array or object: theirs is left as it is)
      if (x !== null && typeof x === "object")
        o[name] = Object.freeze(Array.isArray(x) ? [...x] : { ...x });
    v = Object.freeze(o) as StyleRef;
    if (made.size < 512)
      made.set(k, v);
  }
  return v;
}

/** The props of a container as one style object (interned by its values: the same values are the same style) */
function flex(p: FlexProps): StyleRef | undefined {
  const o: Record<string, unknown> = {};
  if (p.gap !== undefined) o.gap = p.gap;
  if (p.padding !== undefined) o.padding = p.padding;
  if (p.align !== undefined) o.alignItems = p.align;
  if (p.justify !== undefined)
    o.justifyContent = ({ between: "spaceBetween", around: "spaceAround", evenly: "spaceEvenly" } as Record<string, string>)[p.justify]
      ?? p.justify;
  if (p.wrap !== undefined) o.flexWrap = p.wrap ? "wrap" : "noWrap";
  if (p.grow !== undefined) o.flexGrow = p.grow;
  return Object.keys(o).length ? once(o) : undefined;
}

/** Children along the line, in the text's direction (right to left in an RTL page) */
export function Row(p: FlexProps): UiNode {
  return <Box style={[s.row, flex(p), p.style]} onLayout={p.onLayout}>{p.children}</Box>;
}

/** Children down */
export function Column(p: FlexProps): UiNode {
  return <Box style={[s.column, flex(p), p.style]} onLayout={p.onLayout}>{p.children}</Box>;
}

/** Children over each other: the first in the flow (it gives the Stack its size), each other over it, filling it */
export function Stack(p: FlexProps): UiNode {
  const kids = Array.isArray(p.children) ? p.children : [p.children];
  return (
    <Box style={[s.stack, flex(p), p.style]} onLayout={p.onLayout}>
      {kids.map((c, i) => (i === 0 ? c : <Box key={"over" + i} style={s.over}>{c}</Box>))}
    </Box>
  );
}

/** Cells of `columns` equal tracks (or the tracks given), rows as tall as their tallest */
export function Grid(p: FlexProps & { columns?: number | readonly (number | string)[] }): UiNode {
  return (
    <Box style={[once({ display: "grid", gridTemplateColumns: p.columns ?? 2, gap: p.gap ?? "$space.3" }), flex(p), p.style]}
      onLayout={p.onLayout}>
      {p.children}
    </Box>
  );
}

/** Room: `size` virtual px along its parent, or all the free room there is */
export function Spacer(p: { size?: number }): UiNode {
  return <Box style={p.size === undefined ? s.grow : once({ size: { width: p.size, height: p.size }, flexShrink: 0 })} />;
}

/** A fine line across its parent (`vertical`: down a Row) */
export function Divider(p: { vertical?: boolean; style?: StyleRef }): UiNode {
  return <Box style={withStyle(p.vertical ? s.dividerAcross : s.divider, p.style)} />;
}

/** A heading's rows: its title small in the accent colour, starting where the rows' labels do, then them (`rule`: a
 *  line under the title) */
export function Section(p: FlexProps & { title: string; rule?: boolean; collapsible?: boolean; id?: string }): UiNode {
  const key = p.id ?? p.title;
  const can = p.collapsible !== false;
  const [shut, setShut] = useState(can && shutSections.get(key) === true);
  const [tall, setTall] = useState<number | null>(null);
  if (!can) {
    return (
      <Box style={[s.section, flex(p), p.style]} onLayout={p.onLayout}>
        <Text style={s.sectionTitle}>{p.title}</Text>
        {p.rule ? <Divider /> : null}
        {p.children}
      </Box>
    );
  }
  const toggle = () => {
    shutSections.set(key, !shut);
    setShut(!shut);
  };
  // (its rows eased open and shut by their height, the chevron by its turn (the engine's transitions); shut, they are
  //  inert: cut away whole, and neither the focus nor the pointer takes them)
  const ease = once({
    flexDirection: "column", overflow: "clip", flexShrink: 0, ...(shut || tall !== null ? { size: { height: shut ? 0 : tall } } : {}),
    ...(tall !== null ? { transition: { size: { duration: 0.18, easing: "ease-out" } } } : {}),
  });
  return (
    <Box style={[s.section, flex(p), p.style]} onLayout={p.onLayout}>
      <Pressable style={s.sectionHead} label={p.title} focusKey={`@section:${key}`} selected={!shut} onPress={toggle}>
        <Text style={[s.sectionTitle, s.sectionTitleIn]}>{p.title}</Text>
        <Icon name="chevron-down" style={[s.sectionChevron, shut ? s.sectionChevronShut : null]} />
      </Pressable>
      {p.rule ? <Divider /> : null}
      <Box style={ease} inert={shut}>
        <Box style={s.sectionRows} onLayout={(z) => { if (z.height !== tall) setTall(z.height); }}>{p.children}</Box>
      </Box>
    </Box>
  );
}

/** The sections shut this session, by their id (or title): a Section shut stays shut while the game runs */
const shutSections = new Map<string, boolean>();

/** A page: the room its surface gives it, whole, its children down (a `Tabs` filling it, or a `PageBody`); `hints`:
 *  what the controller bar shows while the focus is in it */
export function Page(p: { style?: StyleRef; hints?: readonly Hint[]; children?: UiNode }): UiNode {
  return <Box style={withStyle(s.page, p.style)} hints={p.hints}>{p.children}</Box>;
}

/** A page's rows, down, scrolling in the room left: the focus scrolled into view with a row to spare, the wheel and
 *  the touchpad gliding (the engine's Scroll); hosted, its room is the column from the header's edge to the
 *  controller bar's top, growing as the bar slides out */
export function PageBody(p: { style?: StyleRef; children?: UiNode }): UiNode {
  return <Scroll style={s.pageFill}><Box style={withStyle(s.pageRows, p.style)}>{p.children}</Box></Scroll>;
}

/** A page a link opened, its first row "‹ Back" (`back`: the word, in the mod's language; focused first, Back's
 *  press `onBack`), then its title's section and its rows: every sub-page's shape, so each starts with Back */
export function SubPage(p: { back: string; title: string; onBack: () => void; autoFocus?: boolean; children?: UiNode }):
  UiNode {
  return (
    <>
      <Link back label={p.back} focusKey="@back" autoFocus={p.autoFocus ?? true} onPress={p.onBack} />
      <Section title={p.title} collapsible={false}>{p.children}</Section>
    </>
  );
}

/** A link to another page (or any action of its own row): across the row from the labels' start to the controls'
 *  end, drawn as the inputs' wells are, its label at the start and a chevron at the end, `value` (muted) and any
 *  children before the chevron; `back`: the chevron first, pointing back; `inline`: the well alone, not in a Field's
 *  row (for a row a mod lays out itself) */
export function Link(p: {
  label: string; onPress?: () => void; back?: boolean; inline?: boolean; value?: string; help?: string;
  focusKey?: string; autoFocus?: boolean; disabled?: boolean; style?: StyleRef; children?: UiNode;
}): UiNode {
  const name = <Text style={s.linkName} maxLines={1}>{p.label}</Text>;
  const well = (
    <Pressable style={withStyle(p.back ? [s.link, s.back] : s.link, p.style)} label={p.label} help={p.help}
      focusKey={p.focusKey} autoFocus={p.autoFocus} disabled={p.disabled} onPress={p.onPress}>
      {p.back ? <Icon name="chevron-left" style={s.chevron} /> : name}
      {p.back ? name : p.children ?? null}
      {!p.back && p.value ? <Text style={s.linkValue}>{p.value}</Text> : null}
      {p.back ? null : <Icon name="chevron-right" style={s.chevron} />}
    </Pressable>
  );
  return p.inline ? well : <Field>{well}</Field>;
}

/** A raised panel with a soft shadow; `over`: the Insert menu's card, over the live game, 80% opaque (`compact`: 70%) */
export function Card(p: FlexProps & { over?: boolean; compact?: boolean }): UiNode {
  return (
    <Box style={[s.card, p.over ? s.cardOver : null, p.over && p.compact ? s.cardOverCompact : null, flex(p), p.style]}
      onLayout={p.onLayout}>
      {p.children}
    </Box>
  );
}

/** A small pill of text */
export function Badge(p: { tone?: "plain" | "accent" | "danger"; style?: StyleRef; children?: UiNode }): UiNode {
  const tone = p.tone === "accent" ? s.badgeAccent : p.tone === "danger" ? s.badgeDanger : null;
  return <Box style={[s.badge, tone, p.style]}><Text style={s.badgeText}>{p.children}</Text></Box>;
}

const FILL_TONE = { accent: null, danger: s.fillDanger, warn: s.fillWarn, good: s.fillGood };

/** A track and its fill: value of max (default 1), in its tone (or fillStyle's colour); style is the track's. The
 *  fill's share is a whole percent, so at most 101 styles */
export function Progress(p: {
  value: number; max?: number; tone?: keyof typeof FILL_TONE; fillStyle?: StyleRef; style?: StyleRef;
}): UiNode {
  const max = p.max ?? 1;
  const v = p.value / max;
  const share = max > 0 && Number.isFinite(v) ? Math.round(Math.min(1, Math.max(0, v)) * 100) : 0;
  const fill = [s.fill, FILL_TONE[p.tone ?? "accent"], p.fillStyle ?? null,
    once({ size: { width: share + "%", height: "100%" } })];
  return <Box style={withStyle(s.track, p.style)}><Box style={fill} /></Box>;
}

/** A button: its label (children) on the theme's raised cell, its edge lit by the game's highlight, filled while
 *  pressed; label is its name for the help box (its text, when left out, is not) */
export function Button(p: {
  onPress?: () => void; disabled?: boolean; label?: string; help?: string; focusKey?: string; autoFocus?: boolean;
  onFocus?: () => void; onBlur?: () => void; onReset?: () => void; style?: StyleRef; children?: UiNode;
  /** "secondary": the inputs' well across its room (a settings row's action); "primary": an important action. */
  variant?: "default" | "secondary" | "primary";
}): UiNode {
  const label = typeof p.children === "string" || typeof p.children === "number"
    ? <Text style={s.label}>{p.children}</Text> : p.children;
  return (
    <Pressable style={withStyle(p.variant === "secondary" ? [s.button, s.buttonSecondary]
      : p.variant === "primary" ? [s.button, s.buttonPrimary] : s.button, p.style)} onPress={p.onPress} disabled={p.disabled} label={p.label}
      help={p.help} focusKey={p.focusKey} autoFocus={p.autoFocus} onFocus={p.onFocus} onBlur={p.onBlur}
      onReset={p.onReset}>
      {label}
    </Pressable>
  );
}

/** On or off: a checkbox, the launcher's (a small well, a check on the theme's good colour when on). With a label, a
 *  settings row: the label at the start and the box where every row's control starts (a click on the label checks it
 *  too); onChange(!value) when pressed */
export function Checkbox(p: {
  label?: string; value: boolean; onChange?: (value: boolean) => void; disabled?: boolean; help?: string;
  focusKey?: string; autoFocus?: boolean; onReset?: () => void; style?: StyleRef;
}): UiNode {
  const box = (
    <Pressable style={withStyle(s.check, p.label === undefined ? p.style : undefined)} selected={p.value}
      disabled={p.disabled} label={p.label} help={p.help} focusKey={p.focusKey} autoFocus={p.autoFocus}
      onReset={p.onReset} onPress={p.onChange ? () => p.onChange?.(!p.value) : undefined}>
      <Icon name="check" style={s.checkMark} />
    </Pressable>
  );
  return p.label === undefined ? box : <Field label={p.label} style={p.style} compact>{box}</Field>;
}

/** The same as Checkbox (its old name: the kit's on and off is a checkbox now) */
export const Toggle = Checkbox;

/** A labelled row: the label at the start, the control at the end, the menu's row height. With no label, its control
 *  spans the row: from where the other rows' labels start to where their controls end */
export function Field(p: { label?: string; style?: StyleRef; compact?: boolean; children?: UiNode }): UiNode {
  if (p.label === undefined)
    return <Box style={withStyle(s.field, p.style)}><Box style={s.fieldWhole}>{p.children}</Box></Box>;
  return (
    <Box style={withStyle(s.field, p.style)} focusRow>
      <Text style={s.fieldLabel} maxLines={1}>{p.label}</Text>
      <Box style={p.compact ? s.fieldCompact : s.fieldControl}>{p.children}</Box>
    </Box>
  );
}

/** A declared setting's value as it is kept (longshot/settings): a keybind's is an object */
type Kept = boolean | number | string | { key: string | null; pad: string | null } | null;

/** One of the mod's declared settings (its manifest's "settings", by id) as its standard row, bound to its value as
 *  useSetting binds it: a toggle a Toggle, a choice a Choice, a slider a Slider, a keybind a Keybind; a number, a text
 *  and a colour a TextInput whose Enter sets it */
export function SettingRow(p: { id: string; style?: StyleRef }): UiNode {
  const spec = settingSpec(p.id);
  const [value, set] = useSetting(p.id) as [Kept, (v: Kept) => void];
  const [draft, setDraft] = useState<string | null>(null);
  if (spec === null)
    throw new TypeError(`<SettingRow id="${p.id}">: its manifest (mod.toml) declares no setting "${p.id}"`);
  const help = spec.help ?? undefined;
  const typed = (parse: (t: string) => Kept | undefined, hidden: boolean) => (
    <Field label={spec.label} style={p.style}>
      <TextInput help={help} maxLength={spec.maxLength ?? undefined}
        placeholder={hidden && value ? "(set)" : undefined}
        value={draft ?? (hidden || value === null || value === undefined ? "" : String(value))}
        onChange={(t: string) => setDraft(t)}
        onSubmit={(t: string) => {
          setDraft(null);
          const v = parse(t);
          if (v === undefined) return;
          try {
            set(v);
          } catch {
            // (not one of its values: the row shows the value it keeps)
          }
        }} />
    </Field>
  );
  switch (spec.type) {
    case "toggle":
      return <Toggle label={spec.label} help={help} value={value === true} onChange={(v) => set(v)} style={p.style} />;
    case "choice":
      return (
        <Field label={spec.label} style={p.style}>
          <Choice help={help} options={spec.options ?? []} value={typeof value === "number" ? value : 0}
            onChange={(i: number) => set(i)} />
        </Field>
      );
    case "slider":
      return (
        <Field label={spec.label} style={p.style}>
          <Slider help={help} min={spec.min ?? 0} max={spec.max ?? 1} step={spec.step ?? undefined}
            value={typeof value === "number" ? value : spec.min ?? 0} onChange={(v: number) => set(v)} />
        </Field>
      );
    case "keybind": {
      const kept = value !== null && typeof value === "object" ? value : null;
      return (
        <Field label={spec.label} style={p.style}>
          <Keybind help={help} value={kept && kept.key ? kept.key : ""}
            onChange={(k: string) => set({ key: k === "" ? null : k, pad: kept ? kept.pad : null })} />
        </Field>
      );
    }
    case "number":
      return typed((t) => {
        const n = Number(t);
        return t.trim() !== "" && Number.isFinite(n) ? n : undefined;
      }, false);
    case "color":
      return typed((t) => t, false);
    default:
      return typed((t) => t, spec.secret === true);
  }
}
