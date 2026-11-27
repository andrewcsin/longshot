// The Insert menu, a system mod (system/menu): its tabs, pages, headings and order its own (layout.ts, by each
// setting's .ini key), each row as the game's settings declare it (longshot/settings-host), drawn with longshot/ui as one settings page (its root mounted on "settings"), which the
// Insert menu hosts as its body (docs/dev/reference/settings-declarations.md). Every text is shown in the menu's language
// (host.ts: the renderer gives each as a key and its values, longshot/i18n's t shows it from strings/<lang>.json). The renderer keeps each
// row's effect; everything shown is drawn here: the tab strip (a Tabs, which the menu draws on its banner), a section a
// heading, a Toggle, Choice, Slider, Button, TextInput or Text a row (a binding a line of Choices, Keybinds, a Toggle and
// a Reset), each input's focusKey its row's key, so the focus stays on a row as the page is drawn again. A row with a
// question (`confirm`) asks it first in the page's stead; an input of a binding another control uses asks first too
// (Swap, chosen first, or Cancel). The Mods tab's body is a slot the Mods tab system mod (system/mods-tab) fills. Back
// presses the page's "@back" (or "@no") control, else the menu goes back itself; "@close:" controls close the menu.
//
// The renderer's questions (Restart Needed, the Output resolution preview's Keep changes? and its countdown) and the
// Microphone level line are the menu's own, in its words, from the renderer's status (settingsHost.status, one cheap
// call a frame while the menu is open).
//
// Cheap while the menu is closed: nothing is read. While it is open and idle, a frame costs one status read: the shown
// page's rows are read in one call (settingsHost.rows, one hold of the
// renderer's menu lock) only when something may have changed them: a change the menu made settled, the menu opened, the
// declarations' generation moved on (settingsHost.changed), or REREAD_S of game time passed (a change the menu did not
// make: a key, an effect's GPU time). A live row (flags.live: the mic meter) of the shown page is read every frame, alone
// in that frame's one call. The declarations are read once a generation, in a frame of their
// own. A read that finds every row as it was changes nothing (no render, no UI op); a row that changed is a new object
// alone, so only its line is drawn again (SettingLine is memo's). A tab or page switched to keeps the page before whole
// for one more frame, then is drawn whole, its rows read in one call: never a page with rows missing.
// TSX, compiled by the game as it loads it.

import { Box, Choice, Keybind, Scroll, Slider, Slot, Tabs, Text, TextInput, Window, memo, mount, styles, useEvent,
  useFrame, useMemo, useRef, useState } from "longshot/ui";
import type { Mounted, StyleRef, UiNode } from "longshot/ui";
import { Button, Column, Field, Progress, Row, Section, Toggle } from "longshot/ui/kit";
import * as host from "./host.ts";   // (longshot/settings-host, its texts in the menu's language)
import { tr as t } from "./host.ts";   // (longshot/i18n's t, each text kept until the language changes)
import type { Decl as SettingsHostDecl, Row as SettingsHostRow } from "./host.ts";
import { lang } from "longshot/i18n";
import log from "longshot/log";
import { BIND, CHOICES, MODS_SLOT, MODS_TAB, RECORDING_ROWS, START, askingOf, bindValue, helpOf, laidOut, listOf, micTexts,
  pageKeys, pageLines, panelKeys, questionOf, swapOf, tabsOf, valuesOf } from "./view.ts";
import type { SettingsHostStatus } from "longshot/settings-host";
import type { Asking, View } from "./view.ts";
import { CREDITS, MARKS } from "./credits.ts";

const st = styles({
  /** The page: the hosted body whole, its Tabs filling it. */
  page: { flexDirection: "column", size: { width: "100%", height: "100%" } },
  /** (as tall as the room left, and no taller: what scrolls inside it scrolls) */
  fill: { flexGrow: 1, flexDirection: "column", size: { width: "100%" }, minSize: { height: 0 } },
  /** A panel's rows, down. */
  rows: {
    flexDirection: "column", gap: "$space.2",
    padding: { left: "$space.4", right: "$space.4", top: "$space.2", bottom: "$space.4" },
  },
  /** A binding's label beside its inputs: its whole text first (up to half the row), the inputs the rest. */
  bindLabel: { flexGrow: 1, flexShrink: 0, maxSize: { width: "50%" } },
  /** A binding's Choice or Keybind: gives way to its label. */
  bindInput: { flexShrink: 1, minSize: { width: 0 } },
  /** A row's input beside a button, in its Field's control: the room the button leaves (so the pair ends where the other
   *  rows' controls do, and starts where theirs do). */
  grow: { flexGrow: 1, minSize: { width: 0 } },
  muted: { color: "$muted" },
  danger: { color: "$danger" },
  meter: { size: { width: 540, height: 12 } },
});

