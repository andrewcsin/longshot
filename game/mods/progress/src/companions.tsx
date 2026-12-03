// The Progress window's two companions while the player plays, each switched by its setting:
// - the corner panel (HUD, at the right, under the game's own, never takes input): on entering an area, for CORNER_SECONDS, what is feasible
//   there and the story's next step; or always shown, kept up to date;
// - the marks in the world: over the chests, Pieces of Heart and Gold Skulltulas feasible now in the map Link is in,
//   the nearest MARKS_MAX within the progress_marks_distance setting, dimmed behind walls (not hidden: a Gold Skulltula
//   is in a wall, a tree or a pipe, so its own place is behind the scene's depth). Their places are the map's
//   placements (content.read), read once a map.
// Both read the game every COMPANION_EVERY seconds while they show something, nothing otherwise.

import { Box, Icon, Text, World, mount, styles } from "longshot/ui";
import type { Mounted, UiNode } from "longshot/ui";
import { mapLoaded, state } from "longshot/game";
import { state as playerState } from "longshot/player";
import { read } from "longshot/content";
import settings from "longshot/settings";
import { after, every } from "longshot/time";
import { lang, t } from "longshot/i18n";
import { gameName, hereNow, loaded, onCheck, statesNow } from "./shared";
import { KIND_ICONS, STORY, marks, nextStep, parts, placementIds, text } from "./view";
import type { Catalogue, State } from "./view";

const CORNER_SECONDS = 8;
const CORNER_LINES = 3;
const MARKS_MAX = 24;
const COMPANION_EVERY = 1;
/** The corner setting's choices: off, on entering an area, always */
const CORNER_OFF = 0, CORNER_ALWAYS = 2;

const s = styles({
  corner: { flexDirection: "column", gap: 6, padding: { left: 16, right: 16, top: 12, bottom: 12 }, size: { width: 420 },
    background: "#120f0bec", borderRadius: "$radius", enter: { opacity: 0, translate: { x: 24 }, duration: 0.25 },
    exit: { opacity: 0, duration: 0.4 } },
  head: { flexDirection: "row", alignItems: "center", gap: 10 },
  area: { fontSize: 24, fontWeight: "bold", flexGrow: 1, flexShrink: 1, minSize: { width: 0 } },
  count: { fontSize: 18, fontWeight: "bold", color: "$warn" },
  line: { flexDirection: "row", alignItems: "center", gap: 10 },
  mark: { color: "$warn", fontSize: 18, size: { width: 18 } },
  name: { fontSize: 19, flexGrow: 1, flexShrink: 1, minSize: { width: 0 } },
  need: { fontSize: 16, color: "$muted", flexShrink: 0, maxSize: { width: 150 } },
  rule: { size: { height: 1 }, background: "$border", margin: { top: 2 } },
  next: { fontSize: 17, color: "$muted" },
  nextName: { color: "$accent" },
  pin: { flexDirection: "column", alignItems: "center", gap: 2 },
  pinDot: { size: { width: 44, height: 44 }, borderRadius: 22, background: "#120f0bd0", border: 3, borderColor: "$warn",
    justifyContent: "center", alignItems: "center" },
  pinIcon: { fontSize: 24, color: "$ink" },
  pinName: { fontSize: 16, color: "#ffffff", maxSize: { width: 280 } },
});

const lng = (): 0 | 1 => (lang().startsWith("fr") ? 0 : 1);
const place = (c: Catalogue, key: string): string => key === STORY ? t("Story")
  : gameName(c, key) ?? text(c.places.get(key) ?? [key, key], lng());

// ---- the corner panel ----

function Corner({ c, states, area }: { c: Catalogue; states: State[]; area: string }): UiNode {
  const l = lng();
  const here = c.lines.map((x, i) => i).filter((i) => c.lines[i].area === area && c.lines[i].place !== STORY
    && states[i].feasible && !states[i].done);
  const next = nextStep(c, states);
  return (
    <Box style={s.corner}>
      <Box style={s.head}>
        <Text style={s.area} maxLines={1}>{place(c, area)}</Text>
        <Text style={s.count}>{t("{n} feasible", { n: here.length })}</Text>
      </Box>
      {here.slice(0, CORNER_LINES).map((i) => (
        <Box key={i} style={s.line}>
          <Text style={s.mark}>{"◆"}</Text>
          <Text style={s.name} maxLines={1}>{text(c.lines[i].name, l)}</Text>
          <Text style={s.need} maxLines={1}>{parts(c.lines[i], l)[1]}</Text>
        </Box>
      ))}
      {next >= 0 ? <Box style={s.rule} /> : null}
      {next >= 0 ? <Text style={s.next} maxLines={1}>{t("Story: {step}", { step: text(c.lines[next].name, l) })}</Text> : null}
    </Box>
  );
}

let corner: Mounted | null = null;
let cornerArea = "";

function showCorner(c: Catalogue, states: State[], area: string, always: boolean): void {
  const el = <Corner c={c} states={states} area={area} />;
  if (corner?.isMounted && always) {
    corner.update(el);
    return;
  }
  corner?.unmount();
  corner = mount(el, { surface: "hud", id: "corner", title: t("Progress: the area's corner"), region: "right",
    margin: 24, ...(always ? {} : { for: CORNER_SECONDS }) });
}

// ---- the marks in the world ----

