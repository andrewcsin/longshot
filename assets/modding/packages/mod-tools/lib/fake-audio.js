// The fake game's longshot/audio: what host/modapi/audio.c and audio_mix.c do in the game, against a fake clock. Nothing is
// heard: every play is recorded, and a voice lasts its sound's length (read from the file's header) at its pitch.
//
// What a test does with it (docs/modding/audio.md shows it in full):
//
//   game.audio.plays        // every voice the mod started: { frame, sound, volume, pan, pitch, loop, at, actor, effects }
//   game.audio.voices       // the voices playing now: { sound, volume, pan, pitch, loop, gain, side, waiting, stream, effects }
//   game.audio.sounds       // the mod's sounds: { path, state, duration, failure, stream }
//   game.audio.setSoundVolume(50)   // the mod's Sound volume row in the Mods tab, 0 to 100 (100 until set)
//   game.audio.groups       // the game's groups as the mods set them now: { music, effects, voices }, each 0 to 1
//   game.audio.ducks        // the mod's ducks standing: { gain, attack, release }
//   game.audio.allowGroups()   // the game's groups as a build that knows them (Preview: absent until then, has() false)
//
// A file is decoded at the end of the frame it was loaded in (the game's decoding thread is that quick for a short sound),
// so state() is "loading" in the frame of load() and "ready" (or "failed") from the next. A streamed sound
// (load's { stream: true }) is checked then, and counts its file's bytes, not its decoded length. The limits and the
// messages are the host's.

import fs from "node:fs";
import path from "node:path";
import { ApiError } from "./services.js";

export const SOUNDS_PER_MOD = 64;
export const VOICES_PER_MOD = 32;
export const BYTES_PER_MOD = 32 << 20;
export const FILE_MAX = 16 << 20;
export const STREAM_FILE_MAX = 32 << 20;
export const STREAMS_PER_MOD = 8;
const RATE_MIN = 8000, RATE_MAX = 192000;

const what = (name) => `longshot/audio ${name}`;

/** A WAV or Ogg Vorbis file's frames, channels and rate from its headers, as host/modapi/audio_mix.c reads them: or why not */
export function soundInfo(bytes, stream = false) {
  const b = Buffer.from(bytes);
  if (!stream && b.length > FILE_MAX)
    return { why: `the file is over ${FILE_MAX >> 20} MB` };
  if (stream && !(b.length >= 4 && b.toString("latin1", 0, 4) === "OggS"))
    return { why: "a streamed sound is an Ogg Vorbis file (OggS)" };
  if (b.length >= 12 && b.toString("latin1", 0, 4) === "RIFF") {
    if (b.toString("latin1", 8, 12) !== "WAVE")
      return { why: "not a WAV file (no WAVE header)" };
    let fmt = null, data = null;
    for (let at = 12; at + 8 <= b.length;) {
      const id = b.toString("latin1", at, at + 4), n = b.readUInt32LE(at + 4), body = at + 8;
      const have = Math.min(n, b.length - body);
      if (id === "fmt " && !fmt) fmt = { at: body, len: have };
      else if (id === "data" && !data) data = { at: body, len: have };
      if (n > b.length - body) break;
      at = body + n + (n & 1);
    }
    if (!fmt || fmt.len < 16) return { why: "a WAV file with no format chunk" };
    if (!data) return { why: "a WAV file with no data chunk" };
    let tag = b.readUInt16LE(fmt.at);
    const channels = b.readUInt16LE(fmt.at + 2), rate = b.readUInt32LE(fmt.at + 4), align = b.readUInt16LE(fmt.at + 12);
    const bits = b.readUInt16LE(fmt.at + 14);
    if (tag === 0xfffe) {
      if (fmt.len < 40) return { why: "a WAV file whose extensible format chunk is cut short" };
      tag = b.readUInt16LE(fmt.at + 24);
    }
    if (tag !== 1 && tag !== 3)
      return { why: `a WAV file of format ${tag}: only PCM (1) and 32-bit float (3) are read (not ADPCM, not mp3)` };
    if (tag === 3 ? bits !== 32 : ![8, 16, 24, 32].includes(bits))
      return { why: `a WAV file of ${bits}-bit ${tag === 3 ? "float" : "PCM"} samples: 8, 16, 24 or 32-bit PCM, or 32-bit float` };
    if (channels < 1 || channels > 8) return { why: `a WAV file of ${channels} channels: 1 to 8` };
    if (rate < RATE_MIN || rate > RATE_MAX) return { why: `a WAV file at ${rate} Hz: ${RATE_MIN} to ${RATE_MAX}` };
    if (align !== (bits / 8) * channels) return { why: `a WAV file whose block align (${align}) is not its frame's size` };
    const frames = Math.floor(data.len / align);
    if (frames <= 0) return { why: "a WAV file with no samples" };
    return { frames, channels: Math.min(channels, 2), rate };
  }
  if (b.length >= 4 && b.toString("latin1", 0, 4) === "OggS") {
    // (the identification header: the first page's packet, 0x01 "vorbis", version, channels, rate)
    const segs = b.length > 26 ? b[26] : 0, start = 27 + segs;
    if (b.length < start + 16 || b[start] !== 1 || b.toString("latin1", start + 1, start + 7) !== "vorbis")
      return { why: "not an Ogg Vorbis file it can read (stb_vorbis error 34)" };
    const channels = b[start + 11], rate = b.readUInt32LE(start + 12);
    if (channels < 1 || rate < RATE_MIN || rate > RATE_MAX)
      return { why: `an Ogg Vorbis file of ${channels} channels at ${rate} Hz: 1 or more channels, ${RATE_MIN} to ${RATE_MAX} Hz` };
    const last = b.lastIndexOf("OggS", b.length - 1, "latin1");
    const granule = last >= 0 && last + 14 <= b.length ? Number(b.readBigUInt64LE(last + 6)) : 0;
    if (!(granule > 0))   // (streamed, its length is what its last page says: none, and it plays to its end)
      return stream ? { frames: 0, channels: Math.min(channels, 2), rate } : { why: "an Ogg Vorbis file with no samples (stb_vorbis error 0)" };
    return { frames: granule, channels: Math.min(channels, 2), rate };
  }
  return { why: "neither a WAV file (RIFF) nor an Ogg Vorbis file (OggS)" };
}