/** What the page is drawn from: the declarations of a generation, and the shown page's rows. */
interface Data {
  readonly generation: number;
  /** The declarations and the page's rows read: false until both are, its first frame (the page says Loading). */
  readonly ready: boolean;
  readonly decls: readonly SettingsHostDecl[];
  /** The page whose rows these are (its id, null for none): a tab or page switched to has none read yet. */
  readonly page: string | null;
  /** The page's rows and the questions: a row unchanged since the read before keeps its object (memo skips its line). */
  readonly rows: ReadonlyMap<string, SettingsHostRow | null>;
  /** The view these rows are of: the page drawn (a tab or page switched to shows once its rows are read). */
  readonly view: View;
  /** What the renderer does now (its question, the microphone test), read each frame: the same object while unchanged. */
  readonly status: SettingsHostStatus;
  /** The settings a restart applies, in the menu's language, while the renderer asks to restart. */
  readonly restartNames: string;
}

const NO_STATUS: SettingsHostStatus = { question: "", previewSeconds: 0, mic: { state: 0, levels: [0, 0] }, upscaler: null,
  menuOpen: false, restart: [] };
const EMPTY: Data = { generation: -1, ready: false, decls: [], page: null, rows: new Map(), view: START,
  status: NO_STATUS, restartNames: "" };

/** Whether two statuses read the same (the fields the menu draws by). */
function sameStatus(a: SettingsHostStatus, b: SettingsHostStatus): boolean {
  return a.question === b.question && a.previewSeconds === b.previewSeconds && a.mic.state === b.mic.state
    && a.mic.levels[0] === b.mic.levels[0] && a.mic.levels[1] === b.mic.levels[1]
    && a.restart.length === b.restart.length && a.restart.every((k, i) => k === b.restart[i]);
}

/** The settings a restart applies (the game's list, `status.restart`), in the menu's language: each its row's label
 *  ("the mods" for theirs), "A, B and C". */
function restartNames(keys: readonly string[]): string {
  // (rows of other pages too: their declarations read for their labels alone, a few keys, once a generation)
  const missing = keys.filter((k) => k !== "mods" && !labels.has(k));
  if (missing.length) {
    for (const d of host.made(host.readDecls(missing, [], -1).decls ?? []))
      labels.set(d.key, d.label);
    for (const k of missing)
      if (!labels.has(k))
        labels.set(k, k);
  }
  const label = (k: string) => (k === "mods" ? t("the mods") : labels.get(k) ?? k);
  return listOf(keys.map(label), (k, v) => t(k, v));
}

/** The rows' labels by key, from every declaration read in this generation (the restart question names rows of other
 *  pages). */
const labels = new Map<string, string>();

/** Game seconds between reads of the shown page's rows while nothing asks for one sooner. */
const REREAD_S = 0.25;

/** The shown page's declarations, laid out with the menu's tabs and pages, and the generation and page they were read
 *  for (settingsHost.decls reads a page at a time; a read again of the same generation costs a compare). */
let declsRead: { readonly generation: number; readonly page: string | null; readonly decls: readonly SettingsHostDecl[] }
  | null = null;
/** Game seconds between a declarations' read that faulted and the next. */
const DECLS_RETRY_S = 25;
/** A declarations' read under way: still set at the next frame, it faulted. */
let declsAsked = false;
/** Game seconds before the declarations may be read again (after a read that faulted). */
let declsWait = 0;
/** The menu's own tabs and pages alone (the layout's, in the menu's language), for the page shown before any read. */
let index: { readonly lang: string; readonly decls: readonly SettingsHostDecl[] } | null = null;
function tabsAndPages(): readonly SettingsHostDecl[] {
  const l = lang();
  if (index?.lang !== l)
    index = { lang: l, decls: laidOut([], (english) => t(english), null) };
  return index.decls;
}
/** A read wanted at the next frame: a change the menu made settled, the menu opened, the generation moved on. */
let stale = true;
/** Game seconds since the rows were read. */
let since = 0;

/** A row's value texts asked of the renderer (host.texts), by key and values: read again once the generation moves on. */
/** A binding's Toggle cell's help, by its key (English, the strings' keys): Sprint's says what its toggle does. */
export const TOGGLE_HELP: Readonly<Record<string, string>> = {
  bind_sprint: "Toggle for Sprint: On, a press of its key or button starts Sprint and the next ends it; Off, Link "
    + "sprints only while you hold it. A toggled sprint ends when Link stops, attacks, targets with ZL, uses an item, "
    + "talks, swims or climbs; a roll keeps it, and opening Insert, pausing or losing focus does not end it. On by default.",
};

