// What the Discord status says (system/discord, docs/modding/system-mods.md#the-discord-status): the player's template
// filled in with the place Link is, his age, his hearts and the version. Plain functions of their inputs, no API: main.ts
// gathers the inputs from the game, and discord.ts makes Discord's frame of the result. This was the engine's own C
// (host/discord_activity.c and oot_area_names.c) until the status became a system mod; it is the same rules, byte for
// byte, and test/golden.json holds what that C said for a table of states.
//
// The texts are the player's, the mod's settings (mod.json; once longshot_options.ini's discord_*= lines, which each
// setting's legacyOption carries over once):
//   text       the two lines, a template (DEFAULT_TEXT): in a map "Kakariko Village - Adult" over
//              "❤️ 2.75/3 · 🕷️ 12 · 💗 2"; with no location (the title screen) the version, "v3.0.0 RC7"
//   image      the large picture: an art asset's key of the Discord application (a link is not taken: "longshot")
//   imageText  the picture's hover text, a template (DEFAULT_IMAGE_TEXT)
// A template's parts:
//   {location}  the place Link is (Kakariko Village), empty when he is not in a map (the title)
//   {age}       Child or Adult, {map} the game's own name for the map: both empty when not in a map
//   {hearts} 2.75, {max_hearts} 3, {rupees} 120, {skulltulas}, {heart_pieces}: all empty when not in a map
//   {version} v3.0.0, {build} RC7, {commit} 25-g7a029028, {release} v3.0.0-rc.7-25-g7a029028: Longshot's version
//   {break}     the end of the first line: what follows is the second, smaller one
//   {name|text} text (itself a template) when name is not empty; {!name|text} when it is; {{ and }} a brace
// An empty part takes with it the brackets around it, its extra space and a dash or a middle dot it leaves at a line's
// end. Discord takes 2 to 128 bytes a line: a shorter line is left out (discord.ts), a longer one cut at a whole letter.
//
// Everything works on UTF-8 bytes, as the C did: the limits (128 bytes a line, the C's buffers) are bytes.

import type { Age } from "longshot";

/** The player's texts (the mod's settings; null: the default) and when this game started (time.gameStarted()) */
export interface Options {
  readonly text: string | null;
  readonly image: string | null;
  readonly imageText: string | null;
  readonly gameStarted: number;
}

/** UTF-8 bytes, one number (0 to 255) each */
type Bytes = number[];

/** A template's values by field name ("location", "hearts"...): "" or null (or left out) when not known */
export type Fields = { readonly [name: string]: string | null | undefined };

/** Longshot's version in the parts a template names */
export interface VersionParts {
  version: string;
  build: string;
  commit: string;
  release: string;
}

/** What activity() makes of the game's state now */
export interface Now {
  /** the map Link was last in (game.state().map, the last one known), null none yet */
  readonly map: string | null;
  /** a map known and Link seen within IN_MAP_MS (main.ts inMap) */
  readonly inMap: boolean;
  readonly age: Age | null;
  /** quarter hearts; maxLife, rupees, skulltulas, heartPieces: null when not known */
  readonly life: number | null;
  readonly maxLife: number | null;
  readonly rupees: number | null;
  readonly skulltulas: number | null;
  readonly heartPieces: number | null;
  /** longshot.version.longshot */
  readonly version: string;
  /** the player's texts and the game's start */
  readonly options: Options;
}

/** What the status says, before Discord's rules (discord.ts discordActivity) */
export interface Activity {
  readonly details: string;
  readonly state: string;
  readonly largeImage: string;
  readonly largeText: string;
  readonly startTimestamp: number;
  /** (another mod's slot, mods.ts) the small picture and its text; never the status's own */
  readonly smallImage?: string;
  readonly smallText?: string;
}

export const DEFAULT_TEXT = "{location|{location} - {age}{break}{hearts|❤️ {hearts}/{max_hearts} · }"
  + "{skulltulas|🕷️ {skulltulas} · }{heart_pieces|💗 {heart_pieces}}}{!location|{version} {build}{!version| {commit}}}";
export const DEFAULT_IMAGE = "longshot";
export const DEFAULT_IMAGE_TEXT = "Longshot {version} {build}{!version| {commit}}";
/** How long Link may go without an update and still be "in a map" (the pause menu, a cutscene, a load), ms */
export const IN_MAP_MS = 90000;

