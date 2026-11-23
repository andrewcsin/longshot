//! The mods' sounds below the API (audio_mix.c, audio_groups.c; ported from untested C): their decoding, their voices
//! and the mods' bus, mixed into the game's output after the game's own mix; and the game's own sound groups as the
//! mods change them.
//!
//! Three threads touch it, under one lock held only for a few entries at a time (never across a decode or a file
//! read): the main thread (the API), the decoding thread (made at the first load, every mod's), and the host's mixer
//! thread ([`Mixer::mix`], [`Mixer::groups_frame`]). With no voice, a mix is one atomic load.
//!
//! WAV (PCM 8, 16, 24, 32 bits, 32-bit float, extensible) is decoded here; Ogg Vorbis by the host's decoder
//! ([`AudioDecode`]). Not ported: streaming (a `stream` sound is decoded whole, within the file limit).

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::mpsc::{Sender, channel};
use std::sync::{Arc, Mutex};

use super::host::AudioDecode;

/// The output's rate.
pub const RATE: u32 = 48_000;
/// Sounds a mod holds at once.
pub const SOUNDS_PER_MOD: usize = 64;
/// Voices a mod plays at once.
pub const VOICES_PER_MOD: usize = 32;
/// Memory a mod's decoded sounds hold.
pub const BYTES_PER_MOD: usize = 32 << 20;
/// One file's bytes.
pub const FILE_MAX: usize = 16 << 20;
/// Every mod's voices.
pub const VOICES: usize = 128;
/// The bus's limiter: the peak it holds the sum under.
pub const LIMIT: f32 = 0.98;
/// Mods with a reverb at once.
pub const REVERBS: usize = 8;
/// Ducks standing at once, every mod's.
pub const DUCKS: usize = 32;
/// Seconds a fade, an attack or a release may take.
pub const GROUP_FADE_MAX: f64 = 30.0;
/// The game's groups: music, effects, voices.
pub const GROUPS: usize = 3;

/// A decoded sound: interleaved stereo floats at [`RATE`].
#[derive(Debug, Clone, PartialEq)]
pub struct Pcm {
    /// The frames, interleaved left and right.
    pub samples: Arc<[f32]>,
}

impl Pcm {
    fn frames(&self) -> usize {
        self.samples.len() / 2
    }
}

fn le16(b: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(at..at + 2)?.try_into().ok()?))
}

fn le32(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(at..at + 4)?.try_into().ok()?))
}

/// A WAV file's samples, as stereo floats at [`RATE`] (more than 2 channels mixed down to 2; resampled linearly).
pub fn decode_wav(data: &[u8]) -> Result<Vec<f32>, String> {
    if data.get(0..4) != Some(b"RIFF") || data.get(8..12) != Some(b"WAVE") {
        return Err("not a WAV file".into());
    }
    let (mut fmt, mut body) = (None, None);
    let mut at = 12;
    while at + 8 <= data.len() {
        let id = &data[at..at + 4];
        let n = le32(data, at + 4).ok_or("a broken chunk")? as usize;
        let chunk = data.get(at + 8..(at + 8).saturating_add(n).min(data.len())).ok_or("a broken chunk")?;
        match id {
            b"fmt " => fmt = Some(chunk),
            b"data" => body = Some(chunk),
            _ => {}
        }
        at = at + 8 + n + (n & 1);
    }
    let fmt = fmt.ok_or("no fmt chunk")?;
    let body = body.ok_or("no data chunk")?;
    let mut tag = le16(fmt, 0).ok_or("a short fmt chunk")?;
    let channels = usize::from(le16(fmt, 2).ok_or("a short fmt chunk")?);
    let rate = le32(fmt, 4).ok_or("a short fmt chunk")?;
    let bits = le16(fmt, 14).ok_or("a short fmt chunk")?;
    if tag == 0xFFFE {
        tag = le16(fmt, 24).ok_or("a short extensible fmt chunk")?;
    }
    if channels == 0 || !(8000..=192_000).contains(&rate) {
        return Err(format!("{channels} channels at {rate} Hz"));
    }
    let width = usize::from(bits / 8);
    let read = |s: &[u8]| -> Option<f32> {
        Some(match (tag, bits) {
            (1, 8) => (f32::from(s[0]) - 128.0) / 128.0,
            (1, 16) => f32::from(i16::from_le_bytes([s[0], s[1]])) / 32768.0,
            (1, 24) => (i32::from_le_bytes([0, s[0], s[1], s[2]]) >> 8) as f32 / 8_388_608.0,
            (1, 32) => i32::from_le_bytes([s[0], s[1], s[2], s[3]]) as f32 / 2_147_483_648.0,
            (3, 32) => f32::from_le_bytes([s[0], s[1], s[2], s[3]]),
            _ => return None,
        })
    };
    if width == 0 || read(&[0; 4]).is_none() {
        return Err(format!("a WAV of format {tag} and {bits} bits, which no mod's sound is"));
    }
    let frames = body.len() / (width * channels);
    let mut stereo = Vec::with_capacity(frames * 2);
    for f in 0..frames {
        let s = |c: usize| read(&body[(f * channels + c) * width..]).unwrap_or(0.0);
        let (l, r) = if channels == 1 {
            (s(0), s(0))
        } else {
            // (more than 2 channels: the others mixed into both sides)
            let (mut l, mut r) = (s(0), s(1));
            for c in 2..channels {
                l += s(c) * 0.5;
                r += s(c) * 0.5;
            }
            (l, r)
        };
        stereo.push(l.clamp(-1.0, 1.0));
        stereo.push(r.clamp(-1.0, 1.0));
    }
    Ok(resample(&stereo, rate))
}