const texts = new Map<string, string[]>();
function textsCached(key: string, values: readonly number[]): string[] {
  const k = `${key}\u0000${values.join(",")}`;
  let said = texts.get(k);
  if (said === undefined) {
    said = host.texts(key, [...values]);
    texts.set(k, said);
  }
  return said;
}

/** A change refused: said once a kind in the log (the renderer's answer is the row's state, drawn next frame). */
const told = new Set<string>();
function refused(what: string, e: unknown) {
  const why = e instanceof Error ? e.message : String(e);
  if (!told.has(what)) {
    told.add(what);
    log.warn(`${what}: ${why}`);
  }
}

function settle(what: string, p: Promise<boolean>) {
  // (settled: the renderer has it, so its rows are read again next frame)
  p.then(() => { stale = true; }, (e: unknown) => { stale = true; refused(what, e); });
}

/** The page shown's id: the page a link opened, else the tab's. */
function shownPage(decls: readonly SettingsHostDecl[], view: View): string | null {
  if (view.page)
    return view.page.id;
  const tabs = tabsOf(decls);
  return tabs[Math.min(view.tab, tabs.length - 1)]?.key ?? null;
}

/** Whether a row reads as it did: field by field (a row's state is flat). */
function sameRow(a: SettingsHostRow | null, b: SettingsHostRow | null): boolean {
  if (a === b)   // (host.rows gives a row read again with the same fields as the same object)
    return true;
  if (a === null || b === null)
    return a === b;
  const ka = Object.keys(a) as (keyof SettingsHostRow)[];
  return ka.length === Object.keys(b).length && ka.every((k) => a[k] === b[k]);
}

/** The keys a read of the shown page reads (its rows and the questions) and its live ones (flags.live: a meter), kept by
 *  the declarations and the page they were worked out from (an idle frame works out nothing). */
let keysOf: { decls: readonly SettingsHostDecl[]; page: string | null; all: string[]; live: string[] } | null = null;
function pageRead(decls: readonly SettingsHostDecl[], page: string | null): { all: string[]; live: string[] } {
  if (keysOf?.decls !== decls || keysOf.page !== page) {
    const all = [...new Set(page === null || page === MODS_TAB ? [] : pageKeys(decls, page))];
    const live = new Set(decls.filter((d) => d.flags.live).map((d) => d.key));
    keysOf = { decls, page, all, live: all.filter((k) => live.has(k)) };
  }
  return keysOf;
}

/** The data read again, when it is due (stale, REREAD_S passed, or another page shown): the declarations when their
 *  generation moved on (alone that frame), else the shown page's rows and the questions in one call. `before` itself
 *  when nothing changed, so an idle frame renders nothing. */
