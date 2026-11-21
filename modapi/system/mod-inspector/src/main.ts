// The mod inspector: Longshot's built-in mod debugger and profiler (a system mod, docs/modding/system-mods.md). Its key (F8
// until the player binds another in its page of the Mods tab) opens it over the whole screen (a fullscreen window), with
// the focus: the game gets no input while it is open, the arrows or the D-pad move between its controls, Esc or B closes
// it. It is a tool the player opened on purpose to read, so it takes the input as it opens; its own key does not reach it
// then (a mod's actions only fire while the game has the input), so Esc closes it, as any window with the focus.
//
// Its top is a strip of cards: the mods' scripts' time this frame and over a second, the mods running, their faults and
// their heap (and their native code's time, with a native mod), coloured past their budgets, and Pause, which holds the
// numbers still. Under it, three tabs:
//   Mods   every mod in a table that sorts by any column (its state, its time this frame, over a second and the most, the
//          budget it used, its faults and warnings, its heap) with a totals row, and beside it the mod chosen in the
//          table: Restart, Turn off or on, Reload (dev mode); its last 120 frames as a graph with the 2, 5 and 8 ms budget
//          lines, the frame under the mouse read out, and a frame to mark (a slider: the controller's and keyboard's way
//          to point); its numbers; its native code's time; where the time of its last slow frame went, as bars
//          (inspect()'s lastSlow); its log, with a level filter.
//   Log    every mod's last lines together, by mod and level.
//   Frame  every running mod's last frames stacked, with the frame to read and each mod's share of it.
// Everything is sized from the window's body as the game lays it out (onLayout: an ultrawide screen is wider than 1920).
// It remembers its tab, sort, the mod chosen and the filters (storage.global). Its setting "overlay" shows a line in the
// screen's corner instead, always: "mods: 1.2 ms, 0 faults".
//
// Cheap when closed: nothing runs but its key's action. The numbers are the C counters the game keeps anyway, read through
// longshot/mods inspect() (one frozen snapshot a frame) four times a second while the window is open, twice a second for
// the corner line; logs() only for what shows them. Nothing runs a frame but at those reads (and the mouse over a graph).
// TypeScript, compiled by the game as it loads it (the game build installs src/ as it is, with no Node).
import {
  Badge, Button, Canvas, Choice, Column, Divider, Grid, Hud, List, Progress, Row, Scroll, Slider, Tab, Tabs, Text,
  Window, h, mount, useEffect, useMemo, useRef, useState,
} from "longshot/ui";
import type { Color, Draw, Mounted, PointerEvent, Size, UiNode } from "longshot/ui";
import { inspect, logs, reload, restart, self, setEnabled } from "longshot/mods";
import type { InspectedMod, ModLogLine, ModsSnapshot, SlowFrame } from "longshot/mods";
import { action } from "longshot/input";
import { every } from "longshot/time";
import { global as store } from "longshot/storage";
import settings from "longshot/settings";
import type { Value } from "longshot";

type Budget = ModsSnapshot["budget"];
type Level = ModLogLine["level"];

const WINDOW_EVERY = 0.25;   // seconds between the window's snapshots
const OVERLAY_EVERY = 0.5;   // and the corner line's
const FRAMES = 120;          // inspect()'s history: a mod's last frames
const STACKED = 6;           // the Frame tab's mods by name; the rest together as "others"
const LOG_LINES = 200;       // the Log tab's lines at most (the newest)
const CHOICES = 63;          // a Choice's options at most (64), less the Log tab's "All mods"
const OPTION = 40;           // characters of a mod's name in a Choice (an option is 128 bytes at most)
const PAGES = ["Mods", "Log", "Frame"];

// ---- the layout: virtual px, from the body's size (Window onLayout) ----

/** The body of a fullscreen window on a 16:9 screen (1920 x 1080 less the 54 px title bar): its size until the game says */
export const BODY: Size = { width: 1920, height: 1080 - 54 };
const PAD = 20;              // the window's padding
const GAP = 14;              // between the cards and the tabs
const CARD_H = 124;          // the cards' strip
const STRIP = 52 + 10;       // a Tabs' strip of titles and its gap (gpu/vk/modui_layout.h kTabStrip)
const SLACK = 12;            // (room left at the bottom: the content always shorter than the body, so the size the game
                             // says is the body's, never one the content pushed out)
const LEGEND_W = 460;        // the Frame tab's legend

export interface Metrics {
  w: number;                 // the content's width (the body less the padding)
  h: number;                 // its height
  tabs: number;              // the Tabs' height
  page: number;              // a tab's content's height
  table: number;             // the Mods tab's table pane's width
  detail: number;            // the width of what the mod pane shows (inside its frame and its scroll bar)
  graph: number;             // the frame graph's height
  log: number;               // the mod pane's log's height
}

/** Every size the window lays out, from its body's: the table takes about half the width (1000 at least), the mod beside it
 *  the rest; the graph and the log share the height */
export function metrics(body: Size): Metrics {
  const w = Math.max(1200, Math.round(body.width) - 2 * PAD), h = Math.max(700, Math.round(body.height) - 2 * PAD) - SLACK;
  const tabs = h - CARD_H - GAP, page = tabs - STRIP;
  const table = Math.max(1000, Math.round(w * 0.52));
  const detail = w - table - 16 - 24 - 20;   // (the gap, the pane's padding, its scroll bar)
  const clamp = (x: number, lo: number, hi: number): number => Math.round(Math.max(lo, Math.min(hi, x)));
  return { w, h, tabs, page, table, detail, graph: clamp(page * 0.36, 220, 420), log: clamp(page * 0.45, 240, 520) };
}

// ---- the words and colours ----

const WARN = "#e0a040";      // between the warning and the callback budget
const GOOD = "#5fd08a";
const PALETTE = ["#4fa3ff", "#ff7a59", "#5fd08a", "#c792ea", "#f2c94c", "#56d4dd", "#8a8f98"];   // the stacked mods, others last
const LEVELS = ["Everything", "Info and up", "Warnings and errors", "Errors"];
const LEVEL_RANK: Record<Level, number> = { debug: 0, info: 1, warn: 2, error: 3 };
const levelColor = (l: Level): Color => (l === "error" ? "danger" : l === "warn" ? WARN : l === "debug" ? "muted" : "ink");