/// Stereo frames at `rate` made [`RATE`]'s, by straight lines between samples.
#[must_use]
pub fn resample(stereo: &[f32], rate: u32) -> Vec<f32> {
    if rate == RATE || stereo.len() < 4 {
        return stereo.to_vec();
    }
    let n = stereo.len() / 2;
    let out_n = (n as u64 * u64::from(RATE) / u64::from(rate)) as usize;
    let step = f64::from(rate) / f64::from(RATE);
    let mut out = Vec::with_capacity(out_n * 2);
    for i in 0..out_n {
        let x = i as f64 * step;
        let k = (x as usize).min(n - 1);
        let t = (x - k as f64) as f32;
        let k2 = (k + 1).min(n - 1);
        for c in 0..2 {
            out.push(stereo[2 * k + c] * (1.0 - t) + stereo[2 * k2 + c] * t);
        }
    }
    out
}

/// Where a sound at `at` is heard from a camera at `eye` looking at `target`: its gain (1 up to `near` metres, falling
/// as near / distance beyond it, to 0 at `far`, faded over the last quarter before it) and its side (the sine of its
/// angle off the view to the right).
#[must_use]
pub fn spatial(eye: [f64; 3], target: [f64; 3], at: [f64; 3], near: f64, far: f64) -> (f64, f64) {
    let d = [at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]];
    let dist = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
    let mut gain = if dist <= near { 1.0 } else { near / dist };
    if dist >= far {
        gain = 0.0;
    } else if dist > far * 0.75 {
        gain *= (far - dist) / (far * 0.25);
    }
    // (the view's right on the ground plane: forward x up)
    let f = [target[0] - eye[0], 0.0, target[2] - eye[2]];
    let fl = (f[0] * f[0] + f[2] * f[2]).sqrt();
    let pan = if fl < 1e-9 || dist < 1e-9 {
        0.0
    } else {
        let right = [-f[2] / fl, 0.0, f[0] / fl];
        ((d[0] * right[0] + d[2] * right[2]) / dist).clamp(-1.0, 1.0)
    };
    (gain.clamp(0.0, 1.0), pan)
}

/// A sound's state.
#[derive(Debug, Clone, PartialEq)]
pub enum SoundState {
    /// Waiting for its decode.
    Loading,
    /// Decoded.
    Ready(Pcm),
    /// Not decoded, and why.
    Failed(String),
}