function read(before: Data, view: View, dt: number): Data {
  host.langNow();   // (the texts kept are of one language: another, and they are looked up again)
  since += Number.isFinite(dt) && dt > 0 ? dt : 0;
  const same = (): Data => view === before.view ? before : { ...before, view };
  const due = stale || since >= REREAD_S || !before.ready;
  const page = shownPage(declsRead?.decls ?? tabsAndPages(), view);
  if (declsWait > 0)
    declsWait -= Number.isFinite(dt) && dt > 0 ? dt : 1 / 60;   // (a frame, when the game time stands still)
  if (declsAsked) {
    // (the last frame's read never came back: its call ran past the budget and faulted. Asked again only after
    // DECLS_RETRY_S, not every frame: three faults in a minute would stop the menu)
    declsAsked = false;
    declsWait = DECLS_RETRY_S;
  }
  if ((due || declsRead?.page !== page) && declsWait <= 0) {
    // (the shown page's declarations: read again when the page changed or the generation moved on (the renderer moves
    // it when the menu's language changes too); the same generation's read answers null, a compare)
    const known = declsRead !== null && declsRead.page === page ? declsRead.generation : -1;
    const keys = page === null || page === MODS_TAB ? [] : panelKeys(page);
    declsAsked = true;
    const got = host.readDecls(keys, page === null ? [] : [page], known);
    declsAsked = false;
    if (got.decls !== null) {
      // (a page's few declarations made and laid out in the read's frame, its rows read below)
      if (got.generation !== declsRead?.generation)
        labels.clear();
      const made = host.made(got.decls);
      for (const x of made)
        labels.set(x.key, x.label);
      declsRead = { generation: got.generation, page, decls: laidOut(made, (english) => t(english), page) };
      texts.clear();
      stale = true;   // (its rows read whole at the next frame)
      // (the declarations alone in this frame, their read and their layout; the rows and the drawing at the next: the
      //  two together were past the 2 ms frame warning on the menu's first open)
      return before;
    }
  }
  if (declsRead === null || declsRead.page !== page)
    return before;   // (its declarations not read yet (a read that faulted, waiting): the page before till then)
  const decls = declsRead.decls;
  const generation = declsRead.generation;
  const switched = !before.ready || page !== before.page || generation !== before.generation;
  // (between the reads of them all, the page's live rows alone (a meter), every frame, in the same one call)
  const whole = due || switched;
  const { all, live } = pageRead(decls, page);
  const keys = whole ? all : live;
  // (the renderer's status every frame: its question's countdown and the microphone's levels move)
  const read = host.status();
  const status = sameStatus(read, before.status) ? before.status : read;
  const restart = status.question === "restart" && (whole || status !== before.status) ? restartNames(status.restart)
    : status.question === "restart" ? before.restartNames : "";
  if (!whole && !keys.length) {
    if (status === before.status && restart === before.restartNames)
      return same();
    return { ...before, view, status, restartNames: restart };
  }
  if (whole) {
    stale = false;
    since = 0;
  }
  // (the page's rows and the questions in one call; a page switched to is read whole, drawn whole from its first frame)
  const got = keys.length ? host.rows(keys) : [];
  const rows = new Map<string, SettingsHostRow | null>(whole ? [] : before.rows);
  let changed = switched || (whole && keys.length !== before.rows.size);
  keys.forEach((k, i) => {
    const now = got[i] ?? null;
    const was = before.rows.get(k);
    const kept = was !== undefined && sameRow(was, now);
    rows.set(k, kept ? was : now);
    changed ||= !kept;
  });
  if (!changed && status === before.status && restart === before.restartNames)
    return same();
  return { generation, ready: true, decls, page, rows, view, status, restartNames: restart };
}

interface RowProps {
  readonly d: SettingsHostDecl;
  readonly s: SettingsHostRow;
  readonly ask: (a: Asking) => void;
  readonly open: (id: string, label: string) => void;
  /** A link's: the page Back left, its link focused again (autoFocus). */
  readonly came?: string | null;
  /** Its Field's style. */
  readonly style?: StyleRef;
  /** A button after its input, in the Field's control. */
  readonly after?: UiNode;
}

/** The texts of a row's values: its own choices, else the renderer's. */
function textsOf(d: SettingsHostDecl, values: readonly number[]): string[] {
  const missing = values.some((_, i) => d.choices[i] === undefined);
  const theirs = missing ? textsCached(d.key, values) : [];
  return values.map((v, i) => d.choices[i] ?? theirs[i] ?? String(v));
}

/** A press of the row: asked first when it has a question. */
function press(d: SettingsHostDecl, ask: (a: Asking) => void) {
  if (d.confirm)
    ask(askingOf(d, { kind: "press" }, t));
  else
    settle(d.key, host.press(d.key));
}

/** An input with a button after it, the pair filling its Field's control (the input the room the button leaves); the
 *  input alone when there is none. */
function Beside({ after, children }: { after?: UiNode; children?: UiNode }) {
  return after ? <Row>{children}{after}</Row> : <>{children}</>;
}

function ChoiceRow({ d, s, style, after }: RowProps) {
  const values = valuesOf(d, CHOICES, s.value);
  const help = helpOf(d, s);
  const disabled = s.fixed || s.locked !== "";
  if (!values) {
    // (more values than a Choice holds: a plain slider)
    return (
      <Field label={d.label} style={style}>
        <Slider label={d.label} focusKey={d.key} help={help} disabled={disabled} value={s.value} min={d.lo} max={d.hi}
          step={Math.max(d.step, 1)}
          onChange={(v) => settle(d.key, host.set(d.key, Math.round(v)))} />
      </Field>
    );
  }
  const index = Math.max(values.indexOf(s.value), 0);
  return (
    <Field label={d.label} style={style}>
      <Beside after={after}>
        <Choice style={after ? st.grow : undefined} label={d.label} focusKey={d.key} help={help} disabled={disabled}
          options={textsOf(d, values)} value={index} onReset={() => settle(d.key, host.set(d.key, d.default))}
          onChange={(i) => { const v = values[i]; if (v !== undefined) settle(d.key, host.set(d.key, v)); }} />
      </Beside>
    </Field>
  );
}

