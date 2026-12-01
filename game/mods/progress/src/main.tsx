// The Progress window: what the save being played has done and what is left, area by area, read from the game's own
// flags while the window is open. Its key (F2, or Plus and B on a controller; the player's own in the Controls) opens
// and closes it; Esc, B or its close box closes it. The rules are view.ts's; the catalogue is data/catalogue.tsv, the
// one the launcher's Progress page reads through the modtool ops (game/crates/progress).
//
// Nothing runs while the window is closed: it is mounted when it opens and unmounted when it closes. Open, the game is
// read every READ_EVERY seconds, in two calls (flags.getMany, flags.placements), and the list is worked out again only
// when a value changed.

import { Box, Choice, List, Text, Window, mount, styles, useEffect, useMemo, useState } from "longshot/ui";
import type { Mounted, UiNode } from "longshot/ui";
import { Row as Across } from "longshot/ui/kit";
import { flags, frame, state } from "longshot/game";
import { lang, t } from "longshot/i18n";
import { action } from "longshot/input";
import { every } from "longshot/time";
import files from "longshot/files";
import { SHOWS, areaOf, catalogueSteps, cell, counts, current, rows, stateOf, text } from "./view";
import type { Catalogue, Row, Show, State, Values } from "./view";

const TITLE = "Progress";
/** Seconds between two reads of the game while the window is open */
const READ_EVERY = 0.25;
/** A row's height, in virtual px */
const ROW = 34;

// (read once as the mod starts: the file off the game's frame, then its lines CATALOGUE_LINES a frame, as the whole
// of it takes more than a callback's 5 ms of CPU in the game; the window says so in the moment before it is)
const CATALOGUE_LINES = 40;
let catalogue: Catalogue | null = null;
let broken = "";
const loaded = files.text("data/catalogue.tsv").then((tsv) => new Promise<void>((done) => {
  const steps = catalogueSteps(tsv, CATALOGUE_LINES);
  const sub = frame.on(() => {
    try {
      const r = steps.next();
      if (!r.done)
        return;
      catalogue = r.value;
    } catch (e) {
      broken = (e as Error).message;
    }
    sub.off();
    done();
  });
})).catch((e: unknown) => {
  broken = (e as Error).message;
});

const s = styles({
  page: { flexDirection: "column", size: { width: "100%", height: "100%" }, padding: 16, gap: 10 },
  header: { flexShrink: 0, gap: 16, alignItems: "center" },
  grow: { flexGrow: 1, flexShrink: 1, minSize: { width: 0 } },
  list: { flexGrow: 1, flexShrink: 1, flexBasis: 0, minSize: { height: 0 } },
  line: { flexDirection: "row", alignItems: "center", gap: 10, size: { height: ROW }, padding: { left: 8, right: 12 } },
  heading: { flexDirection: "row", alignItems: "flexEnd", gap: 10, size: { height: ROW }, padding: { left: 4, right: 12 } },
  mark: { size: { width: 20 }, flexShrink: 0, textAlign: "center" },
  name: { flexGrow: 1, flexShrink: 1, flexBasis: 0, minSize: { width: 0 } },
  cell: { size: { width: "42%" }, flexShrink: 0 },
  bold: { fontWeight: "bold" },
  accent: { color: "$accent" },
  muted: { color: "$muted" },
  good: { color: "$good" },
  warn: { color: "$warn" },
  danger: { color: "$danger" },
  small: { fontSize: "$text.small" },
});

/** What the game says now, or null with no save loaded */
function read(c: Catalogue): Values | null {
  const g = state();
  if (g.mode === "title")
    return null;
  const fv = flags.getMany(c.flags), iv = flags.placements(c.ids);
  return {
    flags: new Map(c.flags.map((f, i) => [f, fv[i]])),
    ids: new Map(c.ids.map((id, i) => [id, iv[i]])),
  };
}