/// A voice's parameters as played.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Play {
    /// 0 to 2.
    pub volume: f64,
    /// -1 to 1.
    pub pan: f64,
    /// 0.25 to 4.
    pub pitch: f64,
    /// Played again from the start at its end.
    pub looped: bool,
    /// Placed in the world: its gain and side given each frame.
    pub placed: bool,
    /// Its low pass's cutoff, Hz; 0 none.
    pub lowpass: f64,
    /// Its mod's reverb's room, 0 to 1.
    pub room: f64,
    /// Its send to the reverb, 0 to 1 (0 none).
    pub wet: f64,
}

struct Voice {
    owner: String,
    sound: u64,
    play: Play,
    pos: f64,
    place_gain: f64,
    place_pan: f64,
    ended: bool,
    lp: [f32; 2],
}

struct Sound {
    owner: String,
    state: SoundState,
    bytes: usize,
}

/// A small Schroeder reverb: four combs and two all-passes a side.
struct Reverb {
    combs: Vec<(Vec<f32>, usize)>,
    alls: Vec<(Vec<f32>, usize)>,
    room: f32,
}

impl Reverb {
    fn new(room: f64) -> Self {
        let combs = [1557, 1617, 1491, 1422, 1580, 1640, 1514, 1445].iter().map(|n| (vec![0.0; *n], 0)).collect();
        let alls = [556, 441, 579, 464].iter().map(|n| (vec![0.0; *n], 0)).collect();
        Self { combs, alls, room: room as f32 }
    }

    fn process(&mut self, input: f32, side: usize) -> f32 {
        let fb = 0.7 + 0.28 * self.room;
        let mut out = 0.0;
        for (buf, i) in self.combs.iter_mut().skip(side * 4).take(4) {
            let y = buf[*i];
            buf[*i] = input + y * fb;
            *i = (*i + 1) % buf.len();
            out += y;
        }
        for (buf, i) in self.alls.iter_mut().skip(side * 2).take(2) {
            let y = buf[*i];
            buf[*i] = out + y * 0.5;
            *i = (*i + 1) % buf.len();
            out = y - out * 0.5;
        }
        out * 0.25
    }
}

#[derive(Default)]
struct Groups {
    gain: [f64; GROUPS],
    target: [f64; GROUPS],
    step: [f64; GROUPS],
    ducks: BTreeMap<u32, (f64, f64, f64)>,
    duck_gain: f64,
    next_duck: u32,
    release: f64,
}

#[derive(Default)]
struct State {
    sounds: BTreeMap<u64, Sound>,
    voices: BTreeMap<u64, Voice>,
    volumes: BTreeMap<String, f64>,
    reverbs: BTreeMap<String, Reverb>,
    next: u64,
    limiter: f32,
    groups: Groups,
}

/// The mods' mix: shared by the main thread, the decoding thread and the host's mixer thread.
pub struct Mixer {
    state: Mutex<State>,
    voices: AtomicUsize,
    groups_on: AtomicBool,
    decoder: Mutex<Option<Sender<(u64, Vec<u8>, bool)>>>,
}

impl Default for Mixer {
    fn default() -> Self {
        let mut s = State { limiter: 1.0, ..State::default() };
        s.groups.gain = [1.0; GROUPS];
        s.groups.target = [1.0; GROUPS];
        s.groups.duck_gain = 1.0;
        Self { state: Mutex::new(s), voices: AtomicUsize::new(0), groups_on: AtomicBool::new(false), decoder: Mutex::new(None) }
    }
}

impl Mixer {
    fn lock(&self) -> std::sync::MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    /// A mod's Sound volume (its settings row), a gain 0 to 1, from the next audio frame.
    pub fn set_volume(&self, owner: &str, volume: f64) {
        self.lock().volumes.insert(owner.to_owned(), volume.clamp(0.0, 1.0));
    }

    /// What a mod holds now: sounds, voices, decoded bytes.
    #[must_use]
    pub fn usage(&self, owner: &str) -> (usize, usize, usize) {
        let s = self.lock();
        let sounds: Vec<&Sound> = s.sounds.values().filter(|x| x.owner == owner).collect();
        (sounds.len(), s.voices.values().filter(|v| v.owner == owner && !v.ended).count(), sounds.iter().map(|x| x.bytes).sum())
    }