/** A path a mod's sound may have (host/modapi/audio.c path_ok): the message when it may not */
function pathProblem(p) {
  if (p.length === 0 || Buffer.byteLength(p) > 255)
    return "path is a file of the mod's folder, 1 to 255 bytes: \"sounds/chime.ogg\"";
  if (p.includes("\0") || p.includes("\\") || p.includes(":") || p.startsWith("/"))
    return `path "${p}" is not relative to the mod's folder with '/' between folders`;
  if (p.split("/").some((x) => x === "" || x === "." || x === ".."))
    return `path "${p}" has an empty, "." or ".." part: name a file inside the mod's folder`;
  if (!(p.length >= 5 && [".wav", ".ogg"].includes(p.slice(-4).toLowerCase())))
    return `path "${p}" is not a .wav or .ogg file`;
  return null;
}

/** A voice's effects checked as host/modapi/audio.c effects_ok checks them: { lowpass, reverb: { room, wet } } with the
 *  defaults filled in (lowpass null for none, reverb null for none), or bad(message) */
function effectsOf(e, at, bad) {
  const out = { lowpass: null, reverb: null };
  if (e.lowpass !== undefined) {
    if (!(e.lowpass >= 20 && e.lowpass <= 20000)) bad(`${at}.lowpass is from 20 to 20000 Hz, given ${e.lowpass}`);
    out.lowpass = e.lowpass;
  }
  if (e.reverb !== undefined) {
    const room = e.reverb.room ?? 0.5, wet = e.reverb.wet ?? 0.3;
    if (!(room >= 0 && room <= 1)) bad(`${at}.reverb.room is from 0 to 1, given ${room}`);
    if (!(wet >= 0 && wet <= 1)) bad(`${at}.reverb.wet is from 0 to 1, given ${wet}`);
    out.reverb = { room, wet };
  }
  return out;
}