const BREAK = 0x1e;   // ({break} in a filled template: no setting has it, a text setting having no control character)
const FIELDS = ["location", "map", "age", "version", "build", "commit", "release", "break", "hearts", "max_hearts",
  "rupees", "skulltulas", "heart_pieces"];

// ---- UTF-8 ----

/** A string as its UTF-8 bytes (a lone surrogate as U+FFFD, as the host's conversion makes it) */
export function utf8(s: string): Bytes {
  const out: Bytes = [];
  for (let i = 0; i < s.length; i++) {
    let c = s.charCodeAt(i);
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
      const d = s.charCodeAt(i + 1);
      if (d >= 0xdc00 && d <= 0xdfff) {
        c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
        i++;
      } else c = 0xfffd;
    } else if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
    if (c < 0x80) out.push(c);
    else if (c < 0x800) out.push(0xc0 | c >> 6, 0x80 | (c & 63));
    else if (c < 0x10000) out.push(0xe0 | c >> 12, 0x80 | (c >> 6 & 63), 0x80 | (c & 63));
    else out.push(0xf0 | c >> 18, 0x80 | (c >> 12 & 63), 0x80 | (c >> 6 & 63), 0x80 | (c & 63));
  }
  return out;
}

/** Bytes as a string (a malformed sequence as U+FFFD: none is made here, every cut being at a whole letter) */
export function text(b: readonly number[]): string {
  let s = "";
  for (let i = 0; i < b.length;) {
    const c = b[i];
    const n = c < 0x80 ? 1 : c >= 0xf0 && c < 0xf8 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 0;
    let cp = n === 1 ? c : n === 2 ? c & 31 : n === 3 ? c & 15 : c & 7;
    let ok = n > 0 && i + n <= b.length;
    for (let k = 1; ok && k < n; k++) {
      if ((b[i + k] & 0xc0) !== 0x80) ok = false;
      else cp = cp << 6 | (b[i + k] & 63);
    }
    if (!ok) {
      s += "�";
      i++;
      continue;
    }
    s += String.fromCodePoint(cp);
    i += n;
  }
  return s;
}

const isAlnum = (c: number): boolean => (c >= 48 && c <= 57) || (c >= 65 && c <= 90) || (c >= 97 && c <= 122);
const isAlpha = (c: number): boolean => (c >= 65 && c <= 90) || (c >= 97 && c <= 122);
const isDigit = (c: number): boolean => c >= 48 && c <= 57;
const isXdigit = (c: number): boolean => isDigit(c) || (c >= 65 && c <= 70) || (c >= 97 && c <= 102);
const ascii = (s: string): Bytes => [...s].map((ch) => ch.charCodeAt(0));
const same = (b: readonly number[], at: number, s: readonly number[]): boolean =>
  s.length <= b.length - at && s.every((c, k) => b[at + k] === c);

/** (a cut that does not split a UTF-8 letter: back to the start of the letter at n) */
function utf8Cut(b: readonly number[], n: number): number {
  while (n && (b[n] & 0xc0) === 0x80) n--;
  return n;
}

// ---- the template ----

/** The field called name (bytes t[a..e)): its value's bytes ([] when unknown), null when no field has that name */
function field(f: Fields, t: Bytes, a: number, e: number): Bytes | null {
  const name = text(t.slice(a, e));
  const k = FIELDS.indexOf(name);
  if (k < 0) return null;
  if (name === "break") return [BREAK];
  const v = f[name];
  return v ? utf8(v) : [];
}

/** where the "}" that closes a {name|...} whose text starts at t[i] is, or n (host/discord_activity.c closing) */
function closing(t: Bytes, i: number, n: number, depth: number): number {
  while (i < n) {
    if (t[i] === 123) {   // {
      if (i + 1 < n && t[i + 1] === 123) {
        i += 2;
        continue;
      }
      const at = i + 1 + (i + 1 < n && t[i + 1] === 33 ? 1 : 0);   // ({!name|...}: its name after the !)
      let e = at;
      while (e < n && (isAlnum(t[e]) || t[e] === 95)) e++;
      if (e > at && e < n && t[e] === 125 && at === i + 1) {
        i = e + 1;
        continue;
      }
      if (e > at && e < n && t[e] === 124) {
        const end = closing(t, e + 1, n, depth + 1);
        if (end >= n) return n;
        i = end + 1;
        continue;
      }
      i++;
      continue;
    }
    if (t[i] === 125) return i;
    i++;
  }
  return n;
}

const FILL_CAP = 1200;   // (the C's buffer: 1,199 bytes at most)