const ms = (x: number): string => (x < 10 ? x.toFixed(2) : x.toFixed(1)) + " ms";
const kb = (bytes: number): string => (bytes >= 1 << 20 ? (bytes / (1 << 20)).toFixed(1) + " MB" : Math.round(bytes / 1024) + " KB");
const plural = (n: number, word: string): string => `${n} ${word}${n === 1 ? "" : "s"}`;
const STATE_WORDS: Record<string, string> = {
  running: "running", starting: "starting", waiting: "waiting for permissions", stopped: "stopped by faults",
  failed: "did not start", off: "off", "not-loaded": "not loaded", cannot: "cannot start", files: "files only",
};
const stateColor = (m: InspectedMod): Color => (m.state === "running" ? (m.faults ? "danger" : "accent")
  : m.state === "off" || m.state === "files" ? "muted" : "danger");
const timeColor = (x: number, budget: Budget): Color => (x > budget.callbackMs ? "danger" : x > budget.frameWarnMs ? WARN : "ink");
/** A mod's own time this frame: its script's, and a native mod's main-thread callbacks' and sites' */
const modMs = (m: InspectedMod): number => m.frameMs + (m.native ? m.native.frameMs + m.native.sitesMs : 0);
const broken = (m: InspectedMod): boolean => m.state === "stopped" || m.state === "failed" || m.state === "cannot";

/** The corner line's words for a snapshot: "mods: 1.2 ms, 0 faults" ("mods: 1.2 ms, native 0.3 ms, 0 faults" with native code) */
export function summary(snap: ModsSnapshot): string {
  const native = snap.mods.some((m) => m.native) ? `, native ${ms(snap.nativeMs ?? 0)}` : "";
  return `mods: ${ms(snap.totalMs)}${native}, ${plural(snap.faults, "fault")}`;
}

/** A native mod's line: "native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)" */
export function nativeLine(n: NonNullable<InspectedMod["native"]>): string {
  return `native code${n.on ? "" : " (off)"}: this frame ${ms(n.frameMs)}, over a second ${ms(n.averageMs)}, at most ${ms(n.maxMs)}`
    + `; sites ${ms(n.sitesMs)} (${plural(n.siteCalls, "call")})`;
}

// ---- the table's columns and their sort ----

interface ColumnDef {
  key: string;
  title: string;
  width: number;             // (0: the room left)
  value: (m: InspectedMod) => number | string;
  desc: boolean;             // (its first direction: the most first)
}
const COLUMNS: ColumnDef[] = [
  { key: "name", title: "Mod", width: 0, value: (m) => m.name.toLowerCase(), desc: false },
  { key: "state", title: "State", width: 160, value: (m) => m.state, desc: false },
  { key: "frameMs", title: "Now", width: 84, value: modMs, desc: true },
  { key: "averageMs", title: "1 s", width: 84, value: (m) => m.averageMs, desc: true },
  { key: "maxMs", title: "Most", width: 84, value: (m) => m.maxMs, desc: true },
  { key: "budgetUsed", title: "Budget", width: 100, value: (m) => m.budgetUsed, desc: true },
  { key: "faults", title: "Faults", width: 96, value: (m) => m.faults * 1e6 + m.warnings, desc: true },
  { key: "heapBytes", title: "Heap", width: 96, value: (m) => m.heapBytes, desc: true },
];
const COLUMN: Record<string, ColumnDef> = Object.fromEntries(COLUMNS.map((c) => [c.key, c]));
const col = (key: string): ColumnDef => COLUMN[key] as ColumnDef;

/** The mods in the table's order: by a column (desc: the most first), ties in load order; "order" is the load order */
/** Each mod by its id as the player reads it: its name (its manifest's, the id when it names none), followed by its id,
 *  "Twins (owner/name)", where another mod has the same name, so the two can be told apart */
export function shownNames(mods: readonly InspectedMod[]): Map<string, string> {
  const count = new Map<string, number>();
  for (const m of mods)
    count.set(m.name, (count.get(m.name) ?? 0) + 1);
  return new Map(mods.map((m) => [m.id, (count.get(m.name) ?? 0) > 1 && m.name !== m.id ? `${m.name} (${m.id})` : m.name]));
}

export function sortMods(mods: readonly InspectedMod[], key: string, desc: boolean): InspectedMod[] {
  const c = COLUMN[key];
  const rows = mods.map((m, i) => ({ m, i }));
  if (c)
    rows.sort((a, b) => {
      const x = c.value(a.m), y = c.value(b.m);
      const d = x < y ? -1 : x > y ? 1 : 0;
      return (desc ? -d : d) || a.i - b.i;
    });
  return rows.map((r) => r.m);
}

// ---- where the time of a slow frame went (inspect()'s lastSlow) ----

export interface Bar {
  label: string;
  ms: number;
  color: Color;
}

/** A slow frame's bars, parts of its wall-clock time: each of the API's costliest calls by name, the rest of the API's,
 *  the collector, its own JavaScript */
export function slowBars(s: SlowFrame): Bar[] {
  const out: Bar[] = [];
  let named = 0, counted = 0;
  for (const c of s.calls) {
    out.push({ label: `${c.name} (${plural(c.count, "call")})`, ms: c.ms, color: out.length ? WARN : "danger" });
    named += c.ms, counted += c.count;
  }
  if (s.apiCalls > counted && s.apiMs - named > 0.005)
    out.push({ label: `the API's other calls (${s.apiCalls - counted})`, ms: s.apiMs - named, color: WARN });
  out.push({ label: `the garbage collector (${plural(s.gcRuns, "run")})`, ms: s.gcMs, color: "#c792ea" });
  out.push({ label: "its own JavaScript", ms: s.ownMs, color: "accent" });
  return out;
}

// ---- the graphs: draw lists made from the snapshot's history, a command a frame and a mod at most ----

/** The graph's top: the most shown, at least past the warning, rounded up to a whole ms (a half below 2 ms) */
export function graphTop(most: number, budget: Budget): number {
  const top = Math.max(most * 1.1, budget.frameWarnMs * 1.25);
  return top <= 2 ? Math.ceil(top * 2) / 2 : Math.ceil(top);
}

const LEFT = 64;             // px at the graphs' left, for the scale's labels
const TOP = 8;
const UNDER = 26;            // px under the plot, for the marked frame's value
const width = (d: Draw): number => d.width ?? 0;
const height = (d: Draw): number => d.height ?? 0;

