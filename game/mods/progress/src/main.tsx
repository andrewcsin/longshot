// The Progress window: what the save being played has done and what is left, as an atlas: the story and the areas on
// the left, each with its bar and one mark (done, or "here" for Link's), the area chosen on the right, its lines kind by
// kind, and the line chosen in full below. Its key (F2, or Plus and B on a controller; the player's own in the
// Controls) opens and closes it; Esc, B or its close box closes it. Show (feasible now, what is left, all) and the
// rewards shown are kept between openings. The rules are view.ts's; the catalogue is data/catalogue.tsv, the one the
// launcher's Progress page reads through the modtool ops (game/crates/progress).
//
// Nothing runs while the window is closed: it is mounted when it opens and unmounted when it closes. Open, the game is
// read every READ_EVERY seconds, in two calls (flags.getMany, flags.placements), and the lists are worked out again
// only when a value changed.

import { Box, Icon, List, Pressable, Text, Window, mount, styles, useEffect, useMemo, useState } from "longshot/ui";
import type { Mounted, UiNode } from "longshot/ui";
import { flags, frame, state } from "longshot/game";
import { lang, t } from "longshot/i18n";
import { action } from "longshot/input";
import { every } from "longshot/time";
import { global as store } from "longshot/storage";
import files from "longshot/files";
import { KIND_NAMES, REWARDS, REWARD_NAMES, SHOWS, STORY, areaOf, catalogueSteps, cell, current, groups, kindCount,
  nextStep, parts, stateOf, text, zones } from "./view";
import type { Catalogue, Show, State, Values } from "./view";

/** Seconds between two reads of the game while the window is open */
const READ_EVERY = 0.25;
/** The catalogue is read at most this many ms of a frame, so its whole read stays far within a callback's 5 ms */
const READ_MS = 2;
const ZONE_ROW = 60;
const ROW = 30;