function add(buf: Bytes, s: readonly number[]): void {
  for (let k = 0; k < s.length && buf.length + 1 < FILL_CAP; k++) buf.push(s[k]);
}

/** t[0..n) filled into buf: {name} its value, {name|text} text when name's value is not empty, {{ and }} braces */
function fill(t: Bytes, from: number, n: number, f: Fields, buf: Bytes, depth: number): void {
  for (let i = from; i < n;) {
    if ((t[i] === 123 || t[i] === 125) && i + 1 < n && t[i + 1] === t[i]) {
      add(buf, [t[i]]);
      i += 2;
      continue;
    }
    if (t[i] === 123) {
      const negate = i + 1 < n && t[i + 1] === 33;
      const at = i + 1 + (negate ? 1 : 0);
      let e = at;
      while (e < n && (isAlnum(t[e]) || t[e] === 95)) e++;
      const value = e < n && (t[e] === 125 || t[e] === 124) ? field(f, t, at, e) : null;
      if (value && t[e] === 125 && !negate) {
        add(buf, value);
        i = e + 1;
        continue;
      }
      if (value && t[e] === 124) {
        const end = closing(t, e + 1, n, depth + 1);
        if (end < n) {
          if ((value.length !== 0) !== negate && depth < 8) fill(t, e + 1, end, f, buf, depth + 1);
          i = end + 1;
          continue;
        }
      }
    }
    add(buf, [t[i]]);
    i++;
  }
}

/** One line, bytes s, cleaned and cut (host/discord_activity.c tidy): its bytes */
function tidy(s: Bytes): Bytes {
  const buf: Bytes = [];
  for (let r = 0; r < s.length && buf.length + 1 < 600;) {   // ("[]", "()" and "[ ]" go, runs of spaces become one)
    const open = s[r];
    if (open === 91 || open === 40) {
      let q = r + 1;
      while (q < s.length && s[q] === 32) q++;
      if (q < s.length && s[q] === (open === 91 ? 93 : 41)) {
        r = q + 1;
        continue;
      }
    }
    if ((s[r] === 32 || s[r] === 9) && buf.length && buf[buf.length - 1] === 32) {
      r++;
      continue;
    }
    buf.push(s[r] === 9 ? 32 : s[r]);
    r++;
  }
  let a = 0, b = buf.length;
  for (let again = true; again;) {   // (outer spaces, and a dash or a middle dot an empty part left at either end)
    again = false;
    while (a < b && buf[a] === 32) a++;
    while (b > a && buf[b - 1] === 32) b--;
    if (b - a >= 2 && buf[b - 1] === 45 && buf[b - 2] === 32) b -= 2, again = true;
    if (b - a >= 2 && buf[a] === 45 && buf[a + 1] === 32) a += 2, again = true;
    if (b - a === 1 && buf[a] === 45) b = a;
    if (b - a >= 3 && buf[b - 2] === 0xc2 && buf[b - 1] === 0xb7 && buf[b - 3] === 32) b -= 3, again = true;
    if (b - a >= 3 && buf[a] === 0xc2 && buf[a + 1] === 0xb7 && buf[a + 2] === 32) a += 3, again = true;
    if (b - a === 2 && buf[a] === 0xc2 && buf[a + 1] === 0xb7) b = a;
  }
  const line = buf.slice(a, b);
  let len = line.length;
  if (len > 128) len = utf8Cut(line, 128);
  const out = line.slice(0, len);
  while (out.length && out[out.length - 1] === 32) out.pop();
  return out;
}

/**
 * A template filled in as the status's two lines: [first, second] (second "" when there is no {break}). Each line
 * cleaned of what empty parts leave, cut to Discord's 128 bytes at a whole letter.
 * @param template  null as ""
 * @param fields  location, map, age, version, build, commit, release, hearts, max_hearts, rupees, skulltulas,
 *   heart_pieces: "" or null when not known
 */
export function lines(template: string | null, fields: Fields): [string, string] {
  const t = utf8(template ?? "");
  const buf: Bytes = [];
  fill(t, 0, t.length, fields, buf, 0);
  const brk = buf.indexOf(BREAK);
  if (brk < 0) return [text(tidy(buf)), ""];
  const rest = buf.slice(brk + 1).map((c) => (c === BREAK ? 32 : c));   // (a second {break}: a space)
  return [text(tidy(buf.slice(0, brk))), text(tidy(rest))];
}