/** The game read every READ_EVERY seconds: a new object only when something changed */
function useGame(c: Catalogue): { values: Values | null; here: string } {
  const [now, setNow] = useState(() => ({ key: "", values: read(c), here: here() }));
  useEffect(() => {
    const sub = every(READ_EVERY, () => {
      const values = read(c), h = here();
      const key = values ? [...values.flags.values(), ...values.ids.values()].join(",") : "";
      setNow((was) => (was.key === key && was.here === h ? was : { key, values, here: h }));
    });
    return () => sub.off();
  }, []);
  return now;
}

function here(): string {
  const g = state();
  return areaOf(g.map ?? null, g.savedPlace ?? null);
}

function Progress({ onClose }: { onClose: () => void }): UiNode {
  const [c, setC] = useState(catalogue);
  useEffect(() => {
    void loaded.then(() => setC(catalogue));
  }, []);
  return (
    <Window title={t(TITLE)} width={1040} height={720} closeOn="open" onClose={onClose}>
      <Box style={s.page}>
        {c ? <Body c={c} />
          : <Text style={broken ? s.danger : s.muted}>{broken ? t("The catalogue cannot be read: {why}", { why: broken }) : "…"}</Text>}
      </Box>
    </Window>
  );
}

function Body({ c }: { c: Catalogue }): UiNode {
  const { values, here: area } = useGame(c);
  const [show, setShow] = useState<Show>("feasible");
  const l: 0 | 1 = lang().startsWith("fr") ? 0 : 1;
  const states = useMemo<State[] | null>(() => values ? c.lines.map((x) => stateOf(x, values)) : null, [values]);
  const list = useMemo<Row[]>(() => states ? rows(c, states, show, area) : [], [states, show, area]);
  if (!states)
    return <Text style={s.muted}>{t("Load a save: this window shows what it has done and what is left.")}</Text>;
  const all = counts(c, states, "all");
  const chapter = text(c.chapters[current(c, states)] ?? ["", ""], l);
  const words = { done: t("Done"), later: t("Later in the story") };
  const render = (r: Row): UiNode => {
    if ("heading" in r) {
      const k = counts(c, states, show, r.heading);
      const name = r.heading === "" ? t("Story") : text(c.places.get(r.heading) ?? [r.heading, r.heading], l);
      return (
        <Box style={s.heading}>
          <Text style={[s.bold, s.accent]}>{name}</Text>
          {r.heading !== "" && r.heading === area ? <Text style={[s.small, s.warn]}>{t("here")}</Text> : null}
          <Text style={[s.small, s.muted]}>{`${k.done}/${k.total}`}</Text>
        </Box>
      );
    }
    const line = c.lines[r.line], st = states[r.line];
    const v = cell(line, st, l, words);
    return (
      <Box style={s.line}>
        <Text style={[s.mark, st.done ? s.good : st.feasible ? s.warn : s.muted]}>{st.done ? "✓" : st.feasible ? "◆" : "○"}</Text>
        <Text style={s.name} maxLines={1}>{text(line.name, l)}</Text>
        <Text style={[s.cell, s.small, v.tone === "done" ? s.good : v.tone === "missing" ? s.danger : s.muted]}
          maxLines={1}>{v.text}</Text>
      </Box>
    );
  };
  return (
    <>
      <Across style={s.header}>
        <Choice label={t("Show")} style={s.grow} value={SHOWS.indexOf(show)}
          options={[t("Feasible now"), t("Everything left"), t("All, done too")]} onChange={(i) => setShow(SHOWS[i])} />
        <Text style={s.muted}>{t("{done} of {total} done · {feasible} feasible now", all)}</Text>
      </Across>
      <Text style={[s.small, s.muted]}>{t("Chapter: {chapter}", { chapter })}</Text>
      <List items={list} itemSize={ROW} style={s.list} autoFocus render={render}
        keyOf={(r) => ("heading" in r ? `h:${r.heading}` : `l:${r.line}`)} />
    </>
  );
}

// The window: mounted with the focus when it opens (the game gets no input until it closes), unmounted when it closes
let win: Mounted | null = null;
function closeWindow(): void {
  win?.unmount();
  win = null;
}
export function toggleWindow(): void {
  if (win)
    closeWindow();
  else
    win = mount(<Progress onClose={closeWindow} />, { open: true, focus: true });
}
action("open").pressed.on(toggleWindow);