/** The frame (frames ago: 0 the newest) at x of a graph `w` wide, or -1 off its bars */
export function frameAt(x: number, w: number): number {
  const slot = (w - LEFT) / FRAMES;
  if (x < LEFT || x >= w || slot <= 0)
    return -1;
  return FRAMES - 1 - Math.min(FRAMES - 1, Math.floor((x - LEFT) / slot));
}

/** The budget lines inside a graph of top `top`: [value, label, colour] */
function budgetLines(d: Draw, plotH: number, top: number, lines: [number, string, string][]): void {
  const w = width(d);
  for (const [v, label, color] of lines) {
    if (v > top)
      continue;
    const y = TOP + plotH - (v / top) * plotH;
    d.line({ x1: LEFT, y1: y, x2: w, y2: y, color: `#${color.slice(1)}c0`, lineWidth: 1.5 });
    d.text(`${label} ${v} ms`, { x: w - 6, y: y - 22, color: `#${color.slice(1)}`, size: "small", align: "end" });
  }
}

/** The plot's ground, its scale (the top and 0) and a faint line at its middle */
function plot(d: Draw, plotH: number, top: number): void {
  const w = width(d);
  d.rect({ x: LEFT, y: TOP, w: w - LEFT, h: plotH, fill: "#0000006b", radius: 6 });
  d.line({ x1: LEFT, y1: TOP + plotH / 2, x2: w, y2: TOP + plotH / 2, color: "#ffffff1a", lineWidth: 1 });
  d.text(`${top} ms`, { x: LEFT - 8, y: TOP, color: "muted", size: "small", align: "end" });
  d.text(`${top / 2}`, { x: LEFT - 8, y: TOP + plotH / 2 - 11, color: "muted", size: "small", align: "end" });
  d.text("0", { x: LEFT - 8, y: TOP + plotH - 22, color: "muted", size: "small", align: "end" });
}

/** A vertical mark at the frame `ago` frames back, with a value under it */
function mark(d: Draw, plotH: number, ago: number, label: string | null, color: `#${string}`): void {
  const w = width(d), slot = (w - LEFT) / FRAMES;
  const x = LEFT + (FRAMES - 1 - ago) * slot + Math.max(1, slot - 1) / 2;
  d.line({ x1: x, y1: TOP, x2: x, y2: TOP + plotH, color, lineWidth: 1.5 });
  if (label !== null)
    d.text(label, { x: Math.min(Math.max(x, LEFT + 80), w - 80), y: TOP + plotH + 2, color, size: "small", align: "center" });
}

/**
 * One mod's last frames as bars, the newest at the right, coloured past the warning and past a callback's budget, with the
 * budget lines (the warning, a callback's, the frame's fault), the frame `cursor` frames ago marked and the one under the
 * mouse (`hover`, -1 none) read out. history: inspect()'s, oldest first. At most FRAMES + 18 commands.
 */
export function drawFrames(d: Draw, history: readonly number[], budget: Budget, cursor: number, hover = -1): void {
  const w = width(d), plotH = height(d) - TOP - UNDER;
  let most = 0;
  for (const v of history)
    most = Math.max(most, v);
  const top = graphTop(most, budget);
  plot(d, plotH, top);
  const slot = (w - LEFT) / FRAMES, bw = Math.max(1, slot - (slot > 3 ? 1 : 0));
  const n = Math.min(history.length, FRAMES);
  for (let k = 0; k < n; k++) {
    const v = history[history.length - n + k] ?? 0;
    if (!(v > 0))
      continue;
    const bh = Math.max(1, (Math.min(v, top) / top) * plotH);
    d.rect({ x: LEFT + (FRAMES - n + k) * slot, y: TOP + plotH - bh, w: bw, h: bh,
      fill: v > budget.callbackMs ? "danger" : v > budget.frameWarnMs ? WARN : "accent" });
  }
  budgetLines(d, plotH, top, [[budget.frameWarnMs, "warning", WARN], [budget.callbackMs, "callback", "#ff7a59"],
    [budget.frameFaultMs, "fault", "#ff4d4d"]]);
  const valueAgo = (ago: number): number => history[history.length - 1 - ago] ?? 0;
  if (n && cursor >= 0 && cursor < n)
    mark(d, plotH, cursor, hover >= 0 && hover < n ? null : ms(valueAgo(cursor)), "#ffffff");
  if (n && hover >= 0 && hover < n)
    mark(d, plotH, hover, `${hover ? plural(hover, "frame") + " ago" : "newest"}: ${ms(valueAgo(hover))}`, "#f2c94c");
  if (!n)
    d.text("No frames yet", { x: LEFT + (w - LEFT) / 2, y: TOP + plotH / 2 - 12, color: "muted", align: "center" });
}

export interface Series {
  id: string;
  name: string;
  color: `#${string}`;
  history: readonly number[];
}

/** The stacked graph's series: the STACKED mods of the most time over a second by name and the rest together as
 *  "others", each a history aligned to the newest frame */
export function stackSeries(mods: readonly InspectedMod[]): Series[] {
  const by = mods.filter((m) => m.history.length).sort((a, b) => b.averageMs - a.averageMs);
  const named = by.slice(0, by.length > STACKED + 1 ? STACKED : STACKED + 1);
  const shown = shownNames(mods);
  const out: Series[] = named.map((m, i) => ({ id: m.id, name: shown.get(m.id) ?? m.name, color: PALETTE[i] as `#${string}`,
    history: m.history }));
  const rest = by.slice(named.length);
  if (rest.length) {
    const sum = new Array<number>(FRAMES).fill(0);
    for (const m of rest)
      for (let k = Math.max(0, m.history.length - FRAMES); k < m.history.length; k++) {
        const at = FRAMES - m.history.length + k;
        sum[at] = (sum[at] ?? 0) + (m.history[k] ?? 0);
      }
    out.push({ id: "", name: plural(rest.length, "other mod"), color: PALETTE[PALETTE.length - 1] as `#${string}`, history: sum });
  }
  return out;
}

/** A series' value `ago` frames back (0: the newest), 0 before its first */
const valueAt = (s: Series, ago: number): number => (ago < s.history.length ? s.history[s.history.length - 1 - ago] ?? 0 : 0);

