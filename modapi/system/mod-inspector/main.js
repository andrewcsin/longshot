// The mod inspector: Longshot's built-in mod debugger and profiler (a system mod, docs/modding/system-mods.md). Its window
// (its key: F8 until the player binds another in its page of the Mods tab) has four tabs:
//   Overview  every mod in a table that sorts by any column: its state, its script's time (this frame, over a second, the
//             most), the budget it used, its faults and warnings, its heap; the mods together in a totals row. Choosing
//             a row opens its Mod tab.
//   Mod       one mod: its state and Restart, Turn off or on, Reload (dev mode); its last 120 frames as a graph with the
//             2, 5 and 8 ms budget lines and a frame to read (a slider: the controller's and keyboard's way to point);
//             its numbers; where the time of its last fault for time went, as bars; its native code's time; its log,
//             with a level filter.
//   Log       every mod's last lines together, by mod and level.
//   Frame     every running mod's last frames stacked, with the frame to read and each mod's share of it.
// The window remembers its tab, size, sort and filters (storage.global). Pause holds the numbers still. Its setting
// "overlay" shows a line in the screen's corner instead, always: "mods: 1.2 ms, 0 faults".
//
// Cheap when closed: nothing runs but its key's action. The numbers are the C counters the game keeps anyway, read through
// longshot/mods inspect() (one frozen snapshot a frame) four times a second while the window is open, twice a second for
// the corner line; logs() only for the tab that shows them. Plain JavaScript, no build step: the game runs this file.
import {
  Badge, Button, Canvas, Choice, Column, Divider, Grid, Hud, List, Progress, Row, Scroll, Section, Slider, Tab, Tabs, Text,
  Window, h, mount, useEffect, useMemo, useRef, useState,
} from "longshot/ui";
import { inspect, logs, reload, restart, self, setEnabled } from "longshot/mods";
import { action } from "longshot/input";
import { every } from "longshot/time";
import { global as store } from "longshot/storage";
import settings from "longshot/settings";

const WINDOW_EVERY = 0.25;   // seconds between the window's snapshots
const OVERLAY_EVERY = 0.5;   // and the corner line's
const FRAMES = 120;          // inspect()'s history: a mod's last frames
const STACKED = 6;           // the Frame tab's mods by name; the rest together as "others"
const LOG_LINES = 200;       // the Log tab's lines at most (the newest)
const CHOICES = 63;          // a Choice's options at most (64), less the Log tab's "All mods"
const OPTION = 40;           // characters of a mod's name in a Choice (an option is 128 bytes at most)

/** The window's sizes (virtual px of the 1920x1080 screen, scaled to the picture: the same share of a 4K screen) */
export const SIZES = [
  { name: "Compact", width: 920, height: 720 },
  { name: "Normal", width: 1120, height: 880 },
  { name: "Large", width: 1400, height: 1000 },
];
const PAD = 16;              // the window's padding: its content is the width less twice this
const TABS = ["Overview", "Mod", "Log", "Frame"];

const WARN = "#e0a040";      // between the warning and the callback budget
const PALETTE = ["#4fa3ff", "#ff7a59", "#5fd08a", "#c792ea", "#f2c94c", "#56d4dd", "#8a8f98"];   // the stacked mods, others last
const LEVELS = ["Everything", "Info and up", "Warnings and errors", "Errors"];
const LEVEL_RANK = { debug: 0, info: 1, warn: 2, error: 3 };
const levelColor = (l) => (l === "error" ? "danger" : l === "warn" ? WARN : l === "debug" ? "muted" : "ink");

const ms = (x) => (x < 10 ? x.toFixed(2) : x.toFixed(1)) + " ms";
const kb = (bytes) => (bytes >= 1 << 20 ? (bytes / (1 << 20)).toFixed(1) + " MB" : Math.round(bytes / 1024) + " KB");
const plural = (n, word) => `${n} ${word}${n === 1 ? "" : "s"}`;
const STATE_WORDS = {
  running: "running", starting: "starting", waiting: "waiting for permissions", stopped: "stopped by faults",
  failed: "did not start", off: "off", "not-loaded": "not loaded", cannot: "cannot start", files: "files only",
};
const stateColor = (m) => (m.state === "running" ? (m.faults ? "danger" : "accent") : m.state === "off" || m.state === "files"
  ? "muted" : "danger");
const timeColor = (x, budget) => (x > budget.callbackMs ? "danger" : x > budget.frameWarnMs ? WARN : "ink");
/** A mod's own time this frame: its script's, and a native mod's main-thread callbacks' and sites' */
const modMs = (m) => m.frameMs + (m.native ? m.native.frameMs + m.native.sitesMs : 0);