/** Where a sound at `at` is heard from a camera (host/modapi/audio_mix.c modaudio_spatial, the same sums) */
export function spatial(eye, target, at, near, far) {
  const d = [at.x - eye.x, at.y - eye.y, at.z - eye.z];
  const dist = Math.hypot(...d);
  let g = dist <= near ? 1 : near / dist;
  const fadeFrom = far - (far - near) * 0.25;
  if (dist >= far) g = 0;
  else if (dist > fadeFrom) g *= (far - dist) / (far - fadeFrom);
  let rx = -(target.z - eye.z), rz = target.x - eye.x;
  const rl = Math.hypot(rx, rz);
  if (!(rl > 1e-9) || !(dist > 1e-6))
    return { gain: g, side: 0 };
  rx /= rl, rz /= rl;
  return { gain: g, side: Math.max(-1, Math.min(1, (d[0] * rx + d[2] * rz) / dist)) };
}

export class FakeAudio {
  constructor(game) {
    this._game = game;
    this._sounds = new Map();   // id -> { path, state, frames, rate, channels, bytes, failure, loadedAt, live }
    this._voices = new Map();   // id -> { sound, volume, pan, pitch, loop, elapsed, place, gain, side, ended }
    this._nextSound = 1;
    this._nextVoice = 1;
    this._soundVolume = 100;
    /** Every voice the mod started: { frame, sound, volume, pan, pitch, loop, at, actor }. */
    this.plays = [];
    // (the game's groups, host/modapi/audio_groups.c: each { cur, want, step a second }, the ducks' gain on the music)
    this._groups = { music: { cur: 1, want: 1, step: 0 }, effects: { cur: 1, want: 1, step: 0 }, voices: { cur: 1, want: 1, step: 0 } };
    this._duckGain = { cur: 1, want: 1, step: 0 };
    this._ducks = new Map();   // id -> { gain, attack, release }
    this._nextDuck = 1;
    // (Preview: which sub mix is which group is not known until a run, so the game's has() is false: absent here too)
    game.removed.add("audio.setGroupVolume");
    game.removed.add("audio.duck");
  }

  /** The game's groups as a later build that knows its sub mixes would have them (has("audio.duck") true). */
  allowGroups() {
    this._game.removed.delete("audio.setGroupVolume");
    this._game.removed.delete("audio.duck");
    return this._game;
  }

  /** The game's groups now: { music, effects, voices }, each 0 to 1, the music's with the ducks in it */
  get groups() {
    const r = (x) => Math.round(x * 1e6) / 1e6;
    return { music: r(this._groups.music.cur * this._duckGain.cur), effects: r(this._groups.effects.cur),
      voices: r(this._groups.voices.cur) };
  }

  /** The mod's ducks standing: { gain, attack, release } */
  get ducks() {
    return [...this._ducks.values()].map((d) => ({ ...d }));
  }

  // ---- what a test reads and scripts ----

  /** The voices playing now (or waiting for their sound), oldest first. gain and side are a placed voice's, from the camera */
  get voices() {
    return [...this._voices.values()].filter((v) => !v.ended).map((v) => ({ sound: this._sounds.get(v.sound)?.path ?? null,
      volume: v.volume, pan: v.pan, pitch: v.pitch, loop: v.loop, gain: v.gain, side: v.side,
      waiting: this._sounds.get(v.sound)?.state === "loading", stream: this._sounds.get(v.sound)?.stream === true,
      effects: v.effects }));
  }

  /** The mod's sounds that are not released: { path, state, duration, failure, stream } */
  get sounds() {
    return [...this._sounds.values()].filter((s) => s.live).map((s) => ({ path: s.path, state: s.state,
      duration: s.state === "ready" && s.frames > 0 ? s.frames / s.rate : null, failure: s.failure, stream: s.stream }));
  }

  /** The mod's Sound volume, its row in the Mods tab: 0 to 100 in steps of 5 (100 until set) */
  setSoundVolume(percent) {
    if (!(Number.isInteger(percent) && percent >= 0 && percent <= 100 && percent % 5 === 0))
      throw new Error("setSoundVolume: 0 to 100, in steps of 5 (the Mods tab's slider)");
    this._soundVolume = percent;
    return this._game;
  }

  /** The Sound volume as the gain the mod's voices get (the Audio tab's curve: 50% is a quarter) */
  get soundGain() {
    return (this._soundVolume / 100) ** 2;
  }