/** Every series stacked a frame, with the all-mods warning (budget.allWarnMs), a mod's fault, the cursor and the frame under
 *  the mouse. At most FRAMES commands a series and 16 more */
export function drawStacked(d: Draw, series: readonly Series[], budget: Budget, cursor: number, hover = -1): void {
  const w = width(d), plotH = height(d) - TOP - UNDER;
  let most = 0;
  for (let ago = 0; ago < FRAMES; ago++) {
    let sum = 0;
    for (const s of series)
      sum += valueAt(s, ago);
    most = Math.max(most, sum);
  }
  const top = graphTop(most, budget);
  plot(d, plotH, top);
  const slot = (w - LEFT) / FRAMES, bw = Math.max(1, slot - (slot > 3 ? 1 : 0));
  for (let ago = 0; ago < FRAMES; ago++) {
    const x = LEFT + (FRAMES - 1 - ago) * slot;
    let y = TOP + plotH;
    for (const s of series) {
      const v = valueAt(s, ago);
      if (!(v > 0))
        continue;
      const bh = Math.max(1, (v / top) * plotH);
      d.rect({ x, y: y - bh, w: bw, h: bh, fill: s.color });
      y -= bh;
    }
  }
  budgetLines(d, plotH, top, [[budget.allWarnMs, "all mods' warning", WARN], [budget.frameFaultMs, "a mod's fault", "#ff4d4d"]]);
  if (cursor >= 0 && cursor < FRAMES)
    mark(d, plotH, cursor, null, "#ffffff");
  if (hover >= 0 && hover < FRAMES) {
    let sum = 0;
    for (const s of series)
      sum += valueAt(s, hover);
    mark(d, plotH, hover, `${hover ? plural(hover, "frame") + " ago" : "newest"}: ${ms(sum)}`, "#f2c94c");
  }
  if (!series.length)
    d.text("No frames yet", { x: LEFT + (w - LEFT) / 2, y: TOP + plotH / 2 - 12, color: "muted", align: "center" });
}

/** The frame under the mouse on a graph `w` wide: [it (-1 none), onPointer]; a press marks it (onPick) */
function useHover(w: number, onPick: (ago: number) => void): [number, (e: PointerEvent) => void] {
  const [hover, setHover] = useState(-1);
  const pick = useRef(onPick);
  pick.current = onPick;
  const onPointer = (e: PointerEvent): void => {
    const ago = e.kind === "leave" ? -1 : frameAt(e.x, w);
    setHover(ago);
    if (e.kind === "down" && ago >= 0)
      pick.current(ago);
  };
  return [hover, onPointer];
}

// ---- the log ----

export interface LogRow {
  mod: string;
  name: string;
  frame: number;
  level: Level;
  text: string;
  key?: string;
}

/** Every mod's last lines in one list, oldest first, the newest LOG_LINES. modId "": every mod's; minLevel: LEVEL_RANK's */
export function mergeLogs(snap: ModsSnapshot, modId: string, minLevel: number): LogRow[] {
  const out: LogRow[] = [];
  const shown = shownNames(snap.mods);
  for (const m of snap.mods) {
    if (modId && m.id !== modId)
      continue;
    for (const l of logs(m.id))
      if (LEVEL_RANK[l.level] >= minLevel)
        out.push({ mod: m.id, name: shown.get(m.id) ?? m.name, frame: l.frame, level: l.level, text: l.text });
  }
  out.sort((a, b) => a.frame - b.frame);   // (stable: one mod's lines keep their order)
  return out.length > LOG_LINES ? out.slice(out.length - LOG_LINES) : out;
}

/** Each line's key, the same while it stays in the list (its mod, frame and place among that mod's lines of the frame), so a
 *  new line moves the others and renders only itself */
function keyed(lines: readonly LogRow[]): LogRow[] {
  const seen = new Map<string, number>();
  return lines.map((l) => {
    const base = `${l.mod}|${l.frame}`;
    const n = seen.get(base) ?? 0;
    seen.set(base, n + 1);
    return { ...l, key: `${base}|${n}` };
  });
}
const lineWords = (l: LogRow): string => `${l.level === "info" ? "" : l.level + ": "}${l.text}`;
// (the rows' renders: the same functions every time, so a row whose line did not change is not rendered again)
const renderLine = (l: LogRow): UiNode => h(Text, { size: "small", color: levelColor(l.level) },
  `${l.frame}  [${l.name}]  ${lineWords(l)}`);
const renderOwnLine = (l: LogRow): UiNode => h(Text, { size: "small", color: levelColor(l.level) }, `${l.frame}  ${lineWords(l)}`);
const keyOfLine = (l: LogRow): string => l.key ?? "";

function LogLines({ lines, withMod, height: hgt }: { lines: readonly LogRow[]; withMod: boolean; height: number }): UiNode {
  const items = useMemo(() => keyed(lines), [lines]);
  if (!items.length)
    return h(Text, { size: "small", color: "muted" }, "No log lines here yet");
  return h(List<LogRow>, { items, height: hgt, keyOf: keyOfLine, render: withMod ? renderLine : renderOwnLine });
}

// ---- what the window keeps: its tab, sort, the mod chosen and the filters (storage.global "view") ----

export interface View {
  page: number;              // (0 Mods, 1 Log, 2 Frame)
  sort: string;
  desc: boolean;
  mod: string;
  level: number;
  logMod: string;
  logLevel: number;
}
const VIEW: View = { page: 0, sort: "order", desc: false, mod: "", level: 0, logMod: "", logLevel: 0 };

/** The kept view, each field checked: what an earlier or later version kept falls back to the default (0.3.0's tab of four,
 *  size, place and size choice are not read: it is fullscreen now, with three tabs) */
export function loadView(v: Value | null): View {
  const out: View = { ...VIEW };
  if (!v || typeof v !== "object" || Array.isArray(v))
    return out;
  const o = v as { readonly [key: string]: Value };
  const int = (x: Value | undefined, n: number): x is number => typeof x === "number" && Number.isInteger(x) && x >= 0 && x < n;
  if (int(o.page, PAGES.length)) out.page = o.page;
  if (typeof o.sort === "string" && (o.sort === "order" || COLUMN[o.sort])) out.sort = o.sort;
  if (typeof o.desc === "boolean") out.desc = o.desc;
  if (typeof o.mod === "string") out.mod = o.mod;
  if (int(o.level, LEVELS.length)) out.level = o.level;
  if (typeof o.logMod === "string") out.logMod = o.logMod;
  if (int(o.logLevel, LEVELS.length)) out.logLevel = o.logLevel;
  return out;
}