// (the file off the game's frame, then its lines a few at a time, at most READ_MS a frame)
let catalogue: Catalogue | null = null;
let broken = "";
const loaded = files.text("data/catalogue.tsv").then((tsv) => new Promise<void>((done) => {
  const steps = catalogueSteps(tsv, 4);
  const sub = frame.on(() => {
    const start = Date.now();
    try {
      for (;;) {
        const r = steps.next();
        if (r.done) {
          catalogue = r.value;
          break;
        }
        if (Date.now() - start >= READ_MS)
          return;
      }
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
  page: { flexDirection: "column", size: { width: "100%", height: "100%" }, background: "$surface" },
  head: {
    flexDirection: "row", alignItems: "center", gap: 14, flexShrink: 0, flexWrap: "wrap",
    padding: { left: 16, right: 16, top: 8, bottom: 8 }, background: "$surfaceRaised",
  },
  title: { fontSize: "$text.large", fontWeight: "bold" },
  stat: { color: "$muted", fontSize: "$text.small" },
  grow: { flexGrow: 1 },
  filters: { flexDirection: "row", gap: 2, padding: 2, background: "$surfaceSunken", borderRadius: "$radius" },
  filter: { padding: { left: 10, right: 10, top: 3, bottom: 3 }, borderRadius: "$radius", focus: { borderColor: "$accent", border: 1 } },
  filterOn: { background: "$surfaceRaised", borderColor: "$accent", border: 1 },
  small: { fontSize: "$text.small" },
  bar: { flexDirection: "row", size: { height: 20 }, margin: { left: 16, right: 16, top: 8, bottom: 0 }, flexShrink: 0,
    background: "$surfaceSunken", borderRadius: "$radius" },
  barDone: { background: "$good", justifyContent: "center", alignItems: "center", borderRadius: "$radius" },
  barFeasible: { background: "$warn", justifyContent: "center", alignItems: "center" },
  barRest: { flexGrow: 1, justifyContent: "flexEnd", alignItems: "center", padding: { right: 8 } },
  onBar: { fontSize: "$text.small", fontWeight: "bold", color: "#1a1408" },
  body: { flexDirection: "row", flexGrow: 1, flexShrink: 1, flexBasis: 0, minSize: { height: 0 } },
  left: { flexDirection: "column", size: { width: "38%" }, padding: 10, gap: 6, borderColor: "$border",
    border: { right: 1 } },
  story: { flexDirection: "column", padding: { left: 10, right: 10, top: 6, bottom: 6 }, gap: 2,
    background: "$surfaceSunken", borderRadius: "$radius" },
  eyebrow: { fontSize: "$text.small", color: "$accent", fontWeight: "bold" },
  zone: { flexDirection: "column", gap: 4, padding: { left: 8, right: 8, top: 5, bottom: 5 }, size: { height: ZONE_ROW },
    borderRadius: "$radius" },
  zoneOn: { background: "$surfaceRaised", borderColor: "$accent", border: 2 },
  zoneTop: { flexDirection: "row", alignItems: "center", gap: 8 },
  mark: { size: { width: 58 }, flexShrink: 0, fontSize: "$text.small", fontWeight: "bold", textAlign: "center" },
  zoneName: { flexGrow: 1, flexShrink: 1, minSize: { width: 0 }, fontWeight: "bold" },
  gauge: { flexDirection: "row", size: { height: 5 }, background: "$surfaceSunken", borderRadius: "$radius",
    margin: { left: 66 } },
  gaugeDone: { background: "$good" },
  gaugeFeasible: { background: "$warn" },
  right: { flexDirection: "column", flexGrow: 1, flexShrink: 1, minSize: { width: 0 }, padding: 10, gap: 8 },
  zoneTitle: { flexDirection: "row", alignItems: "center", gap: 10, flexShrink: 0 },
  list: { flexGrow: 1, flexShrink: 1, flexBasis: 0, minSize: { height: 0 } },
  group: { flexDirection: "row", alignItems: "flexEnd", size: { height: ROW }, padding: { left: 8, right: 8, bottom: 2 } },
  line: { flexDirection: "row", alignItems: "center", gap: 10, size: { height: ROW }, maxSize: { width: 780 },
    padding: { left: 8, right: 8 }, borderRadius: "$radius" },
  lineAlt: { background: "$surfaceSunken" },
  lineOn: { background: "$surfaceRaised", borderColor: "$accent", border: 2 },
  icon: { size: { width: 22 }, flexShrink: 0, textAlign: "center", fontWeight: "bold" },
  lineName: { flexGrow: 1, flexShrink: 1, minSize: { width: 0 } },
  chip: { flexShrink: 0, maxSize: { width: 330 }, padding: { left: 8, right: 8, top: 1, bottom: 1 },
    background: "$surfaceSunken", borderRadius: "$radius.pill", fontSize: "$text.small" },
  detail: { flexDirection: "column", gap: 4, flexShrink: 0, padding: { left: 12, right: 12, top: 8, bottom: 8 },
    background: "$surfaceSunken", borderRadius: "$radius", minSize: { height: 64 } },
  rewards: { flexDirection: "row", flexWrap: "wrap", gap: 6, flexShrink: 0, padding: { left: 16, right: 16, top: 6, bottom: 6 },
    background: "$surfaceRaised" },
  help: { flexDirection: "row", gap: 18, flexShrink: 0, padding: { left: 16, right: 16, top: 6, bottom: 6 },
    background: "$surfaceRaised" },
  muted: { color: "$muted" },
  good: { color: "$good" },
  warn: { color: "$warn" },
  danger: { color: "$danger" },
  accent: { color: "$accent" },
});

/** What the game says now, or null with no save loaded */
function read(c: Catalogue): Values | null {
  if (state().mode === "title")
    return null;
  const fv = flags.getMany(c.flags), iv = flags.placements(c.ids);
  return {
    flags: new Map(c.flags.map((f, i) => [f, fv[i]])),
    ids: new Map(c.ids.map((id, i) => [id, iv[i]])),
  };
}

function here(): string {
  const g = state();
  return areaOf(g.map ?? null, g.savedPlace ?? null);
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

/** What the window keeps between openings (storage.global "view"): what is shown and the rewards switched off */
interface Kept { show: Show; off: string[] }
function loadKept(): Kept {
  try {
    const v = store.get("view") as Partial<Kept> | null;
    const show = SHOWS.includes(v?.show as Show) ? (v?.show as Show) : "feasible";
    const off = Array.isArray(v?.off) ? v.off.filter((r) => REWARDS.includes(r)) : [];
    return { show, off };
  } catch {
    return { show: "feasible", off: [] };
  }
}

// (Y and X while the window is open: the next choice of what is shown, and the rewards row)
let onShowKey: (() => void) | null = null;
let onRewardKey: (() => void) | null = null;
action("show").pressed.on(() => onShowKey?.());
action("rewards").pressed.on(() => onRewardKey?.());

function Progress({ onClose }: { onClose: () => void }): UiNode {
  const [c, setC] = useState(catalogue);
  useEffect(() => {
    void loaded.then(() => setC(catalogue));
  }, []);
  return (
    <Window title={t("Done and left")} width={1180} height={760} closeOn="open" onClose={onClose}>
      <Box style={s.page}>
        {c ? <Atlas c={c} />
          : <Text style={broken ? s.danger : s.muted}>{broken ? t("The catalogue cannot be read: {why}", { why: broken }) : "…"}</Text>}
      </Box>
    </Window>
  );
}

function Atlas({ c }: { c: Catalogue }): UiNode {
  const { values, here: link } = useGame(c);
  const [kept, setKept] = useState(loadKept);
  const keep = (k: Kept): void => {
    setKept(k);
    try {
      store.set("view", { show: k.show, off: k.off });
    } catch {
      // (not kept: the window still shows it)
    }
  };
  const [zone, setZone] = useState<string | null>(null);
  const [at, setAt] = useState(0);
  const [rewardsOpen, setRewardsOpen] = useState(false);
  const l: 0 | 1 = lang().startsWith("fr") ? 0 : 1;
  const states = useMemo<State[] | null>(() => values ? c.lines.map((x) => stateOf(x, values)) : null, [values]);
  const off = useMemo(() => new Set(kept.off), [kept]);
  // (the story, then Link's area, then the others in the story's order)
  const list = useMemo(() => {
    if (!states)
      return [];
    const z = zones(c, states);
    const i = z.findIndex((x) => x.key === link && x.key !== STORY);
    return i > 1 ? [z[0], z[i], ...z.slice(1, i), ...z.slice(i + 1)] : z;
  }, [states, link]);
  const chosen = zone ?? (list.some((z) => z.key === link) ? link : list[0]?.key ?? STORY);
  const grouped = useMemo(() => states ? groups(c, states, chosen, kept.show, off) : [], [states, chosen, kept, off]);
  const rows = useMemo(() => grouped.flatMap((g) => [{ group: g.kind, done: g.done, total: g.total },
    ...g.lines.map((line) => ({ line }))]), [grouped]);
  onShowKey = () => keep({ ...kept, show: SHOWS[(SHOWS.indexOf(kept.show) + 1) % SHOWS.length] });
  onRewardKey = () => setRewardsOpen((o) => !o);
  useEffect(() => () => {
    onShowKey = null;
    onRewardKey = null;
  }, []);
  if (!states)
    return <Text style={s.muted}>{t("Load a save: this window shows what it has done and what is left.")}</Text>;
  const all = list.reduce((k, z) => ({ done: k.done + z.done, feasible: k.feasible + z.feasible, total: k.total + z.total }),
    { done: 0, feasible: 0, total: 0 });
  const gs = kindCount(c, states, "skulltula"), hearts = kindCount(c, states, "heart");
  const next = nextStep(c, states);
  const chapter = text(c.chapters[current(c, states)] ?? ["", ""], l);
  const placeName = (key: string): string => key === STORY ? t("Story") : text(c.places.get(key) ?? [key, key], l);
  // (the line shown in full: the one chosen, or on a kind's heading the first line under it)
  const pickRow = rows.findIndex((r, i) => i >= at && "line" in r);
  const pick = pickRow < 0 ? -1 : (rows[pickRow] as { line: number }).line;
  const pct = (n: number): string => (all.total ? `${(100 * n) / all.total}%` : "0%");

  const showNames: Record<Show, string> = { feasible: t("Feasible"), left: t("Left"), all: t("All") };
  return (
    <>
      <Box style={s.head}>
        <Text style={s.stat}>{`${all.done}/${all.total}`}</Text>
        <Text style={s.stat}>{t("Skulltulas {done}/{total}", gs)}</Text>
        <Text style={s.stat}>{t("Hearts {done}/{total}", hearts)}</Text>
        <Box style={s.grow} />
        <Box style={s.filters}>
          {SHOWS.map((sh) => (
            <Pressable key={sh} style={[s.filter, kept.show === sh ? s.filterOn : null]} onPress={() => keep({ ...kept, show: sh })}
              label={showNames[sh]}>
              <Text style={[s.small, kept.show === sh ? s.accent : s.muted]}>{(kept.show === sh ? "✓ " : "") + showNames[sh]}</Text>
            </Pressable>
          ))}
        </Box>
        <Pressable style={[s.filter, rewardsOpen ? s.filterOn : null]} onPress={() => setRewardsOpen(!rewardsOpen)} label={t("Rewards")}>
          <Text style={[s.small, off.size ? s.accent : s.muted]}>{t("Rewards {n}/{total}", { n: REWARDS.length - off.size, total: REWARDS.length })}</Text>
        </Pressable>
      </Box>
      {rewardsOpen ? (
        <Box style={s.rewards}>
          {REWARDS.map((r) => (
            <Pressable key={r} style={[s.filter, off.has(r) ? null : s.filterOn]} label={t(REWARD_NAMES[r])}
              onPress={() => keep({ ...kept, off: off.has(r) ? kept.off.filter((x) => x !== r) : [...kept.off, r] })}>
              <Text style={[s.small, off.has(r) ? s.muted : s.accent]}>{(off.has(r) ? "" : "✓ ") + t(REWARD_NAMES[r])}</Text>
            </Pressable>
          ))}
        </Box>
      ) : null}
      <Box style={s.bar}>
        <Box style={[s.barDone, { size: { width: pct(all.done) } }]}>
          <Text style={s.onBar} maxLines={1}>{t("{n} done", { n: all.done })}</Text></Box>
        <Box style={[s.barFeasible, { size: { width: pct(all.feasible) } }]}>
          <Text style={s.onBar} maxLines={1}>{t("{n} feasible", { n: all.feasible })}</Text></Box>
        <Box style={s.barRest}><Text style={[s.small, s.muted]}>{t("{n} later", { n: all.total - all.done - all.feasible })}</Text></Box>
      </Box>
      <Box style={s.body}>
        <Box style={s.left}>
          <Box style={s.story}>
            <Text style={s.eyebrow}>{t("Story · chapter: {chapter}", { chapter })}</Text>
            <Text maxLines={1}>{next < 0 ? t("All done") : text(c.lines[next].name, l)}</Text>
          </Box>
          <List items={list} itemSize={ZONE_ROW} style={s.list} focusKey="zones"
            selected={Math.max(0, list.findIndex((z) => z.key === chosen))}
            keyOf={(z) => z.key}
            onChange={(_i, z) => {
              setZone(z.key);
              setAt(0);
            }}
            render={(z) => (
              <Box style={[s.zone, z.key === chosen ? s.zoneOn : null]}>
                <Box style={s.zoneTop}>
                  {z.key === link ? <Text style={[s.mark, s.accent]} maxLines={1}>{t("here")}</Text>
                    : z.done === z.total ? <Box style={s.mark}><Icon name="check" style={s.good} /></Box>
                      : <Text style={s.mark}>{""}</Text>}
                  <Text style={s.zoneName} maxLines={1}>{placeName(z.key)}</Text>
                  <Text style={[s.small, s.muted]}>{`${z.done}/${z.total}`}</Text>
                </Box>
                <Box style={s.gauge}>
                  <Box style={[s.gaugeDone, { size: { width: `${(100 * z.done) / Math.max(1, z.total)}%` } }]} />
                  <Box style={[s.gaugeFeasible, { size: { width: `${(100 * z.feasible) / Math.max(1, z.total)}%` } }]} />
                </Box>
              </Box>
            )} />
        </Box>
        <Box style={s.right}>
          <Box style={s.zoneTitle}>
            <Text style={s.title}>{placeName(chosen)}</Text>
            {(() => {
              const z = list.find((x) => x.key === chosen);
              return z ? <Text style={[s.small, s.muted]}>{t("{done} done · {feasible} feasible · {later} not yet",
                { done: z.done, feasible: z.feasible, later: z.total - z.done - z.feasible })}</Text> : null;
            })()}
          </Box>
          {rows.length ? (
            <List items={rows} itemSize={ROW} style={s.list} focusKey="lines" selected={Math.min(at, rows.length - 1)}
              keyOf={(r) => ("line" in r ? `l${r.line}` : `g${r.group}`)}
              onChange={(i) => setAt(i)}
              render={(r, i) => {
                if (!("line" in r))
                  return (
                    <Box style={s.group}>
                      <Text style={[s.small, s.muted, s.grow]}>{t(KIND_NAMES[r.group] ?? r.group)}</Text>
                      <Text style={[s.small, s.muted]}>{`${r.done}/${r.total}`}</Text>
                    </Box>
                  );
                const line = c.lines[r.line], st = states[r.line];
                const v = cell(line, st, l, { done: t("Done"), later: t("Later in the story") });
                return (
                  <Box style={[s.line, i % 2 ? s.lineAlt : null, i === at ? s.lineOn : null]}>
                    {st.done ? <Box style={s.icon}><Icon name="check" style={s.good} /></Box>
                      : st.feasible ? <Text style={[s.icon, s.warn]}>{"◆"}</Text>
                        : <Box style={s.icon}><Icon name="lock" style={s.muted} /></Box>}
                    <Text style={[s.lineName, st.done ? s.muted : null]} maxLines={1}>{text(line.name, l)}</Text>
                    <Text style={[s.chip, v.tone === "done" ? s.good : v.tone === "missing" ? s.danger : s.muted]}
                      maxLines={1}>{v.text}</Text>
                  </Box>
                );
              }} />
          ) : <Box style={s.list}><Text style={s.muted}>{t("Nothing to show here with this choice.")}</Text></Box>}
          <Box style={s.detail}>
            {pick < 0 ? null : (() => {
              const line = c.lines[pick];
              const [gives, needs, how] = parts(line, l);
              return (
                <>
                  <Text style={{ fontWeight: "bold" }} maxLines={1}>{text(line.name, l)}</Text>
                  {gives || needs ? <Text style={[s.small, s.accent]} maxLines={1}>{[gives, needs].filter((x) => x).join(" · ")}</Text> : null}
                  <Text style={[s.small, s.muted]} maxLines={3}>{how}</Text>
                </>
              );
            })()}
          </Box>
        </Box>
      </Box>
      <Box style={s.help}>
        <Text style={[s.small, s.muted]}>{t("Up/Down: line · Left/Right: areas and lines · Y: show · X: rewards · B: close")}</Text>
      </Box>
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