// ---- the parts ----

/** Life in quarter hearts as hearts, in plain digits: 12 "3", 11 "2.75", 2 "0.5"; "" for a negative or none */
export function heartsText(quarters: number | null | undefined): string {
  if (quarters === null || quarters === undefined || quarters < 0) return "";
  return String(Math.trunc(quarters / 4)) + ["", ".25", ".5", ".75"][quarters % 4];
}

const CAP = 63;   // (each of the version's parts: the C's 64-byte buffers)
const capped = (b: Bytes): string => text(b.slice(0, CAP));   // (snprintf's cut: whole bytes, as the C made it)

/** (a pre-release's name made readable: "rc.7" "RC7", "beta.2" "Beta 2", "nightly-70" "N70") */
function prettyBuild(s: Bytes): Bytes {
  const word: Bytes = [], num: Bytes = [];
  let i = 0;
  while (i < s.length && isAlpha(s[i]) && word.length + 1 < 32) word.push(s[i++]);
  while (i < s.length && (s[i] === 46 || s[i] === 45 || s[i] === 95)) i++;
  while (i < s.length && isDigit(s[i]) && num.length + 1 < 32) num.push(s[i++]);
  if (!word.length || i !== s.length) return s.slice();
  const w = word.length;
  const up = (c: number): number => (c >= 97 && c <= 122 ? c - 32 : c);
  const low = (c: number): number => (c >= 65 && c <= 90 ? c + 32 : c);
  const shaped = word.map((c, k) => (w <= 2 ? up(c) : k ? low(c) : up(c)));
  if (num.length && text(shaped) === "Nightly") return [78, ...num];
  return [...shaped, ...(num.length && w > 2 ? [32] : []), ...num];
}

function isHex(s: Bytes, from: number, to: number): boolean {
  if (to <= from) return false;
  for (let i = from; i < to; i++)
    if (!isXdigit(s[i])) return false;
  return true;
}

/**
 * Longshot's version (longshot.version.longshot, git describe's: "v3.0.0-rc.7-25-g7a029028-dirty") in parts: version
 * "v3.0.0", build "RC7" (rc.7 and rc7 alike; "beta.2" "Beta 2"; none on a release), commit "25-g7a029028-dirty" (none on
 * the release's own commit), release the whole before " (source". A name that is not v<numbers>: all of it the version
 * (a nightly, "nightly-486-09a20cd6": build "N486", commit "09a20cd6"), or a bare hash the commit.
 */
export function versionParts(raw: string | null | undefined): VersionParts {
  const out: VersionParts = { version: "", build: "", commit: "", release: "" };
  if (raw === null || raw === undefined) return out;
  const all = utf8(raw);
  let cut = all.findIndex((c) => c === 32 || c === 43);   // ("v3.0.0-rc.7 (source ...)": the release alone)
  if (cut < 0) cut = all.length;
  let s = all.slice(0, cut);
  if (s.length > CAP) s = s.slice(0, CAP);   // (snprintf into 64 bytes: the C's cut, whole bytes)
  out.release = text(s);
  let n = s.length;
  let dirty = false;
  if (n >= 6 && same(s, n - 6, ascii("-dirty"))) dirty = true, n -= 6;
  let tail = n;
  {
    let g = n;
    while (g && s[g - 1] !== 45) g--;   // (the last part)
    if (g >= 2 && s[g] === 103 && isHex(s, g + 1, n)) {
      let c = g - 1;
      while (c && s[c - 1] !== 45) c--;   // (the count before it)
      let digits = c < g - 1;
      for (let k = c; k < g - 1; k++) digits = digits && isDigit(s[k]);
      if (c >= 2 && digits) tail = c - 1;
    }
  }
  const dirtyTag = dirty ? ascii("-dirty") : [];
  let commit: Bytes = [];
  if (tail < n) commit = [...s.slice(tail + 1, n), ...dirtyTag];
  else if (dirty) commit = ascii("dirty");
  n = tail;
  let v = 0;
  if (v < n && s[v] === 118) v++;
  const digitsAt = v;
  while (v < n && (isDigit(s[v]) || s[v] === 46)) v++;
  let version: Bytes = [], build: Bytes = [];
  if (v > digitsAt && isDigit(s[digitsAt]) && s.slice(digitsAt, v).includes(46)) {
    version = [...(s[0] === 118 ? [] : [118]), ...s.slice(0, v)];
    if (v < n && s[v] === 45) build = prettyBuild(s.slice(v + 1, n));
    else if (v < n) build = s.slice(v, n);
  } else if (!commit.length && isHex(s, 0, n) && n >= 7) {
    commit = [...s.slice(0, n), ...dirtyTag];   // (a bare hash: a checkout with no tag)
  } else {
    // ("nightly-70": a name and a number, made readable, as the build; a nightly's own name, "nightly-486-09a20cd6",
    // has its commit after the number; anything else as it is, the version)
    let dash = 0;
    while (dash < n && s[dash] !== 45) dash++;
    let end = n;
    if (dash < n) {
      let d2 = dash + 1;
      while (d2 < n && s[d2] !== 45) d2++;
      if (!commit.length && d2 + 8 <= n && isHex(s, d2 + 1, n)) end = d2;
    }
    let named = dash > 0 && dash + 1 < end;
    for (let k = 0; k < dash && named; k++) named = isAlpha(s[k]);
    for (let k = dash + 1; k < end && named; k++) named = isDigit(s[k]);
    if (named) {
      build = prettyBuild(s.slice(0, end));
      if (end < n) commit = [...s.slice(end + 1, n), ...dirtyTag];
    } else {
      version = s.slice(0, n);
    }
  }
  out.version = capped(version), out.build = capped(build), out.commit = capped(commit);
  return out;
}