/** A control's inputs on a line: its name, its gamepad's two as choices of the renderer's inputs, its two keys as
 *  Keybinds, its toggle, and Reset (its defaults back, asked first), off while they are its defaults. */
function BindingRow({ d, s, ask }: RowProps) {
  const b = host.binding(d.key);
  if (!b)
    return null;
  const disabled = s.fixed || s.locked !== "";
  const bind = (slot: number, input: number | string | null) => {
    const question = host.bindQuestion(d.key, slot, input);
    if (question) {
      ask(swapOf(d, question, slot, input, t));
    } else
      settle(d.key, host.bind(d.key, slot, input, false));
  };
  const onText = b.toggle === null ? "" : textsCached(d.key, [bindValue(BIND.toggle, 1)])[0] ?? "";
  const names = b.inputs.map((x) => x.name);
  return (
    <Row>
      <Text style={st.bindLabel}>{d.label}</Text>
      {b.pad ? BIND.pad.map((slot, k) => (
        <Choice key={`pad${slot}`} style={st.bindInput} label={d.label} focusKey={`${d.key}:pad${slot}`} disabled={disabled} options={names}
          value={Math.max(names.indexOf(b.pad?.[k] ?? ""), 0)}
          onChange={(i) => { const x = b.inputs[i]; if (x) bind(slot, x.code); }} />
      )) : null}
      {BIND.keys.map((slot, k) => (
        <Keybind key={`key${slot}`} style={st.bindInput} label={d.label} focusKey={`${d.key}:key${slot}`} disabled={disabled}
          value={b.keys[k] ?? ""} onChange={(name) => bind(slot, name === "" ? null : name)} />
      ))}
      {b.toggle !== null ? (
        <Toggle label={d.label} focusKey={`${d.key}:toggle`} disabled={disabled} value={b.toggle === onText}
          help={TOGGLE_HELP[d.key] ? t(TOGGLE_HELP[d.key]) : undefined}
          onChange={(on) => bind(BIND.toggle, on ? 1 : 0)} />
      ) : null}
      <Button label={d.label} focusKey={`${d.key}:reset`} disabled={b.isDefault} onPress={() => press(d, ask)}>
        {d.verb || "Reset"}
      </Button>
    </Row>
  );
}

// ---- the tune bar: one slider's row in a strip at the screen's bottom, over the live game (the old menu's tune mode) ----

let tuneBar: Mounted | null = null;

/** A slider's row alone, in a docked window that leaves the game its input and its picture: changed while watching. */
function TuneBar({ d }: { d: SettingsHostDecl }) {
  const [s, setS] = useState<SettingsHostRow | null>(() => host.rows([d.key])[0] ?? null);
  useFrame(() => {
    const now = host.rows([d.key])[0] ?? null;
    if (JSON.stringify(now) !== JSON.stringify(s))
      setS(now);
  });
  if (!s)
    return null;
  const unit = d.unit;
  const values = unit === null ? valuesOf(d, CHOICES) : null;
  return (
    <Window title={d.label} dock="bottom" passInput>
      <Row align="center">
        <Text>{d.label}</Text>
        <Slider label={d.label} focusKey={d.key} help={helpOf(d, s)} value={s.value} min={d.lo} max={d.hi}
          step={Math.max(d.step, 1)} unit={unit ? unit : undefined} displayScale={d.displayScale ?? undefined}
          options={values ? textsOf(d, values) : undefined}
          commitOnRelease={d.flags.commitOnRelease || undefined}
          onChange={(v) => settle(d.key, host.set(d.key, Math.round(v)))} />
        <Button focusKey="@tune-done" onPress={() => { tuneBar?.unmount(); tuneBar = null; }}>{t("Done")}</Button>
      </Row>
    </Window>
  );
}

function tune(d: SettingsHostDecl) {
  tuneBar?.unmount();
  tuneBar = mount(<TuneBar d={d} />, { surface: "window", open: true });
}