    /// A file's bytes queued for decoding on the decoding thread: the sound's id.
    pub fn load(self: &Arc<Self>, owner: &str, bytes: Vec<u8>, ogg: bool, decode: Option<Arc<dyn AudioDecode>>) -> Result<u64, String> {
        let id = {
            let mut s = self.lock();
            if s.sounds.values().filter(|x| x.owner == owner).count() >= SOUNDS_PER_MOD {
                return Err(format!("a mod holds at most {SOUNDS_PER_MOD} sounds at once: release one first"));
            }
            s.next += 1;
            let id = s.next;
            s.sounds.insert(id, Sound { owner: owner.to_owned(), state: SoundState::Loading, bytes: 0 });
            id
        };
        let mut d = self.decoder.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        if d.is_none() {
            let (tx, rx) = channel::<(u64, Vec<u8>, bool)>();
            let me = Arc::downgrade(self);
            let host = decode.clone();
            let made = std::thread::Builder::new().name("lsmod-audio".into()).spawn(move || {
                for (id, bytes, ogg) in rx {
                    let r = if ogg {
                        host.as_ref().map_or_else(|| Err("no Ogg Vorbis decoder in this build".to_owned()), |h| h.decode(&bytes, RATE))
                    } else {
                        decode_wav(&bytes)
                    };
                    let Some(m) = me.upgrade() else { return };
                    let mut s = m.lock();
                    let owner = s.sounds.get(&id).map(|x| x.owner.clone());
                    let Some(owner) = owner else { continue };
                    let used: usize = s.sounds.values().filter(|x| x.owner == owner).map(|x| x.bytes).sum();
                    let state = match r {
                        Ok(samples) if used + samples.len() * 4 > BYTES_PER_MOD => {
                            SoundState::Failed(format!("the mod's sounds would hold more than {} MB", BYTES_PER_MOD >> 20))
                        }
                        Ok(samples) => {
                            if let Some(x) = s.sounds.get_mut(&id) {
                                x.bytes = samples.len() * 4;
                            }
                            SoundState::Ready(Pcm { samples: samples.into() })
                        }
                        Err(why) => SoundState::Failed(why),
                    };
                    if let Some(x) = s.sounds.get_mut(&id) {
                        x.state = state;
                    }
                }
            });
            if made.is_err() {
                return Err("the decoding thread could not be made".into());
            }
            *d = Some(tx);
        }
        if let Some(tx) = d.as_ref() {
            let _ = tx.send((id, bytes, ogg));
        }
        Ok(id)
    }

    /// A sound's state; `None` once released.
    #[must_use]
    pub fn sound_state(&self, id: u64) -> Option<SoundState> {
        self.lock().sounds.get(&id).map(|s| s.state.clone())
    }

    /// A sound released: its voices end, its memory is freed.
    pub fn sound_release(&self, id: u64) {
        let mut s = self.lock();
        s.sounds.remove(&id);
        for v in s.voices.values_mut().filter(|v| v.sound == id) {
            v.ended = true;
        }
    }

    /// A voice of a sound: its id; `Err` with why (limits, a reverb no room for).
    pub fn play(&self, sound: u64, p: Play) -> Result<u64, String> {
        let mut s = self.lock();
        let Some(owner) = s.sounds.get(&sound).map(|x| x.owner.clone()) else { return Err("the sound was released".into()) };
        s.voices.retain(|_, v| !v.ended);
        if s.voices.values().filter(|v| v.owner == owner).count() >= VOICES_PER_MOD {
            return Err(format!("a mod plays at most {VOICES_PER_MOD} voices at once"));
        }
        if s.voices.len() >= VOICES {
            return Err(format!("the mods play {VOICES} voices already"));
        }
        if p.wet > 0.0 && !s.reverbs.contains_key(&owner) {
            if s.reverbs.len() >= REVERBS {
                return Err(format!("{REVERBS} mods have a reverb already"));
            }
            s.reverbs.insert(owner.clone(), Reverb::new(p.room));
        }
        s.next += 1;
        let id = s.next;
        let failed = matches!(s.sounds.get(&sound).map(|x| &x.state), Some(SoundState::Failed(_)));
        s.voices.insert(id, Voice { owner, sound, play: p, pos: 0.0, place_gain: 1.0, place_pan: 0.0, ended: failed, lp: [0.0; 2] });
        self.voices.store(s.voices.len(), Ordering::Release);
        Ok(id)
    }