// ---- the place ----

// The place a map of the game is, in English. The game names its maps in its data with the age, a changed state or
// Master Quest as a suffix (_Child, _Adult, _Alternative, _MQ): the suffixes are taken off and the rest looked up; a few
// places are named by the age (the market's ruins). The bosses' rooms and the fights inside a dungeon are maps of their
// own (GohmaStage): they get the fight's name. The names are the places' usual English ones.
const AREAS = new Map<string, string>([
  // (exact names first: a place named by the age or state)
  ["Market_Adult", "Market Ruins"], ["KakarikoVillage_Adult_Alternative", "Kakariko Village"],
  ["ZoraDomain_Adult_Alternative", "Zora's Domain (frozen)"],
  // places
  ["KokiriForest", "Kokiri Forest"], ["LostWood", "Lost Woods"], ["SacredForestMeadow", "Sacred Forest Meadow"],
  ["HyruleField", "Hyrule Field"], ["Market", "Hyrule Market"], ["HyruleCastle", "Hyrule Castle"],
  ["GanonCastle", "Ganon's Castle"], ["KakarikoVillage", "Kakariko Village"], ["Graveyard", "Kakariko Graveyard"],
  ["DeathMountainTrail", "Death Mountain Trail"], ["DeathMountainCrater", "Death Mountain Crater"],
  ["GoronCity", "Goron City"], ["ZoraRiver", "Zora's River"], ["ZoraDomain", "Zora's Domain"],
  ["ZoraFountain", "Zora's Fountain"], ["GerudoValley", "Gerudo Valley"], ["GerudoFortress", "Gerudo's Fortress"],
  ["HountedWasteland", "Haunted Wasteland"],   // (the game's spelling)
  ["DesertColossus", "Desert Colossus"], ["SageRoom", "Chamber of Sages"],
  // dungeons
  ["InsideTheDekuTree", "Inside the Deku Tree"], ["DodongoCavern", "Dodongo's Cavern"],
  ["InsideJabuJabuBelly", "Inside Jabu-Jabu's Belly"], ["ForestTemple", "Forest Temple"], ["FireTemple", "Fire Temple"],
  ["WaterTemple", "Water Temple"], ["ShadowTemple", "Shadow Temple"], ["SpiritTemple", "Spirit Temple"],
  ["BottomOfTheWell", "Bottom of the Well"], ["IceCavern", "Ice Cavern"],
  ["GerudoTrainingGround", "Gerudo Training Ground"], ["InsideGanonCastle", "Inside Ganon's Castle"],
  ["CrumblingGanonCastle", "Escaping Ganon's Castle"],
  // the bosses' rooms
  ["GohmaStage", "Fighting Queen Gohma"], ["DodongoStage", "Fighting King Dodongo"], ["BarinadeStage", "Fighting Barinade"],
  ["PhantomGanonStage", "Fighting Phantom Ganon"], ["VolvagiaStage", "Fighting Volvagia"],
  ["MorphaStage", "Fighting Morpha"], ["BongoBongoStage", "Fighting Bongo Bongo"], ["TwinrovaStage", "Fighting Twinrova"],
  ["GanondorfStage", "Fighting Ganondorf"], ["GanonStage", "Fighting Ganon"], ["FinalBattleField", "The Final Battle"],
  // the fights inside a dungeon
  ["BigOctoStage", "Fighting Big Octo"], ["DarkLinkStage", "Fighting Dark Link"], ["DeadHandStage", "Fighting Dead Hand"],
  ["DinolfosStage", "Fighting Dinolfos"], ["FlareDancerStage", "Fighting Flare Dancer"],
  ["GerudoThiefStage", "Fighting the Gerudo"], ["IronKnuckleBlackStage", "Fighting an Iron Knuckle"],
  ["IronKnuckleWhiteStage", "Fighting an Iron Knuckle"], ["LizalfosStage", "Fighting Lizalfos"], ["MegStage", "Fighting Meg"],
  ["NaboruStage", "Fighting Nabooru"], ["StalfosStage", "Fighting Stalfos"], ["StalfosWeakStage", "Fighting Stalfos"],
  ["WolfosStage", "Fighting Wolfos"], ["WolfosWhiteStage", "Fighting White Wolfos"],
  // the rest
  ["BossRushIntervalRoom", "Boss Rush"], ["EnemyMuseum", "Enemy Museum"], ["Demo_ShootingLocation_Tapestry_ED", "The Ending"],
]);