function SettingLineOf(props: RowProps): UiNode {
  const { d, s, ask, open } = props;
  const help = helpOf(d, s);
  const disabled = s.fixed || s.locked !== "";
  switch (d.kind) {
    case "toggle":
      return <Toggle label={d.label} focusKey={d.key} help={help} disabled={disabled} value={s.value !== 0}
        onReset={() => settle(d.key, host.set(d.key, d.default))}
        onChange={(on) => {
          if (on && d.confirm)
            ask(askingOf(d, { kind: "set", value: 1 }, t));
          else
            settle(d.key, host.set(d.key, on ? 1 : 0));
        }} />;
    case "choice":
      if (d.verb) {
        // (a choice a press acts on: the button beside it)
        return (
          <ChoiceRow {...props} after={
            <Button label={d.label} focusKey={`${d.key}:press`} onPress={() => press(d, ask)}>{d.verb}</Button>} />
        );
      }
      return <ChoiceRow {...props} />;
    case "slider": {
      const unit = d.unit;   // (the renderer's: its values' texts the number and it, or null: texts of their own)
      // (texts of its own (Native, Auto): a Slider showing them, when it has few enough values; else its numbers)
      const values = unit === null ? valuesOf(d, CHOICES) : null;
      if (unit === null && !values)
        return <ChoiceRow {...props} />;
      return (
        <Field label={d.label}>
          <Row>
            <Slider style={st.grow} label={d.label} focusKey={d.key} help={help} disabled={disabled} value={s.value}
              min={d.lo} max={d.hi} step={Math.max(d.step, 1)} unit={unit ? unit : undefined}
              displayScale={d.displayScale ?? undefined} options={values ? textsOf(d, values) : undefined}
              commitOnRelease={d.flags.commitOnRelease || undefined}
              onReset={() => settle(d.key, host.set(d.key, d.default))}
              onChange={(v) => settle(d.key, host.set(d.key, Math.round(v)))} />
            {/* (Tune: the menu closes ("@close:"), and this row alone stays over the live game) */}
            <Button label={d.label} focusKey={`@close:${d.key}`} disabled={disabled}
              help={t("Tune it over the game: the menu closes, this row stays at the screen's bottom.")}
              onPress={() => tune(d)}>{t("Tune")}</Button>
          </Row>
        </Field>
      );
    }
    case "button":
    case "link":
      return (
        <Button label={d.label} focusKey={d.key} help={help || undefined} disabled={s.locked !== ""}
          autoFocus={d.kind === "link" && !!props.came && d.opens === props.came}
          onPress={() => (d.kind === "link" ? open(d.opens, d.label) : press(d, ask))}>
          <Text>{d.kind === "link" ? `${d.label} >` : d.label}</Text>
          {d.kind === "button" && s.text ? <Text style={st.muted}>{s.text}</Text> : null}
        </Button>
      );
    case "text":
      return (
        <Field label={d.label}>
          <TextInput label={d.label} focusKey={d.key} help={help} disabled={disabled} value={s.text} placeholder={t("None")}
            onSubmit={(t) => settle(d.key, host.putText(d.key, t))} />
        </Field>
      );
    case "line":   // (a line with a range is a meter: its text, then its level as the kit's bar, lo to hi; the Microphone level's)
      return d.hi > d.lo ? (
        <Column gap="$space.1">
          <Text>{s.text || d.label}</Text>
          <Progress value={Math.max(0, s.value - d.lo)} max={d.hi - d.lo} style={st.meter} />
        </Column>
      ) : <Text>{d.label}</Text>;
    case "binding":
      return <BindingRow {...props} />;
    default:
      return null;
  }
}
/** The Microphone level line: the test's levels and what it hears, in the menu's words, and the adjusted level's bar. */
function MicLine({ d, status }: { d: SettingsHostDecl; status: SettingsHostStatus }) {
  const m = micTexts(status.mic.state, status.mic.levels);
  const said = (x: { key: string; vars: readonly (number | string)[] }) => t(x.key, [...x.vars]);
  const what = m.status.map(said).join("");
  return (
    <Column gap="$space.1">
      <Text>{`${d.label}: ${said(m.label)}`}</Text>
      <Progress value={Math.min(Math.max(status.mic.levels[1], 0), 1000)} max={1000} style={st.meter} />
      {what ? <Text style={st.muted}>{what}</Text> : null}
    </Column>
  );
}

/** The empty Play recording page's line: none yet, and a press records one (Record input's press). */
function NoRecordings({ d }: { d: SettingsHostDecl }) {
  return (
    <Button label={d.label} focusKey={d.key} help={d.help || undefined}
      onPress={() => settle("record_input", host.press("record_input"))}>
      <Text>{d.label}</Text>
      <Text style={st.muted}>{t("Record one")}</Text>
    </Button>
  );
}

/** A row's line, drawn again only when its declaration or its state changed by their fields (memo). */
const SettingLine = memo(SettingLineOf);