/** The corner line's words for a snapshot: "mods: 1.2 ms, 0 faults" ("mods: 1.2 ms, native 0.3 ms, 0 faults" with native code) */
export function summary(snap) {
  const native = snap.mods.some((m) => m.native) ? `, native ${ms(snap.nativeMs ?? 0)}` : "";
  return `mods: ${ms(snap.totalMs)}${native}, ${plural(snap.faults, "fault")}`;
}

/** A native mod's line: "native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)" */
export function nativeLine(n) {
  return `native code${n.on ? "" : " (off)"}: this frame ${ms(n.frameMs)}, over a second ${ms(n.averageMs)}, at most ${ms(n.maxMs)}`
    + `; sites ${ms(n.sitesMs)} (${plural(n.siteCalls, "call")})`;
}

// ---- the table's columns and their sort ----

/** The Overview's columns: its header, its width (0: the room left), the value it sorts by, and its first direction */
const COLUMNS = [
  { key: "name", title: "Mod", width: 0, value: (m) => m.name.toLowerCase(), desc: false },
  { key: "state", title: "State", width: 170, value: (m) => m.state, desc: false },
  { key: "frameMs", title: "Now", width: 90, value: modMs, desc: true },
  { key: "averageMs", title: "1 s", width: 90, value: (m) => m.averageMs, desc: true },
  { key: "maxMs", title: "Most", width: 90, value: (m) => m.maxMs, desc: true },
  { key: "budgetUsed", title: "Budget", width: 110, value: (m) => m.budgetUsed, desc: true },
  { key: "faults", title: "Faults", width: 110, value: (m) => m.faults * 1e6 + m.warnings, desc: true },
  { key: "heapBytes", title: "Heap", width: 100, value: (m) => m.heapBytes, desc: true },
];
const COLUMN = Object.fromEntries(COLUMNS.map((c) => [c.key, c]));

/** The mods in the table's order: by a column (desc: the most first), ties in load order; "order" is the load order */
export function sortMods(mods, key, desc) {
  const col = COLUMN[key];
  const rows = mods.map((m, i) => ({ m, i }));
  if (col)
    rows.sort((a, b) => {
      const x = col.value(a.m), y = col.value(b.m);
      const c = x < y ? -1 : x > y ? 1 : 0;
      return (desc ? -c : c) || a.i - b.i;
    });
  return rows.map((r) => r.m);
}

// ---- where the time of a slow moment went ----

/** host/modapi/runtime.c modrt_cost_say's line as numbers: { cpuMs, wallMs, apiMs, apiCalls, top: { name, ms, calls } | null,
 *  gcMs, gcRuns, ownMs, pageFaults (null: not counted) }, or null when it is no such line */