type SetView = (patch: Partial<View>) => void;

function useView(): [View, SetView] {
  const [view, setView] = useState<View>(() => loadView(store.get("view")));
  const first = useRef(true);
  useEffect(() => {
    if (first.current)
      first.current = false;
    else
      store.set("view", { ...view });   // (to the disk about a second after the last change)
  }, [view]);
  return [view, (patch) => setView((v) => ({ ...v, ...patch }))];
}

/** A count that goes up every `seconds` while mounted and not paused: what the snapshot and the logs are read again by */
function useTick(seconds: number, paused: boolean): number {
  const [tick, setTick] = useState(0);
  const pausedRef = useRef(paused);
  pausedRef.current = paused;
  useEffect(() => {
    const sub = every(seconds, () => {
      if (!pausedRef.current)
        setTick((t) => t + 1);
    });
    return () => sub.off();
  }, []);
  return tick;
}

// ---- the cards at the top ----

function Card({ label, value, color, sub }: { label: string; value: string; color?: Color; sub: string }): UiNode {
  return h(Column, { grow: true, height: CARD_H, outline: true, padding: [10, 16], gap: 2 },
    h(Text, { size: "small", color: "muted", wrap: false }, label),
    h(Text, { size: "large", weight: "bold", color: color ?? "ink", wrap: false }, value),
    h(Text, { size: "small", color: "muted", wrap: false }, sub));
}

function Cards({ snap, paused, setPaused }: { snap: ModsSnapshot; paused: boolean; setPaused: (p: boolean) => void }): UiNode {
  const budget = snap.budget, all = snap.totalMs + (snap.nativeMs ?? 0);
  let faults = 0, warnings = 0, heap = 0, most = 0, stopped = 0;
  for (const m of snap.mods) {
    faults += m.faults, warnings += m.warnings, heap += m.heapBytes, most = Math.max(most, m.maxMs);
    if (broken(m))
      stopped++;
  }
  const native = snap.mods.some((m) => m.native);
  return h(Row, { gap: 12, height: CARD_H },
    h(Card, { label: "Scripts this frame", value: ms(all),
      color: all > budget.allWarnMs ? "danger" : all > budget.allWarnMs / 2 ? WARN : GOOD,
      sub: `of ${budget.allWarnMs} ms for all mods` }),
    h(Card, { label: "Over a second", value: ms(snap.averageMs), color: timeColor(snap.averageMs, budget),
      sub: `a mod's most ${ms(most)}` }),
    native ? h(Card, { label: "Native this frame", value: ms(snap.nativeMs ?? 0), color: timeColor(snap.nativeMs ?? 0, budget),
      sub: "not stopped for time" }) : null,
    h(Card, { label: "Mods running", value: `${snap.running} of ${snap.mods.length}`, color: stopped ? "danger" : "ink",
      sub: stopped ? `${stopped} stopped or failed` : "none stopped" }),
    h(Card, { label: "Faults", value: String(faults), color: faults ? "danger" : GOOD,
      sub: `${plural(warnings, "frame")} over ${budget.frameWarnMs} ms` }),
    h(Card, { label: "Heap", value: kb(heap), sub: "scripts together" }),
    h(Column, { width: 240, height: CARD_H, gap: 6, justify: "center" },
      h(Button, { help: "Holds the numbers still, or reads them again four times a second", onPress: () => setPaused(!paused) },
        paused ? "Resume" : "Pause"),
      h(Text, { size: "small", color: paused ? WARN : "muted", wrap: false }, paused ? "(paused)" : "Esc or B closes")));
}

// ---- Mods: the table ----

function HeaderCell({ c, view, set }: { c: ColumnDef; view: View; set: SetView }): UiNode {
  const on = view.sort === c.key;
  const label = c.title + (on ? (view.desc ? " (most)" : " (least)") : "");
  // (a press sorts by it, the next turns the order round, the next is the load order again)
  return h(Button, { width: c.width || undefined, grow: c.width ? undefined : true, height: 44, padding: [4, 8],
    help: `Sort by ${c.title === "1 s" ? "the time over a second" : c.title.toLowerCase()}; again turns the order round`,
    onPress: () => set(!on ? { sort: c.key, desc: c.desc } : view.desc === c.desc ? { desc: !c.desc }
      : { sort: "order", desc: false }) },
  h(Text, { size: "small", weight: on ? "bold" : "regular" }, label));
}

function ModRow({ mod, name, budget, selected }:
  { mod: InspectedMod; name: string; budget: Budget; selected: boolean }): UiNode {
  const own = modMs(mod);
  return h(Row, { gap: 8, align: "center", height: 40 },
    h(Text, { grow: true, size: "small", wrap: false, weight: selected || mod.system ? "bold" : "regular",
      color: selected ? "accent" : "ink" }, name),
    h(Row, { width: col("state").width }, h(Badge, { color: stateColor(mod) }, STATE_WORDS[mod.state] ?? mod.state)),
    h(Text, { width: col("frameMs").width, size: "small", color: timeColor(own, budget) },
      mod.state === "running" || mod.native ? ms(own) : "-"),
    h(Text, { width: col("averageMs").width, size: "small", color: timeColor(mod.averageMs, budget) },
      mod.state === "running" ? ms(mod.averageMs) : "-"),
    h(Text, { width: col("maxMs").width, size: "small", color: mod.maxMs > budget.frameFaultMs ? "danger" : "muted" },
      mod.maxMs ? ms(mod.maxMs) : "-"),
    h(Progress, { width: col("budgetUsed").width, value: Math.min(1, mod.budgetUsed),
      color: mod.budgetUsed * budget.frameFaultMs > budget.frameWarnMs ? "danger" : "accent" }),
    h(Text, { width: col("faults").width, size: "small", color: mod.faults ? "danger" : mod.warnings ? WARN : "muted" },
      `${mod.faults} / ${mod.warnings}`),
    h(Text, { width: col("heapBytes").width, size: "small", color: "muted" }, mod.heapBytes ? kb(mod.heapBytes) : "-"));
}