  // ---- the services (lib/services.js) ----

  _held() {
    return [...this._sounds.values()].filter((s) => s.live);
  }

  _load(p, options = {}) {
    const problem = pathProblem(p);
    if (problem)
      throw new ApiError("ArgumentError", `${what("load()")}: ${problem}`);
    const stream = options.stream === true;
    if (stream && !p.toLowerCase().endsWith(".ogg"))
      throw new ApiError("ArgumentError", `${what("load()")}: path "${p}": a streamed sound is an Ogg Vorbis file (.ogg)`);
    if (this._held().length >= SOUNDS_PER_MOD)
      throw new ApiError("LimitError", `${what("load()")}: a mod holds at most ${SOUNDS_PER_MOD} sounds at once: release one first`);
    const id = this._nextSound++;
    this._sounds.set(id, { path: p, state: "loading", frames: 0, rate: 0, channels: 0, bytes: 0, failure: "",
      loadedAt: this._game.frame, live: true, stream });
    return id;
  }

  _sound(id, name) {
    const s = this._sounds.get(id);
    if (!s || !s.live)
      throw new ApiError("StaleHandleError", `Sound.${name}(): the sound was released`);
    return s;
  }

  _state(id) { return this._sound(id, "state").state; }
  _failure(id) { return this._sound(id, "failure").failure; }
  _duration(id) {
    const s = this._sound(id, "duration");
    return s.state === "ready" && s.frames > 0 ? s.frames / s.rate : null;
  }

  _release(id) {
    const s = this._sounds.get(id);
    if (!s || !s.live)
      return;
    s.live = false;
    for (const v of this._voices.values())
      if (v.sound === id)
        v.ended = true;
  }

  _play(soundWire, options, place) {
    const name = place === null ? "play()" : place.actor ? "playOn()" : "playAt()";
    const id = soundWire.id;
    const s = this._sounds.get(id);
    if (!s || !s.live)
      throw new ApiError("StaleHandleError", `${what(name)}: the sound was released`);
    const o = { volume: options.volume ?? 1, pan: options.pan ?? 0, pitch: options.pitch ?? 1, loop: options.loop === true };
    const bad = (m) => {
      throw new ApiError("ArgumentError", `${what(name)}: ${m}`);
    };
    if (!(o.volume >= 0 && o.volume <= 2)) bad(`options.volume is from 0 to 2, given ${o.volume}`);
    if (!(o.pan >= -1 && o.pan <= 1)) bad(`options.pan is from -1 to 1, given ${o.pan}`);
    if (!(o.pitch >= 0.25 && o.pitch <= 4)) bad(`options.pitch is from 0.25 to 4, given ${o.pitch}`);
    const effects = options.effects === undefined ? null : effectsOf(options.effects, "options.effects", bad);
    let near = 2, far = 50;
    if (place !== null) {
      near = options.near ?? 2, far = options.far ?? 50;
      if (!(near >= 0.1 && near <= 1000)) bad(`options.near is from 0.1 to 1000 metres, given ${near}`);
      if (!(far > near && far <= 10000)) bad(`options.far is more than near (${near}) and at most 10000 metres, given ${far}`);
      if (place.at && [place.at.x, place.at.y, place.at.z].some((c) => !(Math.abs(c) <= 100000)))
        bad("the position is more than 100000 m from the world's origin");
    }
    const vid = this._nextVoice++;
    let actorKey = null;
    if (place?.actor) {
      const a = this._game._actorList.find((x) => x.id === place.actor.id && x.generation === place.actor.generation);
      actorKey = a ? a.key : null;
    }
    this.plays.push({ frame: this._game.frame, sound: s.path, ...o, at: place?.at ? { ...place.at } : null, actor: actorKey,
      effects });
    if (s.state === "failed") {
      this._voices.set(vid, { sound: id, ...o, elapsed: 0, place: null, gain: 1, side: 0, ended: true, effects });
      return vid;
    }
    if (this._living().length >= VOICES_PER_MOD)
      throw new ApiError("LimitError", `${what(name)}: a mod plays at most ${VOICES_PER_MOD} voices at once: stop one first`);
    if (s.stream && this._living().filter((v) => this._sounds.get(v.sound)?.stream).length >= STREAMS_PER_MOD)
      throw new ApiError("LimitError",
        `${what(name)}: a mod plays at most ${STREAMS_PER_MOD} voices of streamed sounds at once: stop one first`);
    const v = { sound: id, ...o, elapsed: 0, gain: 1, side: 0, ended: false, effects,
      place: place === null ? null : { at: place.at ? { ...place.at } : null, actor: place.actor ?? null, near, far } };
    this._voices.set(vid, v);
    this._placeNow(v);
    return vid;
  }