/**
 * The place a map is (the game's own name, game.state().map: "KakarikoVillage_Adult"), in English ("Kakariko Village").
 * A map the table does not know is spelt out from its name ("SomeNewPlace_Child": "Some New Place"). "" for none.
 */
export function areaName(map: string | null | undefined): string {
  if (!map) return "";
  let key = utf8(map);
  if (key.length > 95) key = key.slice(0, 95);   // (the C's 96-byte key)
  const strip = (suffix: string): boolean => {
    const m = suffix.length;
    if (key.length <= m || !same(key, key.length - m, ascii(suffix))) return false;
    key = key.slice(0, key.length - m);
    return true;
  };
  const mq = strip("_MQ");   // (Master Quest's: the same place)
  let name = AREAS.get(text(key));
  if (name === undefined) {
    strip("_Alternative");
    if ((name = AREAS.get(text(key))) === undefined && (strip("_Child") || strip("_Adult"))) name = AREAS.get(text(key));
  }
  if (name !== undefined) return name + (mq ? " (Master Quest)" : "");
  // (not in the table: its name spelt out, a space before each capital that follows a small letter, _ as a space)
  const out: Bytes = [];
  for (let p = 0; p < key.length && out.length + 2 < 128; p++) {
    const c = key[p] === 95 ? 32 : key[p];
    if (p > 0 && c >= 65 && c <= 90 && key[p - 1] >= 97 && key[p - 1] <= 122 && out.length + 3 < 128) out.push(32);
    if (!(c === 32 && out.length && out[out.length - 1] === 32)) out.push(c);
  }
  while (out.length && out[out.length - 1] === 32) out.pop();
  return text(out);
}

// ---- the status ----

/** The activity for what the game is doing now. */
export function activity(now: Now): Activity {
  const v = versionParts(now.version);
  const known = (x: number | null | undefined): x is number => x !== null && x !== undefined && x >= 0;
  const inMap = !!(now.inMap && now.map);
  const f: Record<string, string | null> = {
    location: inMap ? areaName(now.map) : "", map: inMap ? now.map : "",
    age: inMap && now.age ? (now.age === "child" ? "Child" : "Adult") : "",
    version: v.version, build: v.build, commit: v.commit, release: v.release,
    hearts: "", max_hearts: "", rupees: "", skulltulas: "", heart_pieces: "",
  };
  if (inMap) {
    if (known(now.life) && known(now.maxLife) && now.maxLife > 0)
      f.hearts = heartsText(now.life), f.max_hearts = heartsText(now.maxLife);
    if (known(now.rupees)) f.rupees = String(now.rupees);
    if (known(now.skulltulas)) f.skulltulas = String(now.skulltulas);
    if (known(now.heartPieces)) f.heart_pieces = String(now.heartPieces);
  }
  const o = now.options;
  const [details, state] = lines(o.text ?? DEFAULT_TEXT, f);
  const [largeText] = lines(o.imageText ?? DEFAULT_IMAGE_TEXT, f);
  return { details, state, largeImage: o.image ?? DEFAULT_IMAGE, largeText, startTimestamp: o.gameStarted };
}
