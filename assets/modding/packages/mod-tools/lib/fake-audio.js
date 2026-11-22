// The fake game's longshot/audio: what host/modapi/audio.c and audio_mix.c do in the game, against a fake clock. Nothing is
// heard: every play is recorded, and a voice lasts its sound's length (read from the file's header) at its pitch.
//
// What a test does with it (docs/modding/audio.md shows it in full):
//
//   game.audio.plays        // every voice the mod started: { frame, sound, volume, pan, pitch, loop, at, actor }
//   game.audio.voices       // the voices playing now: { sound, volume, pan, pitch, loop, gain, side, waiting }
//   game.audio.sounds       // the mod's sounds: { path, state, duration, failure }
//   game.audio.setSoundVolume(50)   // the mod's Sound volume row in the Mods tab, 0 to 100 (100 until set)
//
// A file is decoded at the end of the frame it was loaded in (the game's decoding thread is that quick for a short sound),
// so state() is "loading" in the frame of load() and "ready" (or "failed") from the next. The limits and the messages are
// the host's.

import fs from "node:fs";
import path from "node:path";
import { ApiError } from "./services.js";

export const SOUNDS_PER_MOD = 64;
export const VOICES_PER_MOD = 32;
export const BYTES_PER_MOD = 32 << 20;
export const FILE_MAX = 16 << 20;
const RATE_MIN = 8000, RATE_MAX = 192000;

const what = (name) => `longshot/audio ${name}`;

/** A WAV or Ogg Vorbis file's frames, channels and rate from its headers, as host/modapi/audio_mix.c reads them: or why not */
export function soundInfo(bytes) {
  const b = Buffer.from(bytes);
  if (b.length > FILE_MAX)
    return { why: `the file is over ${FILE_MAX >> 20} MB` };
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
    if (!(granule > 0)) return { why: "an Ogg Vorbis file with no samples (stb_vorbis error 0)" };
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
  }

  // ---- what a test reads and scripts ----

  /** The voices playing now (or waiting for their sound), oldest first. gain and side are a placed voice's, from the camera */
  get voices() {
    return [...this._voices.values()].filter((v) => !v.ended).map((v) => ({ sound: this._sounds.get(v.sound)?.path ?? null,
      volume: v.volume, pan: v.pan, pitch: v.pitch, loop: v.loop, gain: v.gain, side: v.side,
      waiting: this._sounds.get(v.sound)?.state === "loading" }));
  }

  /** The mod's sounds that are not released: { path, state, duration, failure } */
  get sounds() {
    return [...this._sounds.values()].filter((s) => s.live).map((s) => ({ path: s.path, state: s.state,
      duration: s.state === "ready" ? s.frames / s.rate : null, failure: s.failure }));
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

  _load(p) {
    const problem = pathProblem(p);
    if (problem)
      throw new ApiError("ArgumentError", `${what("load()")}: ${problem}`);
    if (this._held().length >= SOUNDS_PER_MOD)
      throw new ApiError("LimitError", `${what("load()")}: a mod holds at most ${SOUNDS_PER_MOD} sounds at once: release one first`);
    const id = this._nextSound++;
    this._sounds.set(id, { path: p, state: "loading", frames: 0, rate: 0, channels: 0, bytes: 0, failure: "",
      loadedAt: this._game.frame, live: true });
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
    return s.state === "ready" ? s.frames / s.rate : null;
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
    this.plays.push({ frame: this._game.frame, sound: s.path, ...o, at: place?.at ? { ...place.at } : null, actor: actorKey });
    if (s.state === "failed") {
      this._voices.set(vid, { sound: id, ...o, elapsed: 0, place: null, gain: 1, side: 0, ended: true });
      return vid;
    }
    if (this._living().length >= VOICES_PER_MOD)
      throw new ApiError("LimitError", `${what(name)}: a mod plays at most ${VOICES_PER_MOD} voices at once: stop one first`);
    const v = { sound: id, ...o, elapsed: 0, gain: 1, side: 0, ended: false,
      place: place === null ? null : { at: place.at ? { ...place.at } : null, actor: place.actor ?? null, near, far } };
    this._voices.set(vid, v);
    this._placeNow(v);
    return vid;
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
      if (!v.loop && v.elapsed >= s.frames / s.rate)
        v.ended = true;
      else
        this._placeNow(v);
    }
    // (the decoding thread: the files loaded this frame, decoded by its end)
    for (const s of this._sounds.values()) {
      if (!s.live || s.state !== "loading")
        continue;
      const file = path.join(this._game.modDir, ...s.path.split("/"));
      let bytes = null;
      try {
        const st = fs.lstatSync(file);
        if (st.isFile())
          bytes = fs.readFileSync(file);
      } catch {
        bytes = null;
      }
      if (bytes === null) {
        s.state = "failed", s.failure = `${s.path}: no such file in the mod's folder`;
        continue;
      }
      const info = soundInfo(bytes);
      const used = this._held().reduce((n, x) => n + x.bytes, 0);
      const size = info.why ? 0 : info.frames * info.channels * 2;
      if (info.why)
        s.state = "failed", s.failure = info.why;
      else if (used + size > BYTES_PER_MOD)
        s.state = "failed", s.failure = `it decodes to ${size} bytes, more than the ${BYTES_PER_MOD - used} the mod has left of its ${BYTES_PER_MOD >> 20} MB`;
      else
        Object.assign(s, { state: "ready", frames: info.frames, rate: info.rate, channels: info.channels, bytes: size });
    }
  }

  _gone() {
    for (const s of this._sounds.values())
      s.live = false;
    for (const v of this._voices.values())
      v.ended = true;
  }
}