    /// Whether a voice plays (or waits for its sound).
    #[must_use]
    pub fn playing(&self, voice: u64) -> bool {
        self.lock().voices.get(&voice).is_some_and(|v| !v.ended)
    }

    /// A voice changed: `false` when it has ended.
    pub fn voice_set(&self, voice: u64, f: impl FnOnce(&mut Play)) -> bool {
        let mut s = self.lock();
        let Some(v) = s.voices.get_mut(&voice).filter(|v| !v.ended) else { return false };
        f(&mut v.play);
        let (owner, wet, room) = (v.owner.clone(), v.play.wet, v.play.room);
        if wet > 0.0 && !s.reverbs.contains_key(&owner) && s.reverbs.len() < REVERBS {
            s.reverbs.insert(owner.clone(), Reverb::new(room));
        }
        if let Some(r) = s.reverbs.get_mut(&owner) {
            r.room = room as f32;
        }
        true
    }

    /// A placed voice's gain and side from where it is.
    pub fn place(&self, voice: u64, gain: f64, pan: f64) -> bool {
        let mut s = self.lock();
        let Some(v) = s.voices.get_mut(&voice).filter(|v| !v.ended) else { return false };
        v.place_gain = gain;
        v.place_pan = pan;
        true
    }

    /// A voice stopped: `false` when it had ended.
    pub fn stop(&self, voice: u64) -> bool {
        let mut s = self.lock();
        let Some(v) = s.voices.get_mut(&voice).filter(|v| !v.ended) else { return false };
        v.ended = true;
        true
    }

    /// Everything of a mod's given back: its voices stopped, its sounds freed, its reverb gone.
    pub fn owner_gone(&self, owner: &str) {
        let mut s = self.lock();
        s.sounds.retain(|_, x| x.owner != owner);
        s.voices.retain(|_, v| v.owner != owner);
        s.reverbs.remove(owner);
        self.voices.store(s.voices.len(), Ordering::Release);
    }