  static _aim(g, want, seconds) {
    g.want = want;
    g.step = Math.abs(want - g.cur) / (seconds > 0 ? seconds : 240 / 48000);
  }

  _setGroupVolume(group, gain, options) {
    const fade = options.fade ?? 0;
    if (!(gain >= 0 && gain <= 1))
      throw new ApiError("ArgumentError", `${what("setGroupVolume()")}: gain is from 0 (silent) to 1 (as the game plays it), given ${gain}`);
    if (!(fade >= 0 && fade <= 30))
      throw new ApiError("ArgumentError", `${what("setGroupVolume()")}: options.fade is from 0 to 30 seconds, given ${fade}`);
    if (!this._groupsHeld) {
      this._game._claim("audio.groups", what("setGroupVolume()"));
      this._groupsHeld = true;
    }
    FakeAudio._aim(this._groups[group], gain, fade);
    if (Object.values(this._groups).every((g) => g.want === 1)) {   // (every group at 1 again: the claim given back)
      this._game._unclaim("audio.groups");
      this._groupsHeld = false;
    }
  }

  _duckWant() {
    return Math.min(1, ...[...this._ducks.values()].map((d) => d.gain));
  }

  _duck(options) {
    const gain = options.gain ?? 0.25, attack = options.attack ?? 0.1, release = options.release ?? 0.5;
    const bad = (m) => {
      throw new ApiError("ArgumentError", `${what("duck()")}: ${m}`);
    };
    if (!(gain >= 0 && gain <= 1)) bad(`options.gain is from 0 to 1, given ${gain}`);
    if (!(attack >= 0 && attack <= 30)) bad(`options.attack is from 0 to 30 seconds, given ${attack}`);
    if (!(release >= 0 && release <= 30)) bad(`options.release is from 0 to 30 seconds, given ${release}`);
    if (this._ducks.size >= 8)
      throw new ApiError("LimitError", `${what("duck()")}: a mod holds at most 8 ducks at once: release one first`);
    const id = this._nextDuck++;
    this._ducks.set(id, { gain, attack, release });
    const w = this._duckWant();
    if (w < this._duckGain.want)
      FakeAudio._aim(this._duckGain, w, attack);
    return id;
  }

  _unduck(id) {
    const d = this._ducks.get(id);
    if (!d)
      return;
    this._ducks.delete(id);
    const w = this._duckWant();
    if (w > this._duckGain.want)
      FakeAudio._aim(this._duckGain, w, d.release);
  }

  _living() {
    return [...this._voices.values()].filter((v) => !v.ended);
  }

  _voice(id) {
    const v = this._voices.get(id);
    return v && !v.ended ? v : null;
  }

  _playing(id) { return this._voice(id) !== null; }

  _stop(id) {
    const v = this._voice(id);
    if (v)
      v.ended = true;
  }

  _set(id, field, value, lo, hi) {
    if (!(value >= lo && value <= hi))
      throw new ApiError("ArgumentError", `Voice.set${field[0].toUpperCase()}${field.slice(1)}(): ${field} is from ${lo} to ${hi}, given ${value}`);
    const v = this._voice(id);
    if (!v)
      return false;
    v[field] = value;
    return true;
  }

  _setEffects(id, effects) {
    const e = effectsOf(effects, "effects", (m) => {
      throw new ApiError("ArgumentError", `Voice.setEffects(): ${m}`);
    });
    const v = this._voice(id);
    if (!v)
      return false;
    v.effects = e;
    return true;
  }