/** A page's rows, its headings made sections; a section with no row shown is left out. */
function PageRowsOf({ data, page, ask, open, came }: { data: Data; page: string; ask: (a: Asking) => void;
  open: (id: string, label: string) => void; came?: string | null }) {
  const out: UiNode[] = [];
  let section: UiNode[] | null = null;
  let title = "";
  const flush = () => {
    if (section)
      out.push(<Section key={`@section:${out.length}`} title={title}>{section}</Section>);
    section = null;
  };
  // (the Play recording page's empty line: only while nothing else on it is shown)
  const recordings = RECORDING_ROWS.some((k) => data.rows.get(k)?.shown);
  for (const l of pageLines(data.decls, page, (k) => data.rows.get(k) ?? null)) {
    if ("heading" in l) {
      flush();
      section = [];
      title = l.heading.label;
      continue;
    }
    if ((l.row.key === "no_recordings" && recordings) || (l.row.key === "microphone_level" && !(data.status.mic.state & 1)))
      continue;   // (the meter only while the test runs, as the renderer's row was)
    const line = l.row.key === "microphone_level" ? <MicLine key={l.row.key} d={l.row} status={data.status} />
      : l.row.key === "no_recordings" ? <NoRecordings key={l.row.key} d={l.row} />
      : <SettingLine key={l.row.key} d={l.row} s={l.state} ask={ask} open={open}
        came={l.row.kind === "link" ? came : undefined} />;
    if (section)
      (section as UiNode[]).push(line);
    else
      out.push(line);
  }
  flush();
  return <>{out}</>;
}

/** A page's rows drawn again only when what they show changed: its declarations, its rows' states, the microphone's
 *  meter (the status, while the test runs), the page or the callbacks; a view's change alone (a question asked, the
 *  page before kept a frame) or a status that moves nothing shown draws none of it again. */
const PageRows = memo(PageRowsOf, (a, b) => a.page === b.page && a.ask === b.ask && a.open === b.open
  && a.came === b.came
  && a.data.decls === b.data.decls && a.data.rows === b.data.rows
  && (a.data.status === b.data.status || ((a.data.status.mic.state & 1) === 0 && (b.data.status.mic.state & 1) === 0)));

/** The About page's id, a page of the menu mod's own (the Debug tab's last line opens it). */
const ABOUT = "@about";

/** About: the version is the banner's; the third-party parts Longshot ships, each with its licence, and the vendor's mark
 *  of the upscaler in use (NVIDIA DLSS, AMD FSR, Intel XeSS), only while it is. */
function AboutPage() {
  const { upscaler } = host.state();   // (the renderer's, by its id: never its row's text)
  return (
    <>
      {MARKS.filter((m) => m.upscaler === upscaler).map((m) => (
        <Section key={m.upscaler} title={t("Upscaler")}>
          <Text>{m.line}</Text>
        </Section>
      ))}
      <Section title={t("Credits")}>
        <Text style={st.muted}>{t("Longshot is built with these, each under its own licence:")}</Text>
        {CREDITS.map((c) => (
          <Text key={c.folder}>{`${c.name}: ${c.licence}. ${c.url}`}</Text>
        ))}
      </Section>
    </>
  );
}

/** The page's root: the hosted body whole. */
function Page({ children }: { children?: UiNode }) {
  return <Box style={st.page}>{children}</Box>;
}

/** What scrolls in the page: its rows, down. */
function Body({ children }: { children?: UiNode }) {
  return <Scroll style={st.fill}><Box style={st.rows}>{children}</Box></Scroll>;
}