    /// The mods' voices mixed into the game's frames (interleaved 16-bit, `channels` a frame: the mods' bus goes to
    /// the first two), each through its low pass and its mod's reverb, then the bus's limiter. With no voice: nothing.
    pub fn mix(&self, pcm: &mut [i16], channels: usize) {
        if self.voices.load(Ordering::Acquire) == 0 || channels < 2 {
            return;
        }
        let frames = pcm.len() / channels;
        let mut s = self.lock();
        let mut bus = vec![0f32; frames * 2];
        let mut sends: BTreeMap<String, Vec<f32>> = BTreeMap::new();
        let State { sounds, voices, volumes, reverbs, limiter, .. } = &mut *s;
        for v in voices.values_mut().filter(|v| !v.ended) {
            let Some(Sound { state: SoundState::Ready(p), .. }) = sounds.get(&v.sound) else { continue };
            let n = p.frames();
            if n == 0 {
                v.ended = true;
                continue;
            }
            let vol = volumes.get(&v.owner).copied().unwrap_or(1.0) * v.play.volume * if v.play.placed { v.place_gain } else { 1.0 };
            let pan = if v.play.placed { (v.play.pan + v.place_pan).clamp(-1.0, 1.0) } else { v.play.pan };
            let (gl, gr) = ((vol * (1.0 - pan).min(1.0)) as f32, (vol * (1.0 + pan).min(1.0)) as f32);
            let a = if v.play.lowpass > 0.0 { (1.0 - (-2.0 * std::f64::consts::PI * v.play.lowpass / f64::from(RATE)).exp()) as f32 } else { 1.0 };
            let send = (v.play.wet > 0.0).then(|| sends.entry(v.owner.clone()).or_insert_with(|| vec![0.0; frames * 2]));
            let mut send = send;
            for f in 0..frames {
                let k = v.pos as usize;
                if k >= n {
                    if v.play.looped {
                        v.pos -= n as f64;
                    } else {
                        v.ended = true;
                        break;
                    }
                }
                let k = (v.pos as usize).min(n - 1);
                let t = (v.pos - k as f64) as f32;
                let k2 = if k + 1 < n { k + 1 } else if v.play.looped { 0 } else { k };
                let mut out = [0f32; 2];
                for (c, o) in out.iter_mut().enumerate() {
                    let x = p.samples[2 * k + c] * (1.0 - t) + p.samples[2 * k2 + c] * t;
                    v.lp[c] += a * (x - v.lp[c]);
                    *o = v.lp[c];
                }
                bus[2 * f] += out[0] * gl;
                bus[2 * f + 1] += out[1] * gr;
                if let Some(sd) = send.as_deref_mut() {
                    sd[2 * f] += out[0] * gl * v.play.wet as f32;
                    sd[2 * f + 1] += out[1] * gr * v.play.wet as f32;
                }
                v.pos += v.play.pitch;
            }
        }
        for (owner, sd) in sends {
            if let Some(r) = reverbs.get_mut(&owner) {
                for f in 0..frames {
                    bus[2 * f] += r.process(sd[2 * f], 0);
                    bus[2 * f + 1] += r.process(sd[2 * f + 1], 1);
                }
            }
        }
        // (the sum held under the limit: fast attack, a ~50 ms release; the game's samples scaled only while it would pass)
        let release = 1.0 - (-1.0 / (0.05 * RATE as f32)).exp();
        for f in 0..frames {
            let mut out = [0f32; 2];
            for c in 0..2 {
                out[c] = f32::from(pcm[f * channels + c]) / 32768.0 + bus[2 * f + c];
            }
            let peak = out[0].abs().max(out[1].abs());
            let want = if peak * *limiter > LIMIT { LIMIT / peak } else { 1.0 };
            *limiter = if want < *limiter { want } else { *limiter + (want - *limiter) * release };
            for c in 0..2 {
                pcm[f * channels + c] = (out[c] * *limiter * 32768.0).clamp(-32768.0, 32767.0) as i16;
            }
        }
        voices.retain(|_, v| !v.ended);
        self.voices.store(voices.len(), Ordering::Release);
    }

    // ---- the game's groups ----

    /// A group's gain (0 to 1) from now, reached over `fade` seconds.
    pub fn group_set(&self, group: usize, gain: f64, fade: f64) {
        let mut s = self.lock();
        let g = &mut s.groups;
        if group >= GROUPS {
            return;
        }
        g.target[group] = gain.clamp(0.0, 1.0);
        g.step[group] = if fade > 0.0 { (g.target[group] - g.gain[group]).abs() / (fade * f64::from(RATE)) } else { f64::INFINITY };
        self.groups_on.store(true, Ordering::Release);
    }

    /// The gain a group is asked to be at.
    #[must_use]
    pub fn group_target(&self, group: usize) -> f64 {
        self.lock().groups.target.get(group).copied().unwrap_or(1.0)
    }

    /// A duck: the music held at `gain` while it stands; its id, `None` when [`DUCKS`] stand.
    pub fn duck_add(&self, gain: f64, attack: f64, release: f64) -> Option<u32> {
        let mut s = self.lock();
        let g = &mut s.groups;
        if g.ducks.len() >= DUCKS {
            return None;
        }
        g.next_duck = g.next_duck.wrapping_add(1).max(1);
        g.ducks.insert(g.next_duck, (gain.clamp(0.0, 1.0), attack, release));
        self.groups_on.store(true, Ordering::Release);
        Some(g.next_duck)
    }

    /// A duck gone: the music comes back over its release.
    pub fn duck_remove(&self, id: u32) {
        let mut s = self.lock();
        if let Some((_, _, r)) = s.groups.ducks.remove(&id) {
            s.groups.release = r;
        }
    }