  _moveTo(id, position) {
    if ([position.x, position.y, position.z].some((c) => !(Math.abs(c) <= 100000)))
      throw new ApiError("ArgumentError", "Voice.moveTo(): the position is more than 100000 m from the world's origin");
    const v = this._voice(id);
    if (!v)
      return false;
    v.place = { at: { ...position }, actor: null, near: v.place?.near ?? 2, far: v.place?.far ?? 50 };
    this._placeNow(v);
    return true;
  }

  // ---- the frame (after update, as host/modapi/loader.c calls modrt_audio_frame) ----

  _placeNow(v) {
    if (!v.place)
      return;
    if (v.place.actor) {
      const a = this._game._actorList.find((x) => x.id === v.place.actor.id && x.generation === v.place.actor.generation);
      if (a && a.position)
        v.place.at = { ...a.position };
    }
    const view = this._game.camera.view;
    if (!view || !v.place.at)
      return;   // (no camera, or an actor with no place yet: where it was heard last)
    const { gain, side } = spatial(view.position, view.target, v.place.at, v.place.near, v.place.far);
    v.gain = gain, v.side = side;
  }

  _frame() {
    const dt = this._game.lastDt;
    for (const g of [...Object.values(this._groups), this._duckGain])   // (the groups' fades and the ducks, by the frame)
      g.cur = g.cur < g.want ? Math.min(g.want, g.cur + g.step * dt) : Math.max(g.want, g.cur - g.step * dt);
    for (const v of this._voices.values()) {
      if (v.ended)
        continue;
      const s = this._sounds.get(v.sound);
      if (!s || !s.live) {
        v.ended = true;
        continue;
      }
      if (s.state === "failed") {
        v.ended = true;
        continue;
      }
      if (s.state !== "ready")
        continue;
      v.elapsed += dt * v.pitch;
      if (!v.loop && s.frames > 0 && v.elapsed >= s.frames / s.rate)
        v.ended = true;
      else
        this._placeNow(v);
    }
    // (the decoding thread: the files loaded this frame, decoded by its end)
    for (const s of this._sounds.values()) {
      if (!s.live || s.state !== "loading")
        continue;
      const file = path.join(this._game.modDir, ...s.path.split("/"));
      let bytes = null, size0 = 0;
      try {
        const st = fs.lstatSync(file);
        size0 = st.size;
        if (st.isFile() && size0 <= (s.stream ? STREAM_FILE_MAX : Infinity))
          bytes = fs.readFileSync(file);
      } catch {
        bytes = null;
      }
      if (bytes === null) {
        s.state = "failed", s.failure = size0 > STREAM_FILE_MAX
          ? `${s.path} is larger than the ${STREAM_FILE_MAX} bytes a mod's file may be here`
          : `${s.path}: no such file in the mod's folder`;
        continue;
      }
      const info = soundInfo(bytes, s.stream);
      const used = this._held().reduce((n, x) => n + x.bytes, 0);
      // (a streamed sound holds its file, and decodes as it plays: 1.5 s of it for each voice, its ring)
      const size = info.why ? 0 : s.stream ? bytes.length : info.frames * info.channels * 2;
      if (info.why)
        s.state = "failed", s.failure = info.why;
      else if (s.stream && used + size > BYTES_PER_MOD)
        s.state = "failed", s.failure = `its file is ${size} bytes, more than the ${BYTES_PER_MOD - used} the mod has left of its ${BYTES_PER_MOD >> 20} MB`;
      else if (used + size > BYTES_PER_MOD)
        s.state = "failed", s.failure = `it decodes to ${size} bytes, more than the ${BYTES_PER_MOD - used} the mod has left of its ${BYTES_PER_MOD >> 20} MB`;
      else
        Object.assign(s, { state: "ready", frames: info.frames, rate: info.rate, channels: info.channels, bytes: size });
    }
  }

  _gone() {
    for (const id of [...this._ducks.keys()])
      this._unduck(id);
    if (this._groupsHeld) {
      for (const g of Object.values(this._groups))
        FakeAudio._aim(g, 1, 0.25);
      this._game._unclaim("audio.groups");
      this._groupsHeld = false;
    }
    for (const s of this._sounds.values())
      s.live = false;
    for (const v of this._voices.values())
      v.ended = true;
  }
}