function Menu() {
  const [view, setView] = useState<View>(START);
  const [held, setData] = useState<Data>(EMPTY);
  const [menuOpen, setMenuOpen] = useState(() => host.state().menuOpen);
  useEvent(host.changed, (c) => {
    stale = true;   // (the generation moved on, or the menu opened or closed: read again)
    setMenuOpen(c.menuOpen);
  });
  // (read only while the menu is open: closed, the script costs nothing a frame)
  // (a tab or page just switched to is drawn once read() has read it whole, its next frame, the page before till then:
  //  drawn with the rows of the page before, it would show a frame of only its buttons and lines)
  const data = held;
  // (a page switched to (or the first): its rows read in one frame, drawn at the next; the read and the drawing
  //  together were past the 2 ms frame warning on the menu's first open)
  const readAhead = useRef<Data | null>(null);
  useFrame((f) => {
    if (!menuOpen)
      return;
    const ahead = readAhead.current;
    if (ahead) {
      readAhead.current = null;
      setData(ahead);
      return;
    }
    const next = read(data, view, f.dt);
    if (next === held)
      return;
    if (!held.ready || next.page !== held.page || next.generation !== held.generation)
      readAhead.current = next;
    else
      setData(next);
  });
  // (the same functions every render: a line whose row did not change is not drawn again)
  const ask = useMemo(() => (a: Asking) => setView((v) => ({ ...v, asking: a })), []);
  const open = useMemo(() => (id: string, label: string) =>
    setView((v) => ({ ...v, page: { id, label }, asking: null })), []);
  // (the menu's own question waiting (Restart Needed, Keep changes?): over everything, answered by index; Back is 0)
  if (!data.ready)   // (the declarations read, the page's rows not yet: one frame)
    return <Page><Body><Text style={st.muted}>{t("Loading…")}</Text></Body></Page>;
  // (the renderer's question waiting (Restart Needed, Keep changes?): over everything, answered by settingsHost.answer)
  const q = questionOf(data.status.question, data.status.previewSeconds, data.restartNames);
  if (q) {
    return (
      <Page>
        <Body>
          <Section title={t(q.title)}>
            <Text>{t(q.text.key, [...q.text.vars])}</Text>
            {q.hint ? <Text style={st.muted}>{t(q.hint)}</Text> : null}
            <Row>
              {/* (the restart's default is Restart Now, as the renderer's question was; the preview's is No) */}
              <Button focusKey="@no" autoFocus={!q.yesDefault} onPress={() => settle("@ask", host.answer(false))}>
                {t(q.no)}
              </Button>
              <Button focusKey="@yes" autoFocus={q.yesDefault} onPress={() => settle("@ask", host.answer(true))}>
                {t(q.yes)}
              </Button>
            </Row>
          </Section>
        </Body>
      </Page>
    );
  }
  if (view.asking) {
    const a = view.asking;
    const yes = () => {
      setView({ ...view, asking: null });
      switch (a.then.kind) {
        case "press": settle(a.key, host.press(a.key)); break;
        case "set": settle(a.key, host.set(a.key, a.then.value)); break;
        case "bind": settle(a.key, host.bind(a.key, a.then.slot, a.then.input, true)); break;
      }
    };
    return (
      <Page>
        <Body>
          <Section title={a.title}>
            <Text>{a.question}</Text>
            <Row>
              <Button focusKey="@yes" autoFocus={a.yesDefault} onPress={yes}>
                <Text style={a.yesDefault ? undefined : st.danger}>{a.yes}</Text>
              </Button>
              <Button focusKey="@no" autoFocus={!a.yesDefault} onPress={() => setView({ ...view, asking: null })}>
                {t("Cancel")}
              </Button>
            </Row>
          </Section>
        </Body>
      </Page>
    );
  }
  // (the page drawn is the one its rows are of: a tab or page switched to shows once they are read)
  const drawn = data.view;
  if (drawn.page) {
    const p = drawn.page;
    const title = data.decls.find((d) => d.kind === "page" && d.key === p.id)?.label ?? p.label;
    return (
      <Page>
        <Body>
          <Button focusKey="@back" autoFocus onPress={() => setView({ ...view, page: null, came: p.id })}>{`< ${p.label}`}</Button>
          <Section title={title}>
            {p.id === ABOUT ? <AboutPage /> : <PageRows data={data} page={p.id} ask={ask} open={open} />}
          </Section>
        </Body>
      </Page>
    );
  }
  const tabs = tabsOf(data.decls);
  const shown = Math.min(drawn.tab, Math.max(tabs.length - 1, 0));
  // (a panel each tab, only the shown one drawn; the Mods tab's the slot system/mods-tab fills)
  return (
    <Page>
      <Tabs titles={tabs.map((tab) => tab.label)} selected={shown} style={st.fill}
        onChange={(i) => setView({ tab: i, page: null, asking: null })}>
        {tabs.map((tab, i) => i !== shown ? <Box key={tab.key} /> : tab.key === MODS_TAB ? (
          <Scroll key={tab.key} style={st.fill}><Slot name={MODS_SLOT} /></Scroll>
        ) : (
          <Box key={tab.key} style={st.fill}>
            <Body>
              <PageRows data={data} page={tab.key} ask={ask} open={open} came={view.came ?? null} />
              {tab.key === "debug" ? (
                <Button focusKey={ABOUT} autoFocus={view.came === ABOUT} help={t("The third-party parts Longshot is built with, and their licences.")}
                  onPress={() => open(ABOUT, t("About"))}>
                  {`${t("About")} >`}
                </Button>
              ) : null}
            </Body>
          </Box>
        ))}
      </Tabs>
    </Page>
  );
}

const now = host.state();
if (!now.channel)
  log.info(`the menu waits for the renderer: ${now.why ?? ""}`);
mount(<Menu />, { surface: "settings" });