function Table({ snap, view, set, chosen, size }:
  { snap: ModsSnapshot; view: View; set: SetView; chosen: string; size: Metrics }): UiNode {
  const rows = useMemo(() => sortMods(snap.mods, view.sort, view.desc), [snap, view.sort, view.desc]);
  const shown = useMemo(() => shownNames(snap.mods), [snap]);
  const at = Math.max(0, rows.findIndex((m) => m.id === chosen));
  let faults = 0, warnings = 0, heap = 0, most = 0;
  for (const m of snap.mods)
    faults += m.faults, warnings += m.warnings, heap += m.heapBytes, most = Math.max(most, m.maxMs);
  const budget = snap.budget, all = snap.totalMs + (snap.nativeMs ?? 0);
  // (the pane's height: its padding, the header row, the divider, the totals and the note around the list)
  const list = size.page - 24 - 44 - 14 - 40 - 28 - 4 * 6 - 4;
  return h(Column, { width: size.table, height: size.page, outline: true, padding: 12, gap: 6 },
    h(Row, { gap: 8, align: "center", height: 44 }, COLUMNS.map((c) => h(HeaderCell, { key: c.key, c, view, set }))),
    rows.length ? h(List<InspectedMod>, { items: rows, keyOf: (m) => m.id, selected: at, height: list, focusKey: "mods",
      help: "The mod shown beside the table",
      onChange: (_i, m) => set({ mod: m.id }), onPress: (m) => set({ mod: m.id }),
      render: (m) => h(ModRow, { mod: m, name: shown.get(m.id) ?? m.name, budget, selected: m.id === chosen }) })
      : h(Text, { color: "muted", height: list }, "No mods."),
    h(Divider, {}),
    h(Row, { gap: 8, align: "center", height: 40 },
      h(Text, { grow: true, size: "small", weight: "bold", wrap: false }, `All ${plural(snap.mods.length, "mod")}`),
      h(Text, { width: col("state").width, size: "small", color: "muted" }, snap.nativeMs ? `native ${ms(snap.nativeMs)}` : ""),
      h(Text, { width: col("frameMs").width, size: "small", weight: "bold", color: all > budget.allWarnMs ? "danger" : "ink" },
        ms(all)),
      h(Text, { width: col("averageMs").width, size: "small", weight: "bold" }, ms(snap.averageMs)),
      h(Text, { width: col("maxMs").width, size: "small", color: "muted" }, most ? ms(most) : "-"),
      h(Progress, { width: col("budgetUsed").width, value: Math.min(1, snap.totalMs / budget.allWarnMs),
        color: snap.totalMs > budget.allWarnMs ? "danger" : "accent" }),
      h(Text, { width: col("faults").width, size: "small", color: faults ? "danger" : "muted" }, `${faults} / ${warnings}`),
      h(Text, { width: col("heapBytes").width, size: "small", color: "muted" }, kb(heap))),
    h(Text, { size: "small", color: "muted", wrap: false, height: 28 },
      `Faults / frames over ${budget.frameWarnMs} ms. The totals' bar: of the ${budget.allWarnMs} ms all mods may take.`));
}

// ---- Mods: the mod chosen ----

/** The buttons a mod's state allows: Restart, Turn off or on (never the inspector's own, nor a required mod off), Reload */
function actionsOf(mod: InspectedMod): UiNode[] {
  const on = mod.state !== "off";
  const out: UiNode[] = [];
  if (mod.canRestart)
    out.push(h(Button, { key: "restart", help: "Starts it again", onPress: () => void restart(mod.id) }, "Restart"));
  if (mod.id !== self && !(on && mod.required))
    out.push(h(Button, { key: "switch", help: "Its switch in the Mods tab", onPress: () => void setEnabled(mod.id, !on) },
      on ? "Turn off" : "Turn on"));
  if (mod.canReload)
    out.push(h(Button, { key: "reload", help: "Loads its files again (dev mode)", onPress: () => void reload(mod.id) }, "Reload"));
  return out;
}

/** A heading in the mod pane: the accent, not a Section's large title */
const Heading = ({ text }: { text: string }): UiNode => h(Text, { weight: "bold", color: "accent", wrap: false }, text);

/** A number in a cell of its own: its label, its value, and a bar or a line under it */
function Tile({ label, value, color, bar, sub }:
  { label: string; value: string; color?: Color; bar?: [number, Color]; sub?: string }): UiNode {
  return h(Column, { outline: true, padding: [8, 12], gap: 4 },
    h(Text, { size: "small", color: "muted", wrap: false }, label),
    h(Text, { weight: "bold", color: color ?? "ink" }, value),
    bar ? h(Progress, { value: Math.min(1, Math.max(0, bar[0])), color: bar[1] }) : null,
    sub ? h(Text, { size: "small", color: "muted", wrap: false }, sub) : null);
}

function Breakdown({ slow, width: w }: { slow: SlowFrame; width: number }): UiNode {
  const total = Math.max(slow.wallMs, 0.001), labelW = Math.min(420, Math.round(w * 0.42)), barW = Math.max(120, w - labelW - 100 - 16);
  return h(Column, { gap: 6 },
    h(Text, { size: "small" }, `${ms(slow.cpuMs)} of CPU, ${ms(slow.wallMs)} on the wall clock; `
      + (slow.pageFaults === null ? "major page faults not counted here" : plural(slow.pageFaults, "major page fault"))),
    slowBars(slow).map((bar, i) => h(Row, { key: i, gap: 8, align: "center" },
      h(Text, { width: labelW, size: "small", wrap: false }, bar.label),
      h(Progress, { width: barW, value: Math.min(1, bar.ms / total), color: bar.color }),
      h(Text, { width: 100, size: "small", color: "muted" }, ms(bar.ms)))));
}

/** The graph of a mod's last frames, its marked frame and the one under the mouse: a component of its own, so a hover
 *  renders it alone */