export function parseBreakdown(s) {
  if (!s)
    return null;
  const num = (re) => {
    const m = re.exec(s);
    return m ? Number(m[1]) : null;
  };
  const cpuMs = num(/([\d.]+) ms of CPU/);
  const wallMs = num(/([\d.]+) ms on the wall clock/);
  const api = /the API's calls ([\d.]+) ms \((\d+)(?:, the most (\S+) ([\d.]+) ms in (\d+))?\)/.exec(s);
  const gc = /the garbage collector ([\d.]+) ms \((\d+) runs?/.exec(s);
  const ownMs = num(/its own JavaScript ~([\d.]+) ms/);
  if (cpuMs === null || !api || !gc || ownMs === null)
    return null;
  const faults = /(\d+) major page faults/.exec(s);
  return {
    cpuMs, wallMs: wallMs ?? cpuMs, apiMs: Number(api[1]), apiCalls: Number(api[2]),
    top: api[3] ? { name: api[3], ms: Number(api[4]), calls: Number(api[5]) } : null,
    gcMs: Number(gc[1]), gcRuns: Number(gc[2]), ownMs, pageFaults: faults ? Number(faults[1]) : null,
  };
}

/** A breakdown's bars: [{ label, ms, color }], parts of its wall-clock time */
export function breakdownBars(b) {
  const out = [];
  if (b.top) {
    out.push({ label: `${b.top.name} (${plural(b.top.calls, "call")})`, ms: b.top.ms, color: "danger" });
    if (b.apiCalls > b.top.calls)
      out.push({ label: `the API's other calls (${b.apiCalls - b.top.calls})`, ms: Math.max(0, b.apiMs - b.top.ms), color: WARN });
  } else
    out.push({ label: `the API's calls (${b.apiCalls})`, ms: b.apiMs, color: WARN });
  out.push({ label: `the garbage collector (${plural(b.gcRuns, "run")})`, ms: b.gcMs, color: "#c792ea" });
  out.push({ label: "its own JavaScript", ms: b.ownMs, color: "accent" });
  return out;
}

// ---- the graphs: draw lists made from the snapshot's history, a command a frame and a mod at most ----

/** The graph's top: the most shown, at least past the warning, rounded up to a whole ms (a half below 2 ms) */
export function graphTop(most, budget) {
  const top = Math.max(most * 1.1, budget.frameWarnMs * 1.25);
  return top <= 2 ? Math.ceil(top * 2) / 2 : Math.ceil(top);
}

const LEFT = 52;             // px at the graphs' left, for the scale's labels
const TOP = 6;

/** The budget lines inside a graph of top `top`: [value, label, colour] */
function budgetLines(d, w, plotH, top, lines) {
  for (const [v, label, color] of lines) {
    if (v > top)
      continue;
    const y = TOP + plotH - (v / top) * plotH;
    d.line({ x1: LEFT, y1: y, x2: w, y2: y, color: color + "a0", lineWidth: 1 });
    d.text(`${label} ${v} ms`, { x: w - 4, y: y - 18, color, size: "small", align: "end" });
  }
}

function plot(d, w, plotH, top) {
  d.rect({ x: LEFT, y: TOP, w: w - LEFT, h: plotH, fill: "#00000059", radius: 4 });
  d.text(`${top} ms`, { x: LEFT - 6, y: TOP, color: "muted", size: "small", align: "end" });
  d.text("0", { x: LEFT - 6, y: TOP + plotH - 18, color: "muted", size: "small", align: "end" });
}

/**
 * One mod's last frames as bars, the newest at the right, coloured past the warning and past a callback's budget, with the
 * budget lines (the warning, a callback's, the frame's fault) and the frame `cursor` frames ago marked. history:
 * inspect()'s, oldest first. At most FRAMES + 12 commands.
 */
export function drawFrames(d, history, budget, cursor) {
  const w = d.width, plotH = d.height - TOP - 22;
  let most = 0;
  for (const v of history)
    most = Math.max(most, v);
  const top = graphTop(most, budget);
  plot(d, w, plotH, top);
  const slot = (w - LEFT) / FRAMES, bw = Math.max(1, slot - (slot > 3 ? 1 : 0));
  const n = Math.min(history.length, FRAMES);
  for (let k = 0; k < n; k++) {
    const v = history[history.length - n + k];
    if (!(v > 0))
      continue;
    const bh = Math.max(1, (Math.min(v, top) / top) * plotH);
    d.rect({ x: LEFT + (FRAMES - n + k) * slot, y: TOP + plotH - bh, w: bw, h: bh,
      fill: v > budget.callbackMs ? "danger" : v > budget.frameWarnMs ? WARN : "accent" });
  }
  budgetLines(d, w, plotH, top, [[budget.frameWarnMs, "warning", WARN], [budget.callbackMs, "callback", "#ff7a59"],
    [budget.frameFaultMs, "fault", "#ff4d4d"]]);
  if (n && cursor >= 0 && cursor < n) {
    const x = LEFT + (FRAMES - 1 - cursor) * slot + bw / 2;
    d.line({ x1: x, y1: TOP, x2: x, y2: TOP + plotH, color: "#ffffff", lineWidth: 1 });
    d.text(ms(history[history.length - 1 - cursor]), { x: Math.min(Math.max(x, LEFT + 40), w - 40), y: TOP + plotH + 2,
      color: "ink", size: "small", align: "center" });
  }
  if (!n)
    d.text("No frames yet", { x: LEFT + (w - LEFT) / 2, y: TOP + plotH / 2 - 10, color: "muted", size: "small", align: "center" });
}

/** The stacked graph's series: the STACKED mods of the most time over a second by name and the rest together as
 *  "others", each a history aligned to the newest frame: [{ id, name, color, history }] */
export function stackSeries(mods) {
  const by = mods.filter((m) => m.history.length).sort((a, b) => b.averageMs - a.averageMs);
  const named = by.slice(0, by.length > STACKED + 1 ? STACKED : STACKED + 1);
  const out = named.map((m, i) => ({ id: m.id, name: m.name, color: PALETTE[i], history: m.history }));
  const rest = by.slice(named.length);
  if (rest.length) {
    const sum = new Array(FRAMES).fill(0);
    for (const m of rest)
      for (let k = Math.max(0, m.history.length - FRAMES); k < m.history.length; k++)
        sum[FRAMES - m.history.length + k] += m.history[k];
    out.push({ id: "", name: plural(rest.length, "other mod"), color: PALETTE[PALETTE.length - 1], history: sum });
  }
  return out;
}

/** A series' value `ago` frames back (0: the newest), 0 before its first */
const valueAt = (s, ago) => (ago < s.history.length ? s.history[s.history.length - 1 - ago] : 0);

/** Every series stacked a frame, with the all-mods warning (budget.allWarnMs), a mod's fault and the cursor. At most
 *  FRAMES commands a series and a dozen more */
export function drawStacked(d, series, budget, cursor) {
  const w = d.width, plotH = d.height - TOP - 22;
  let most = 0;
  for (let ago = 0; ago < FRAMES; ago++) {
    let sum = 0;
    for (const s of series)
      sum += valueAt(s, ago);
    most = Math.max(most, sum);
  }
  const top = graphTop(most, budget);
  plot(d, w, plotH, top);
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
  budgetLines(d, w, plotH, top, [[budget.allWarnMs, "all mods' warning", WARN], [budget.frameFaultMs, "a mod's fault",
    "#ff4d4d"]]);
  if (cursor >= 0 && cursor < FRAMES) {
    const x = LEFT + (FRAMES - 1 - cursor) * slot + bw / 2;
    d.line({ x1: x, y1: TOP, x2: x, y2: TOP + plotH, color: "#ffffff", lineWidth: 1 });
  }
  if (!series.length)
    d.text("No frames yet", { x: LEFT + (w - LEFT) / 2, y: TOP + plotH / 2 - 10, color: "muted", size: "small", align: "center" });
}

// ---- the log ----

/** Every mod's last lines in one list, oldest first, the newest LOG_LINES: [{ mod, name, frame, level, text }].
 *  modId "": every mod's; minLevel: LEVEL_RANK's */
export function mergeLogs(snap, modId, minLevel) {
  const out = [];
  for (const m of snap.mods) {
    if (modId && m.id !== modId)
      continue;
    for (const l of logs(m.id))
      if (LEVEL_RANK[l.level] >= minLevel)
        out.push({ mod: m.id, name: m.name, frame: l.frame, level: l.level, text: l.text });
  }
  out.sort((a, b) => a.frame - b.frame);   // (stable: one mod's lines keep their order)
  return out.length > LOG_LINES ? out.slice(out.length - LOG_LINES) : out;
}

/** Each line's key, the same while it stays in the list (its mod, frame and place among that mod's lines of the frame), so a
 *  new line moves the others and renders only itself */
function keyed(lines) {
  const seen = new Map();
  return lines.map((l) => {
    const base = `${l.mod ?? ""}|${l.frame}`;
    const n = seen.get(base) ?? 0;
    seen.set(base, n + 1);
    return { ...l, key: `${base}|${n}` };
  });
}
const lineWords = (l) => `${l.level === "info" ? "" : l.level + ": "}${l.text}`;
// (the rows' renders: the same functions every time, so a row whose line did not change is not rendered again)
const renderLine = (l) => h(Text, { size: "small", color: levelColor(l.level) }, `${l.frame}  [${l.name}]  ${lineWords(l)}`);
const renderOwnLine = (l) => h(Text, { size: "small", color: levelColor(l.level) }, `${l.frame}  ${lineWords(l)}`);
const keyOfLine = (l) => l.key;

function LogLines({ lines, withMod, height }) {
  const items = useMemo(() => keyed(lines), [lines]);
  if (!items.length)
    return h(Text, { size: "small", color: "muted" }, "No log lines here yet");
  return h(List, { items, height, keyOf: keyOfLine, render: withMod ? renderLine : renderOwnLine });
}

// ---- what the window keeps: its tab, size, sort and filters (storage.global "view") ----

const VIEW = { tab: 0, size: 1, sort: "order", desc: false, mod: "", level: 0, logMod: "", logLevel: 0 };

/** The kept view, each field checked: what an earlier or later version kept falls back to the default */
export function loadView(v) {
  const out = { ...VIEW };
  if (!v || typeof v !== "object")
    return out;
  const int = (x, n) => Number.isInteger(x) && x >= 0 && x < n;
  if (int(v.tab, TABS.length)) out.tab = v.tab;
  if (int(v.size, SIZES.length)) out.size = v.size;
  if (v.sort === "order" || COLUMN[v.sort]) out.sort = v.sort;
  if (typeof v.desc === "boolean") out.desc = v.desc;
  if (typeof v.mod === "string") out.mod = v.mod;
  if (int(v.level, LEVELS.length)) out.level = v.level;
  if (typeof v.logMod === "string") out.logMod = v.logMod;
  if (int(v.logLevel, LEVELS.length)) out.logLevel = v.logLevel;
  return out;
}

function useView() {
  const [view, setView] = useState(() => loadView(store.get("view")));
  const first = useRef(true);
  useEffect(() => {
    if (first.current)
      first.current = false;
    else
      store.set("view", view);   // (to the disk about a second after the last change)
  }, [view]);
  return [view, (patch) => setView((v) => ({ ...v, ...patch }))];
}

/** A count that goes up every `seconds` while mounted and not paused: what the snapshot and the logs are read again by */
function useTick(seconds, paused) {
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

// ---- Overview ----

function HeaderCell({ col, view, set }) {
  const on = view.sort === col.key;
  const label = col.title + (on ? (view.desc ? " (most)" : " (least)") : "");
  // (a press sorts by it, the next turns the order round, the next is the load order again)
  return h(Button, { width: col.width || undefined, grow: col.width ? undefined : true, height: 44, padding: [4, 8],
    help: `Sort by ${col.title === "1 s" ? "the time over a second" : col.title.toLowerCase()}; again turns the order round`,
    onPress: () => set(!on ? { sort: col.key, desc: col.desc } : view.desc === col.desc ? { desc: !col.desc }
      : { sort: "order", desc: false }) },
  h(Text, { size: "small", weight: on ? "bold" : "regular" }, label));
}

function ModRow({ mod, budget, selected }) {
  const own = modMs(mod);
  return h(Row, { gap: 8, align: "center", height: 40 },
    h(Text, { grow: true, size: "small", wrap: false, weight: selected || mod.system ? "bold" : "regular",
      color: selected ? "accent" : "ink" }, mod.name),
    h(Row, { width: COLUMN.state.width }, h(Badge, { color: stateColor(mod) }, STATE_WORDS[mod.state] ?? mod.state)),
    h(Text, { width: COLUMN.frameMs.width, size: "small", color: timeColor(own, budget) },
      mod.state === "running" || mod.native ? ms(own) : "-"),
    h(Text, { width: COLUMN.averageMs.width, size: "small", color: timeColor(mod.averageMs, budget) },
      mod.state === "running" ? ms(mod.averageMs) : "-"),
    h(Text, { width: COLUMN.maxMs.width, size: "small", color: mod.maxMs > budget.frameFaultMs ? "danger" : "muted" },
      mod.maxMs ? ms(mod.maxMs) : "-"),
    h(Progress, { width: COLUMN.budgetUsed.width, value: Math.min(1, mod.budgetUsed),
      color: mod.budgetUsed * budget.frameFaultMs > budget.frameWarnMs ? "danger" : "accent" }),
    h(Text, { width: COLUMN.faults.width, size: "small", color: mod.faults ? "danger" : mod.warnings ? WARN : "muted" },
      `${mod.faults} / ${mod.warnings}`),
    h(Text, { width: COLUMN.heapBytes.width, size: "small", color: "muted" }, mod.heapBytes ? kb(mod.heapBytes) : "-"));
}

function Overview({ snap, view, set, height }) {
  const rows = useMemo(() => sortMods(snap.mods, view.sort, view.desc), [snap, view.sort, view.desc]);
  const at = Math.max(0, rows.findIndex((m) => m.id === view.mod));
  let faults = 0, warnings = 0, heap = 0, most = 0;
  for (const m of snap.mods)
    faults += m.faults, warnings += m.warnings, heap += m.heapBytes, most = Math.max(most, m.maxMs);
  const budget = snap.budget, all = snap.totalMs + (snap.nativeMs ?? 0);
  return h(Column, { gap: 6, grow: true },
    h(Row, { gap: 8, align: "center" }, COLUMNS.map((c) => h(HeaderCell, { key: c.key, col: c, view, set }))),
    rows.length ? h(List, { items: rows, keyOf: (m) => m.id, selected: at, height,
      help: "Choose a mod to see it in the Mod tab",
      onChange: (_i, m) => set({ mod: m.id }), onPress: (m) => set({ mod: m.id, tab: 1 }),
      render: (m) => h(ModRow, { mod: m, budget, selected: m.id === view.mod }) })
      : h(Text, { color: "muted" }, "No mods."),
    h(Divider, null),
    h(Row, { gap: 8, align: "center" },
      h(Text, { grow: true, size: "small", weight: "bold" }, `All ${plural(snap.mods.length, "mod")}, ${snap.running} running`),
      h(Text, { width: COLUMN.state.width, size: "small", color: "muted" }, snap.nativeMs ? `native ${ms(snap.nativeMs)}` : ""),
      h(Text, { width: COLUMN.frameMs.width, size: "small", weight: "bold", color: all > budget.allWarnMs ? "danger" : "ink" },
        ms(all)),
      h(Text, { width: COLUMN.averageMs.width, size: "small", weight: "bold" }, ms(snap.averageMs)),
      h(Text, { width: COLUMN.maxMs.width, size: "small", color: "muted" }, most ? ms(most) : "-"),
      h(Progress, { width: COLUMN.budgetUsed.width, value: Math.min(1, snap.totalMs / budget.allWarnMs),
        color: snap.totalMs > budget.allWarnMs ? "danger" : "accent" }),
      h(Text, { width: COLUMN.faults.width, size: "small", color: faults ? "danger" : "muted" }, `${faults} / ${warnings}`),
      h(Text, { width: COLUMN.heapBytes.width, size: "small", color: "muted" }, kb(heap))),
    h(Text, { size: "small", color: "muted" }, `Each mod's script's CPU time (a native mod's with its native code's); faults / `
      + `frames over ${budget.frameWarnMs} ms. The totals' bar: the mods' time of the ${budget.allWarnMs} ms all of them may take.`));
}

// ---- Mod ----

/** The buttons a mod's state allows: Restart, Turn off or on (never the inspector's own, nor a required mod off), Reload */
function actionsOf(mod) {
  const on = mod.state !== "off";
  const out = [];
  if (mod.canRestart)
    out.push(h(Button, { key: "restart", help: "Starts it again", onPress: () => restart(mod.id) }, "Restart"));
  if (mod.id !== self && !(on && mod.required))
    out.push(h(Button, { key: "switch", help: "Its switch in the Mods tab", onPress: () => setEnabled(mod.id, !on) },
      on ? "Turn off" : "Turn on"));
  if (mod.canReload)
    out.push(h(Button, { key: "reload", help: "Loads its files again (dev mode)", onPress: () => reload(mod.id) }, "Reload"));
  return out;
}

function Stat({ label, value, color }) {
  return h(Column, { gap: 0 }, h(Text, { size: "small", color: "muted" }, label),
    h(Text, { size: "small", color: color ?? "ink" }, value));
}

function Breakdown({ text, width }) {
  const b = parseBreakdown(text);
  if (!b)
    return h(Text, { size: "small", color: "muted" }, text);
  const total = Math.max(b.wallMs, 0.001), barW = Math.max(120, width - 360 - 100 - 16);
  return h(Column, { gap: 4 },
    h(Text, { size: "small" }, `${ms(b.cpuMs)} of CPU, ${ms(b.wallMs)} on the wall clock; `
      + (b.pageFaults === null ? "major page faults not counted here" : plural(b.pageFaults, "major page fault"))),
    breakdownBars(b).map((bar, i) => h(Row, { key: i, gap: 8, align: "center" },
      h(Text, { width: 360, size: "small", wrap: false }, bar.label),
      h(Progress, { width: barW, value: Math.min(1, bar.ms / total), color: bar.color }),
      h(Text, { width: 100, size: "small", color: "muted" }, ms(bar.ms)))));
}

function ModPicker({ snap, mod, set }) {
  const mods = snap.mods.slice(0, CHOICES + 1);
  const i = mods.findIndex((m) => m.id === mod.id);
  return h(Choice, { label: "Mod", width: 460, options: mods.map((m) => m.name.slice(0, OPTION)), value: Math.max(0, i),
    help: "The mod this tab shows", onChange: (k) => set({ mod: mods[k].id }) });
}

function Detail({ snap, mod, view, set, tick, width }) {
  const budget = snap.budget;
  const [cursor, setCursor] = useState(0);
  const n = mod.history.length;
  const ago = Math.min(cursor, Math.max(0, n - 1));
  let slowest = 0;
  for (let k = 1; k < n; k++)
    if (mod.history[n - 1 - k] > mod.history[n - 1 - slowest])
      slowest = k;
  const lines = useMemo(() => logs(mod.id).filter((l) => LEVEL_RANK[l.level] >= view.level), [tick, mod.id, view.level]);
  const actions = actionsOf(mod);
  return h(Column, { gap: 10 },
    h(Row, { gap: 10, align: "center" },
      h(Column, { gap: 0, grow: true },
        h(Text, { weight: "bold", size: "large" }, `${mod.name} ${mod.version}`),
        h(Text, { size: "small", color: "muted" }, mod.id + (mod.system ? " (built in)" : ""))),
      h(Badge, { color: stateColor(mod) }, STATE_WORDS[mod.state] ?? mod.state),
      h(ModPicker, { snap, mod, set })),
    mod.why ? h(Text, { size: "small", color: mod.state === "running" ? "muted" : "danger" }, mod.why) : null,
    actions.length ? h(Row, { gap: 8 }, actions) : null,
    h(Section, { title: "Its last frames", gap: 6 },
      h(Canvas, { width, height: 200, onDraw: (d) => drawFrames(d, mod.history, budget, ago) }),
      n ? h(Row, { gap: 8, align: "center" },
        h(Slider, { label: "Frames ago", grow: true, min: 0, max: Math.max(1, n - 1), step: 1, value: ago,
          help: "The frame the graph marks: 0 is the newest", onChange: (v) => setCursor(Math.round(v)) }),
        h(Button, { onPress: () => setCursor(slowest), help: "Marks the slowest of these frames" }, "Slowest"),
        h(Button, { onPress: () => setCursor(0), help: "Marks the newest frame" }, "Newest")) : null,
      n ? h(Text, { size: "small" }, `${ago ? plural(ago, "frame") + " ago" : "The newest frame"}: `
        + `${ms(mod.history[n - 1 - ago])}; the slowest of the last ${n}: ${ms(mod.history[n - 1 - slowest])}`
        + (slowest ? `, ${plural(slowest, "frame")} ago` : ", the newest")) : null),
    h(Grid, { columns: 4, gap: 8 },
      h(Stat, { label: "This frame", value: ms(mod.frameMs), color: timeColor(mod.frameMs, budget) }),
      h(Stat, { label: "Over a second", value: ms(mod.averageMs), color: timeColor(mod.averageMs, budget) }),
      h(Stat, { label: "The most", value: ms(mod.maxMs), color: mod.maxMs > budget.frameFaultMs ? "danger" : "ink" }),
      h(Stat, { label: "Budget used", value: `${Math.round(mod.budgetUsed * 100)}% of ${budget.frameFaultMs} ms` }),
      h(Stat, { label: "Heap", value: `${kb(mod.heapBytes)} of ${kb(mod.heapLimit)}` }),
      h(Stat, { label: "Collector", value: `${ms(mod.gcMs)}, ${plural(mod.gcRuns, "run")}` }),
      h(Stat, { label: "Subscriptions", value: String(mod.subscriptions) }),
      h(Stat, { label: "UI", value: `${mod.ui.nodes} nodes, ${mod.ui.ops} ops` }),
      h(Stat, { label: "Faults", value: String(mod.faults), color: mod.faults ? "danger" : "ink" }),
      h(Stat, { label: `Frames over ${budget.frameWarnMs} ms`, value: String(mod.warnings), color: mod.warnings ? WARN : "ink" }),
      h(Stat, { label: "Claims", value: mod.claims.length ? mod.claims.join(", ") : "none" }),
      h(Stat, { label: "Its switch", value: mod.live ? "takes effect at once" : "at the next start" })),
    mod.native ? h(Section, { title: "Native code", gap: 4 },
      h(Text, { size: "small", color: mod.native.frameMs > budget.frameWarnMs ? "danger" : "ink" }, nativeLine(mod.native)),
      h(Text, { size: "small", color: "muted" }, `${ms(mod.native.totalMs)} since it started. Native code is never stopped `
        + "for its time: this is what it took.")) : null,
    mod.lastFault ? h(Text, { size: "small", color: "danger" }, "Last fault: " + mod.lastFault) : null,
    mod.lastBreakdown ? h(Section, { title: "Where the time of its last fault for time went", gap: 4 },
      h(Breakdown, { text: mod.lastBreakdown, width })) : null,
    h(Section, { title: "Its log", gap: 6 },
      h(Choice, { label: "Show", width: 520, options: LEVELS, value: view.level, onChange: (i) => set({ level: i }) }),
      h(LogLines, { lines, withMod: false, height: 300 })));
}

// ---- Log ----

function AllLogs({ snap, view, set, tick, height }) {
  const mods = snap.mods.slice(0, CHOICES);
  const k = mods.findIndex((m) => m.id === view.logMod);
  const modId = k < 0 ? "" : view.logMod;
  const lines = useMemo(() => mergeLogs(snap, modId, view.logLevel), [tick, modId, view.logLevel]);
  return h(Column, { gap: 8, grow: true },
    h(Row, { gap: 12 },
      h(Choice, { label: "Mod", grow: true, options: ["All mods", ...mods.map((m) => m.name.slice(0, OPTION))], value: k + 1,
        onChange: (i) => set({ logMod: i ? mods[i - 1].id : "" }) }),
      h(Choice, { label: "Show", grow: true, options: LEVELS, value: view.logLevel, onChange: (i) => set({ logLevel: i }) })),
    h(Text, { size: "small", color: "muted" }, `${plural(lines.length, "line")}, the newest last (each mod keeps its last 50)`),
    h(LogLines, { lines, withMod: !modId, height }));
}

// ---- Frame ----

function Stacked({ snap, width, height }) {
  const series = useMemo(() => stackSeries(snap.mods), [snap]);
  const [cursor, setCursor] = useState(0);
  let sum = 0;
  for (const s of series)
    sum += valueAt(s, cursor);
  return h(Column, { gap: 8 },
    h(Canvas, { width, height, onDraw: (d) => drawStacked(d, series, snap.budget, cursor) }),
    h(Row, { gap: 8, align: "center" },
      h(Slider, { label: "Frames ago", grow: true, min: 0, max: FRAMES - 1, step: 1, value: cursor,
        help: "The frame whose mods are listed: 0 is the newest", onChange: (v) => setCursor(Math.round(v)) }),
      h(Button, { onPress: () => setCursor(0), help: "The newest frame" }, "Newest")),
    h(Text, { size: "small", weight: "bold" }, `${cursor ? plural(cursor, "frame") + " ago" : "The newest frame"}: `
      + `the mods' scripts ${ms(sum)} together`),
    series.length ? h(Grid, { columns: 2, gap: 6 }, series.map((s) => h(Row, { key: s.id || "others", gap: 8, align: "center" },
      h(Divider, { width: 14, height: 14, color: s.color }),
      h(Text, { size: "small", grow: true, wrap: false }, s.name),
      h(Text, { size: "small", color: "muted" }, ms(valueAt(s, cursor)))))) : null);
}

// ---- the window ----

function Inspector({ onClose }) {
  const [view, set] = useView();
  const [paused, setPaused] = useState(false);
  const tick = useTick(WINDOW_EVERY, paused);
  const snap = useMemo(() => inspect(), [tick]);
  const size = SIZES[view.size];
  const width = size.width - 2 * PAD;
  const body = size.height - 230;   // (the room under the header and the tab strip, for a list or a graph)
  const mod = snap.mods.find((m) => m.id === view.mod) ?? snap.mods[0];
  let content;
  if (view.tab === 0)
    content = h(Overview, { snap, view, set, height: body - 150 });
  else if (view.tab === 1)
    content = mod ? h(Scroll, { grow: true }, h(Detail, { key: mod.id, snap, mod, view, set, tick, width: width - 24 }))
      : h(Text, { color: "muted" }, "No mods.");
  else if (view.tab === 2)
    content = h(AllLogs, { snap, view, set, tick, height: body - 120 });
  else
    content = h(Scroll, { grow: true }, h(Stacked, { snap, width: width - 24, height: Math.min(360, body - 200) }));
  return h(Window, { id: "inspector", title: "Mods", width: size.width, height: size.height, padding: PAD, onClose },
    h(Column, { gap: 10, grow: true },
      h(Row, { gap: 10, align: "center" },
        h(Text, { grow: true, color: snap.faults ? "danger" : "muted" }, `${summary(snap)}, ${snap.running} running; over a `
          + `second ${ms(snap.averageMs)}${paused ? " (paused)" : ""}`),
        h(Button, { help: "Holds the numbers still, or reads them again four times a second", onPress: () => setPaused(!paused) },
          paused ? "Resume" : "Pause"),
        h(Choice, { label: "Size", width: 300, options: SIZES.map((s) => s.name), value: view.size,
          onChange: (i) => set({ size: i }) })),
      // (only the tab shown has its content: the others cost nothing)
      h(Tabs, { grow: true, selected: view.tab, onChange: (i) => set({ tab: i }) },
        TABS.map((title, i) => h(Tab, { key: title, title, grow: true, gap: 8 }, i === view.tab ? content : null)))));
}

function Corner() {
  const tick = useTick(OVERLAY_EVERY, false);
  const snap = useMemo(() => inspect(), [tick]);
  return h(Hud, { region: "top-right", margin: 12 },
    h(Text, { size: "small", outline: true, color: snap.faults ? "danger" : "muted" }, summary(snap)));
}

// The window: mounted when it opens (without the focus, as link-hud's: the player clicks it to use it), unmounted when it
// closes, so nothing of it runs while it is closed
let win = null;
export function toggleWindow() {
  if (win) {
    win.unmount();
    win = null;
    return;
  }
  win = mount(h(Inspector, { onClose: () => { if (win) win.unmount(); win = null; } }), { open: true });   // (no focus: the game keeps the input, so its key closes it too; a click gives it the input)
}
action("open").pressed.on(toggleWindow);

// The corner line: while its setting is on
let corner = null;
function showCorner(on) {
  if (on && !corner)
    corner = mount(h(Corner, null));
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