/** The map read last, and its placements' positions by id (only the catalogue's) */
let marksMap = "";
let positions = new Map<string, [number, number, number]>();
const pins = new Map<number, Mounted>();
/** The distance the pins mounted show within (metres): another one mounts them again */
let pinsReach = 0;

async function readPositions(c: Catalogue, map: string): Promise<void> {
  marksMap = map;
  positions = new Map();
  const wanted = new Set(c.lines.flatMap((l) => placementIds(l)));
  const got = await read.placements(map);
  if (map !== marksMap || !got)
    return;
  for (const p of got)
    if (wanted.has(p.id))
      positions.set(p.id, p.position);
}

function Pin({ c, line }: { c: Catalogue; line: number }): UiNode {
  const l = c.lines[line];
  return (
    <Box style={s.pin}>
      <Box style={s.pinDot}><Icon name={KIND_ICONS[l.kind] ?? "map-pin"} style={s.pinIcon} /></Box>
      <Text style={s.pinName} maxLines={1}>{text(l.name, lng())}</Text>
    </Box>
  );
}

function showMarks(c: Catalogue, states: State[], reach: number): void {
  if (reach !== pinsReach) {
    clearMarks();
    pinsReach = reach;
  }
  const me = playerState()?.position;
  const want = marks(c, states, positions, me ? [me.x, me.y, me.z] : null, MARKS_MAX);
  const keep = new Set(want.map((m) => m.line));
  for (const [line, h] of pins)
    if (!keep.has(line)) {
      h.unmount();
      pins.delete(line);
    }
  for (const m of want)
    if (!pins.has(m.line))
      pins.set(m.line, mount(
        <World at={{ x: m.at[0], y: m.at[1], z: m.at[2] }} offset={{ x: 0, y: 1.2, z: 0 }} maxDistance={reach} occlude="fade">
          <Pin c={c} line={m.line} />
        </World>));
}

function clearMarks(): void {
  for (const h of pins.values())
    h.unmount();
  pins.clear();
}

// ---- the loop ----

/** Ticks in play since the last load or cutscene: the corner waits CORNER_AFTER of them, so it shows once the player
 *  plays, not under a load's or an entrance cutscene's hidden HUD (where its seconds would run out unseen) */
let inPlay = 0;
let cornerWasAlways = false;
const CORNER_AFTER = 3;
/** The states the corner panel shows */
let cornerStates: State[] | null = null;
/** The language the panel and the marks are in */
let shownLang = "";

function tick(c: Catalogue): void {
  // (the language changed in the menu: the panel shown again and the marks mounted again, in it)
  if (lang() !== shownLang) {
    shownLang = lang();
    clearMarks();
    if (corner?.isMounted) {
      corner.unmount();
      corner = null;
      cornerArea = "";
    }
  }
  const cornerMode = Number(settings.get("progress_corner"));
  const marksOn = settings.get("progress_marks") === true;
  const g = state();
  inPlay = g.mode === "play" ? inPlay + 1 : 0;
  if (corner?.isMounted && (g.mode === "title" || (cornerMode !== CORNER_ALWAYS && cornerWasAlways))) {
    corner.unmount();
    corner = null;
  }
  cornerWasAlways = cornerMode === CORNER_ALWAYS;
  if (g.mode !== "play" || (cornerMode === CORNER_OFF && !marksOn)) {
    if (!marksOn || g.mode === "title")
      clearMarks();
    return;
  }
  const now = statesNow(c);
  if (!now)
    return;
  const area = hereNow();
  // (always shown, it is drawn again only when a line's state changed)
  if (cornerMode !== CORNER_OFF && inPlay >= CORNER_AFTER && (area !== cornerArea
    || (cornerMode === CORNER_ALWAYS && (now !== cornerStates || !corner?.isMounted)))) {
    showCorner(c, now, area, cornerMode === CORNER_ALWAYS);
    cornerArea = area;
    cornerStates = now;
  }
  if (cornerMode === CORNER_OFF && corner?.isMounted) {
    corner.unmount();
    corner = null;
  }
  if (marksOn) {
    if (g.map && g.map !== marksMap)
      readPositions(c, g.map).catch(() => {
        positions = new Map();
      });
    // (on the next frame, with a callback's time of its own)
    after(0, () => showMarks(c, now, Number(settings.get("progress_marks_distance")) || 40));
  } else
    clearMarks();
}

/** The loop, and when it last ran: a callback that runs out of its time ends its every() for good, so a map loaded
 *  with the loop silent for LOOP_LOST_MS starts it again (a slow moment of the PC's no longer ends the panel and the
 *  marks for the session) */
let loop: { off(): void } | null = null;
let lastTick = 0;
const LOOP_LOST_MS = 5000;

function startLoop(c: Catalogue): void {
  loop?.off();
  lastTick = Date.now();
  loop = every(COMPANION_EVERY, () => {
    lastTick = Date.now();
    tick(c);
  });
}

void loaded.then((c) => {
  if (!c)
    return;
  mapLoaded.on(() => {
    clearMarks();
    marksMap = "";
    if (Date.now() - lastTick > LOOP_LOST_MS)
      startLoop(c);
  });
  // (a chest opened or a token taken: the panel and the marks drop it at once, on the next frame with its own time)
  onCheck(() => after(0, () => tick(c)));
  gameName(c, STORY);   // (the areas' names asked for now, so they are there when the panel first shows)
  startLoop(c);
});