function FrameGraph({ mod, budget, width: w, height: gh }: { mod: InspectedMod; budget: Budget; width: number; height: number }): UiNode {
  const [cursor, setCursor] = useState(0);
  const [hover, onPointer] = useHover(w, setCursor);
  const n = mod.history.length;
  const ago = Math.min(cursor, Math.max(0, n - 1));
  let slowest = 0;
  for (let k = 1; k < n; k++)
    if ((mod.history[n - 1 - k] ?? 0) > (mod.history[n - 1 - slowest] ?? 0))
      slowest = k;
  const at = (k: number): number => mod.history[n - 1 - k] ?? 0;
  return h(Column, { gap: 8 },
    h(Heading, { text: "Its last frames" }),
    h(Canvas, { width: w, height: gh, onPointer, onDraw: (d) => drawFrames(d, mod.history, budget, ago, hover) }),
    n ? h(Row, { gap: 8, align: "center" },
      h(Slider, { label: "Frames ago", grow: true, min: 0, max: Math.max(1, n - 1), step: 1, value: ago,
        help: "The frame the graph marks: 0 is the newest (a click on the graph marks one too)",
        onChange: (v) => setCursor(Math.round(v)) }),
      h(Button, { onPress: () => setCursor(slowest), help: "Marks the slowest of these frames" }, "Slowest"),
      h(Button, { onPress: () => setCursor(0), help: "Marks the newest frame" }, "Newest")) : null,
    n ? h(Text, { size: "small" }, `${ago ? plural(ago, "frame") + " ago" : "The newest frame"}: ${ms(at(ago))}; the slowest `
      + `of the last ${n}: ${ms(at(slowest))}` + (slowest ? `, ${plural(slowest, "frame")} ago` : ", the newest")) : null);
}

function Detail({ mod, budget, view, set, tick, size }:
  { mod: InspectedMod; budget: Budget; view: View; set: SetView; tick: number; size: Metrics }): UiNode {
  const lines = useMemo(() => logs(mod.id).filter((l) => LEVEL_RANK[l.level] >= view.level)
    .map((l): LogRow => ({ mod: mod.id, name: mod.name, frame: l.frame, level: l.level, text: l.text })),
  [tick, mod.id, view.level]);
  const actions = actionsOf(mod);
  const slow = mod.lastSlow;
  const w = size.detail;
  return h(Column, { gap: 16, width: w },
    h(Row, { gap: 12, align: "center" },
      h(Column, { gap: 2, grow: true },
        h(Text, { weight: "bold", size: "large", wrap: false }, `${mod.name} ${mod.version}`),
        h(Text, { size: "small", color: "muted", wrap: false }, mod.id + (mod.system ? " (built in)" : ""))),
      h(Badge, { color: stateColor(mod) }, STATE_WORDS[mod.state] ?? mod.state),
      actions),
    mod.why ? h(Text, { size: "small", color: mod.state === "running" ? "muted" : "danger" }, mod.why) : null,
    mod.lastFault ? h(Text, { size: "small", color: "danger" }, "Last fault: " + mod.lastFault) : null,
    h(Grid, { columns: 4, gap: 10 },
      h(Tile, { label: "This frame", value: ms(mod.frameMs), color: timeColor(mod.frameMs, budget) }),
      h(Tile, { label: "Over a second", value: ms(mod.averageMs), color: timeColor(mod.averageMs, budget) }),
      h(Tile, { label: "The most", value: ms(mod.maxMs), color: mod.maxMs > budget.frameFaultMs ? "danger" : "ink" }),
      h(Tile, { label: "Budget used", value: `${Math.round(mod.budgetUsed * 100)}% of ${budget.frameFaultMs} ms`,
        bar: [mod.budgetUsed, mod.budgetUsed * budget.frameFaultMs > budget.frameWarnMs ? "danger" : "accent"] }),
      h(Tile, { label: "Heap", value: kb(mod.heapBytes), sub: `of ${kb(mod.heapLimit)}`,
        bar: [mod.heapLimit ? mod.heapBytes / mod.heapLimit : 0, mod.heapBytes > mod.heapLimit * 0.8 ? "danger" : "accent"] }),
      h(Tile, { label: "Collector", value: ms(mod.gcMs), sub: plural(mod.gcRuns, "run") }),
      h(Tile, { label: "Faults", value: String(mod.faults), color: mod.faults ? "danger" : "ink" }),
      h(Tile, { label: `Frames over ${budget.frameWarnMs} ms`, value: String(mod.warnings), color: mod.warnings ? WARN : "ink" })),
    h(FrameGraph, { mod, budget, width: w, height: size.graph }),
    h(Grid, { columns: 4, gap: 10 },
      h(Tile, { label: "Subscriptions", value: String(mod.subscriptions) }),
      h(Tile, { label: "UI", value: plural(mod.ui.nodes, "node"), sub: plural(mod.ui.ops, "op") }),
      h(Tile, { label: "Claims", value: mod.claims.length ? mod.claims.join(", ") : "none" }),
      h(Tile, { label: "Its switch", value: mod.live ? "takes effect at once" : "at the next start" })),
    mod.native ? h(Column, { gap: 6 },
      h(Heading, { text: "Native code" }),
      h(Text, { size: "small", color: mod.native.frameMs > budget.frameWarnMs ? "danger" : "ink" }, nativeLine(mod.native)),
      h(Text, { size: "small", color: "muted" }, `${ms(mod.native.totalMs)} since it started. Native code is never stopped `
        + "for its time: this is what it took.")) : null,
    slow ? h(Column, { gap: 6 },
      h(Heading, { text: `Its last slow frame (frame ${slow.frame}, ${slow.faulted ? "a fault for time" : "over the warning"})` }),
      h(Breakdown, { slow, width: w })) : null,
    h(Column, { gap: 8 },
      h(Row, { gap: 12, align: "center" },
        h(Heading, { text: "Its log" }),
        h(Choice, { label: "Show", grow: true, options: LEVELS, value: view.level, onChange: (i) => set({ level: i }) })),
      h(LogLines, { lines, withMod: false, height: size.log })));
}

function ModsPage({ snap, view, set, tick, size }:
  { snap: ModsSnapshot; view: View; set: SetView; tick: number; size: Metrics }): UiNode {
  // (the mod kept, else the first that is not the inspector itself)
  const mod = snap.mods.find((m) => m.id === view.mod) ?? snap.mods.find((m) => m.id !== self) ?? snap.mods[0];
  return h(Row, { gap: 16, height: size.page },
    h(Table, { snap, view, set, chosen: mod?.id ?? "", size }),
    h(Scroll, { grow: true, height: size.page, outline: true, padding: 12 },
      mod ? h(Detail, { key: mod.id, mod, budget: snap.budget, view, set, tick, size })
        : h(Text, { color: "muted" }, "No mods.")));
}

// ---- Log ----