    /// An audio frame of `frames` samples at [`RATE`]: each group's gain at its start and at its end (the music's with
    /// the ducks in it), the fades moved on. `None` when every group is at 1 and stays there.
    pub fn groups_frame(&self, frames: usize) -> Option<([f32; GROUPS], [f32; GROUPS])> {
        if !self.groups_on.load(Ordering::Acquire) {
            return None;
        }
        let mut s = self.lock();
        let g = &mut s.groups;
        let mut start = [0f32; GROUPS];
        let mut end = [0f32; GROUPS];
        let duck_want = g.ducks.values().map(|d| d.0).fold(1.0, f64::min);
        let duck_time = if duck_want < g.duck_gain { g.ducks.values().map(|d| d.1).fold(0.0, f64::max) } else { g.release };
        let duck_step = if duck_time > 0.0 { 1.0 / (duck_time * f64::from(RATE)) } else { f64::INFINITY };
        for i in 0..GROUPS {
            let duck = if i == 0 { g.duck_gain } else { 1.0 };
            start[i] = (g.gain[i] * duck) as f32;
            let d = g.target[i] - g.gain[i];
            let mv = (g.step[i] * frames as f64).min(d.abs());
            g.gain[i] += mv * d.signum();
        }
        let dd = duck_want - g.duck_gain;
        g.duck_gain += (duck_step * frames as f64).min(dd.abs()) * dd.signum();
        for i in 0..GROUPS {
            let duck = if i == 0 { g.duck_gain } else { 1.0 };
            end[i] = (g.gain[i] * duck) as f32;
        }
        let rest = g.ducks.is_empty() && (g.duck_gain - 1.0).abs() < 1e-9 && g.gain.iter().zip(&g.target).all(|(a, b)| (a - 1.0).abs() < 1e-9 && (b - 1.0).abs() < 1e-9);
        if rest {
            self.groups_on.store(false, Ordering::Release);
        }
        Some((start, end))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wav16(rate: u32, samples: &[i16]) -> Vec<u8> {
        let mut b = Vec::new();
        b.extend_from_slice(b"RIFF");
        b.extend_from_slice(&(36 + samples.len() as u32 * 2).to_le_bytes());
        b.extend_from_slice(b"WAVEfmt ");
        b.extend_from_slice(&16u32.to_le_bytes());
        b.extend_from_slice(&1u16.to_le_bytes());
        b.extend_from_slice(&1u16.to_le_bytes());
        b.extend_from_slice(&rate.to_le_bytes());
        b.extend_from_slice(&(rate * 2).to_le_bytes());
        b.extend_from_slice(&2u16.to_le_bytes());
        b.extend_from_slice(&16u16.to_le_bytes());
        b.extend_from_slice(b"data");
        b.extend_from_slice(&(samples.len() as u32 * 2).to_le_bytes());
        for s in samples {
            b.extend_from_slice(&s.to_le_bytes());
        }
        b
    }

    #[test]
    fn a_mono_wav_is_made_stereo_at_the_outputs_rate() {
        let out = decode_wav(&wav16(48_000, &[16384, -16384])).unwrap();
        assert_eq!(out, vec![0.5, 0.5, -0.5, -0.5]);
        let up = decode_wav(&wav16(24_000, &[0; 100])).unwrap();
        assert_eq!(up.len(), 400);
        assert!(decode_wav(b"nope").is_err());
    }

    #[test]
    fn a_sound_ahead_is_centred_and_far_ones_fade() {
        let (g, p) = spatial([0.0; 3], [0.0, 0.0, 1.0], [0.0, 0.0, 1.0], 2.0, 50.0);
        assert_eq!((g, p), (1.0, 0.0));
        let (g, _) = spatial([0.0; 3], [0.0, 0.0, 1.0], [0.0, 0.0, 60.0], 2.0, 50.0);
        assert_eq!(g, 0.0);
        let (_, p) = spatial([0.0; 3], [0.0, 0.0, 1.0], [-1.0, 0.0, 0.0], 2.0, 50.0);
        assert!(p.abs() > 0.99);
    }

    #[test]
    fn no_voice_leaves_the_games_frames_as_they_are() {
        let m = Mixer::default();
        let mut pcm = [100i16, -100, 7, 8];
        m.mix(&mut pcm, 2);
        assert_eq!(pcm, [100, -100, 7, 8]);
        assert!(m.groups_frame(240).is_none());
        m.group_set(0, 0.5, 0.0);
        let (_, end) = m.groups_frame(240).unwrap();
        assert!((end[0] - 0.5).abs() < 1e-6);
    }
}