function LogPage({ snap, view, set, tick, size }:
  { snap: ModsSnapshot; view: View; set: SetView; tick: number; size: Metrics }): UiNode {
  const mods = snap.mods.slice(0, CHOICES);
  const shown = useMemo(() => shownNames(snap.mods), [snap]);
  const k = mods.findIndex((m) => m.id === view.logMod);
  const modId = k < 0 ? "" : view.logMod;
  const lines = useMemo(() => mergeLogs(snap, modId, view.logLevel), [tick, modId, view.logLevel]);
  return h(Column, { gap: 8, height: size.page },
    h(Row, { gap: 12 },
      h(Choice, { label: "Mod", grow: true, options: ["All mods", ...mods.map((m) => (shown.get(m.id) ?? m.name).slice(0, OPTION))], value: k + 1,
        onChange: (i) => set({ logMod: i ? mods[i - 1]?.id ?? "" : "" }) }),
      h(Choice, { label: "Show", grow: true, options: LEVELS, value: view.logLevel, onChange: (i) => set({ logLevel: i }) })),
    h(Text, { size: "small", color: "muted", wrap: false }, `${plural(lines.length, "line")}, the newest last (each mod keeps `
      + "its last 50)"),
    h(Column, { outline: true, padding: 12 },
      h(LogLines, { lines, withMod: !modId, height: size.page - 60 - 28 - 2 * 8 - 24 - 6 })));
}

// ---- Frame ----

function FramePage({ snap, size }: { snap: ModsSnapshot; size: Metrics }): UiNode {
  const series = useMemo(() => stackSeries(snap.mods), [snap]);
  const [cursor, setCursor] = useState(0);
  const graphW = size.w - LEGEND_W - 16;
  const [hover, onPointer] = useHover(graphW, setCursor);
  let sum = 0;
  for (const s of series)
    sum += valueAt(s, cursor);
  const budget = snap.budget;
  return h(Row, { gap: 16, height: size.page },
    h(Column, { gap: 8, width: graphW },
      h(Canvas, { width: graphW, height: size.page - 60 - 8 - 4, onPointer,
        onDraw: (d) => drawStacked(d, series, budget, cursor, hover) }),
      h(Row, { gap: 8, align: "center" },
        h(Slider, { label: "Frames ago", grow: true, min: 0, max: FRAMES - 1, step: 1, value: cursor,
          help: "The frame whose mods are listed: 0 is the newest (a click on the graph marks one too)",
          onChange: (v) => setCursor(Math.round(v)) }),
        h(Button, { onPress: () => setCursor(0), help: "The newest frame" }, "Newest"))),
    h(Column, { width: LEGEND_W, height: size.page, outline: true, padding: 16, gap: 10 },
      h(Text, { color: "muted" }, cursor ? `${plural(cursor, "frame")} ago` : "The newest frame"),
      h(Text, { size: "title", weight: "bold", color: sum > budget.allWarnMs ? "danger" : sum > budget.frameWarnMs ? WARN : "ink" },
        ms(sum)),
      h(Text, { size: "small", color: "muted" }, "the mods' scripts together"),
      h(Divider, {}),
      series.length ? series.map((s) => h(Row, { key: s.id || "others", gap: 10, align: "center", height: 32 },
        h(Divider, { width: 16, height: 16, color: s.color }),
        h(Text, { size: "small", grow: true, wrap: false }, s.name),
        h(Text, { size: "small", color: "muted" }, ms(valueAt(s, cursor)))))
        : h(Text, { size: "small", color: "muted" }, "No mod has run a frame yet."),
      h(Divider, {}),
      h(Text, { size: "small", color: "muted" }, `The ${STACKED} mods of the most time over a second by name, the rest `
        + `together; the lines: the ${budget.allWarnMs} ms all mods may take, and a mod's ${budget.frameFaultMs} ms fault.`)));
}

// ---- the window ----

function Inspector({ onClose }: { onClose: () => void }): UiNode {
  const [view, set] = useView();
  const [paused, setPaused] = useState(false);
  const [body, setBody] = useState<Size>(BODY);
  const tick = useTick(WINDOW_EVERY, paused);
  const snap = useMemo(() => inspect(), [tick]);
  const size = useMemo(() => metrics(body), [body.width, body.height]);
  let content: UiNode;
  if (view.page === 0)
    content = h(ModsPage, { snap, view, set, tick, size });
  else if (view.page === 1)
    content = h(LogPage, { snap, view, set, tick, size });
  else
    content = h(FramePage, { snap, size });
  return h(Window, { id: "inspector", title: "Mod inspector", fullscreen: true, padding: PAD, onClose,
    // (the body's size, as the game laid it out: the screen's less the title bar)
    onLayout: (s) => { if (s.width !== body.width || s.height !== body.height) setBody({ width: s.width, height: s.height }); } },
  h(Column, { gap: GAP, height: size.h },
    h(Cards, { snap, paused, setPaused }),
    // (only the tab shown has its content: the others cost nothing)
    h(Tabs, { height: size.tabs, gap: 10, selected: view.page, onChange: (i) => set({ page: i }) },
      PAGES.map((title, i) => h(Tab, { key: title, title, gap: 8 }, i === view.page ? content : null)))));
}

function Corner(): UiNode {
  const tick = useTick(OVERLAY_EVERY, false);
  const snap = useMemo(() => inspect(), [tick]);
  return h(Hud, { region: "top-right", margin: 12 },
    h(Text, { size: "small", outline: true, color: snap.faults ? "danger" : "muted" }, summary(snap)));
}

// The window: mounted when it opens, with the focus (the player opened it to read it: the game gets no input until it
// closes, and Esc or B closes it, as its key cannot then), unmounted when it closes, so nothing of it runs while it is closed
let win: Mounted | null = null;
export function toggleWindow(): void {
  if (win) {
    win.unmount();
    win = null;
    return;
  }
  win = mount(h(Inspector, { onClose: () => { if (win) win.unmount(); win = null; } }), { open: true, focus: true });
}
action("open").pressed.on(toggleWindow);

// The corner line: while its setting is on
let corner: Mounted | null = null;
function showCorner(on: boolean): void {
  if (on && !corner)
    corner = mount(h(Corner, {}));
  else if (!on && corner) {
    corner.unmount();
    corner = null;
  }
}
showCorner(settings.get("overlay") === true);
settings.changed.on((e) => {
  if (e.id === "overlay")
    showCorner(settings.get("overlay") === true);
});
