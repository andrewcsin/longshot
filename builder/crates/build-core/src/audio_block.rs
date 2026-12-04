//! The game's sound, played by the builder (docs/dev/reference/audio.md, "The builder plays the sound"): the shared
//! block the builder hands the game at its start (`LONGSHOT_AUDIO_BLOCK`; host/audio_broker.h, the same layout), so the
//! confined game opens no sound device and talks to no sound server (Linux: no `/dev/snd`, PulseAudio or PipeWire in
//! its rules, crate::sandbox_linux; Windows: no WASAPI in the game's process).
//!
//! The game mixes as before, on its own clock, and writes each finished 5 ms frame into the output ring; the builder's
//! device callback ([`Puller::fill`]) takes from it what the device asks for, as the game's waveOut queue was taken
//! before. The ring is that queue: nothing is buffered beside it, so the sound comes no later than before (the
//! `ring_adds_no_latency` test measures it). The builder publishes how far it read, the device's channels and state,
//! the devices there are (the Output device and Microphone rows) and a heartbeat; a microphone's sound comes back in a
//! second ring.
//!
//! The game is untrusted: everything read from the block is a copy, checked before use ([`Puller::fill`]'s positions
//! are the builder's own, never the block's; a wanted id is a bounded, NUL-ended, printable string; a format one of
//! the few the game asks for). What the game writes there can make its own sound wrong, never the builder misbehave.
//!
//! - **Linux**: a memory file (`memfd`), its descriptor kept open across the exec ([`Block::prepare`]).
//! - **Windows**: a section, its handle inherited (the confined start's handle list: [`handles_of`]).
//!
//! The device is SDL3's ([`Sdl`], loaded as the pads' is: crate::pads), or a test's ([`Sound`]).
#![allow(unsafe_code)]

use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, PoisonError};

/// The variable the game is told the block in (Linux `<fd>`, Windows `<section handle>` in hex).
pub const ENV: &str = "LONGSHOT_AUDIO_BLOCK";
/// The switch that turns the builder's sound off (`0`): the game opens its own device, and its sandbox keeps sound.
pub const SWITCH: &str = "LONGSHOT_AUDIO_BROKER";
/// The block's size (host/audio_broker.h `HOS_AUDIO_BLOCK_SIZE`).
pub const SIZE: usize = 327_680;
/// Its layout's version.
pub const VERSION: u32 = 1;
/// The output ring's frames (100 ms at 48 kHz: the game's waveOut queue of 10 blocks of 10 ms before).
pub const OUT_FRAMES: u64 = 4800;
/// The most channels a frame has.
pub const OUT_MAX_CH: usize = 6;
/// Where the output ring's samples are.
pub const OUT_AT: usize = 16384;
/// Where the microphone's ring is, and its bytes.
pub const MIC_AT: usize = 77824;
/// See [`MIC_AT`].
pub const MIC_BYTES: u64 = 65536;
/// The lists' most entries, and an entry's id's and name's room.
pub const LIST_MAX: usize = 16;
/// See [`LIST_MAX`].
pub const ID_CAP: usize = 192;
/// See [`LIST_MAX`].
pub const NAME_CAP: usize = 128;
/// An entry's size (`HosAudioDevice`).
pub const ENTRY: usize = ID_CAP + NAME_CAP + 8 + 16;
/// The side streams (a DualSense's speaker, its HD rumble): how many, their frames and channels, where.
pub const AUX_SLOTS: usize = 2;
/// See [`AUX_SLOTS`].
pub const AUX_FRAMES: u64 = 4800;
/// See [`AUX_SLOTS`].
pub const AUX_MAX_CH: usize = 4;
/// See [`AUX_SLOTS`].
pub const AUX_AT: usize = 163_840;
/// See [`AUX_SLOTS`].
pub const AUX_STRIDE: usize = 81_920;
/// Where the outputs' list is.
pub const OUT_LIST_AT: usize = 143_360;
/// Where the microphones' list is.
pub const MIC_LIST_AT: usize = 151_552;
/// The game's rate.
pub const RATE: u32 = 48_000;

/// `builder_state`: serving.
pub const SERVING: u32 = 1;
/// `builder_state`: no SDL3 (the game plays its own sound).
pub const NO_LIBRARY: u32 = 2;
/// `out_state` (host/audio_output_devices.h `HOS_OUTPUT_FALLBACK`): the wanted device is not there, the default plays.
pub const FALLBACK: u32 = 1;
/// `HOS_OUTPUT_UNAVAILABLE`: no device opened.
pub const UNAVAILABLE: u32 = 4;

/// The head's fields (host/audio_broker.h `HosAudioBlockHead`), by place.
pub mod at {
    #![allow(missing_docs)]
    pub const MAGIC: usize = 0;
    pub const VERSION: usize = 8;
    pub const BUILDER_STATE: usize = 12;
    // the game's
    pub const ATTACHED: usize = 64;
    pub const OUT_SEQ: usize = 68;
    pub const OUT_OPEN: usize = 72;
    pub const OUT_CHANNELS: usize = 76;
    pub const OUT_WRITE: usize = 80;
    pub const OUT_MUTE: usize = 88;
    pub const MIC_SEQ: usize = 92;
    pub const MIC_OPEN: usize = 96;
    pub const MIC_RATE: usize = 100;
    pub const MIC_CHANNELS: usize = 104;
    pub const MIC_FORMAT: usize = 108;
    pub const MIC_READ: usize = 112;
    pub const LISTS_ASK: usize = 120;
    pub const MIC_TOKEN: usize = 124;
    pub const OUT_WANT: usize = 128;
    // the builder's
    pub const HEARTBEAT: usize = 1024;
    pub const OUT_READ: usize = 1032;
    pub const OUT_SERVED: usize = 1040;
    pub const OUT_STATE: usize = 1044;
    pub const OUT_DEV_CHANNELS: usize = 1048;
    pub const OUT_DEV_RATE: usize = 1052;
    pub const UNDERRUNS: usize = 1056;
    pub const OVERRUNS: usize = 1060;
    pub const MIC_WRITE: usize = 1064;
    pub const MIC_SERVED: usize = 1072;
    pub const MIC_STATE: usize = 1076;
    pub const LISTS_SEQ: usize = 1080;
    pub const OUT_COUNT: usize = 1084;
    pub const MIC_COUNT: usize = 1088;
    pub const DEFAULT_CHANNELS: usize = 1092;
    /// A side stream's game half (`HosAudioAuxGame`): seq, open, token, channels, write (u64), frames.
    #[must_use]
    pub const fn aux_game(k: usize) -> usize {
        320 + 32 * k
    }
    /// Its builder half (`HosAudioAuxBuilder`): served, state, read (u64).
    #[must_use]
    pub const fn aux_builder(k: usize) -> usize {
        1096 + 16 * k
    }
}

/// Shared memory both processes write: every access a single atomic one, at an aligned place inside it (a racing
/// write from the game gives a wrong value, never undefined behaviour in the builder).
pub struct View {
    ptr: *mut u8,
}

// SAFETY: the memory is only ever reached through atomics.
unsafe impl Send for View {}
// SAFETY: as above.
unsafe impl Sync for View {}

impl View {
    /// `ptr`: [`SIZE`] bytes, 8-aligned, living as long as the view.
    ///
    /// # Safety
    /// As said.
    #[must_use]
    pub unsafe fn new(ptr: *mut u8) -> View {
        View { ptr }
    }
    fn u32_at(&self, at: usize) -> &AtomicU32 {
        assert!(at.is_multiple_of(4) && at + 4 <= SIZE);
        // SAFETY: aligned and inside the block (checked); AtomicU32 has u32's layout.
        unsafe { &*self.ptr.add(at).cast::<AtomicU32>() }
    }
    fn u64_at(&self, at: usize) -> &AtomicU64 {
        assert!(at.is_multiple_of(8) && at + 8 <= SIZE);
        // SAFETY: as above.
        unsafe { &*self.ptr.add(at).cast::<AtomicU64>() }
    }
    /// A word.
    #[must_use]
    pub fn get32(&self, at: usize) -> u32 {
        self.u32_at(at).load(Ordering::Acquire)
    }
    /// A word set.
    pub fn set32(&self, at: usize, v: u32) {
        self.u32_at(at).store(v, Ordering::Release);
    }
    /// A double word.
    #[must_use]
    pub fn get64(&self, at: usize) -> u64 {
        self.u64_at(at).load(Ordering::Acquire)
    }
    /// A double word set.
    pub fn set64(&self, at: usize, v: u64) {
        self.u64_at(at).store(v, Ordering::Release);
    }
    /// `out.len()` bytes copied out from `at` (word by word: the game may be writing them).
    pub fn read_bytes(&self, at: usize, out: &mut [u8]) {
        assert!(at.is_multiple_of(4) && at + out.len() <= SIZE);
        for (k, chunk) in out.chunks_mut(4).enumerate() {
            let w = self.get32(at + 4 * k).to_le_bytes();
            chunk.copy_from_slice(&w[..chunk.len()]);
        }
    }
    /// `data` copied in at `at` (word by word; a last part word padded with zeros).
    pub fn write_bytes(&self, at: usize, data: &[u8]) {
        assert!(at.is_multiple_of(4) && at + data.len().next_multiple_of(4) <= SIZE);
        for (k, chunk) in data.chunks(4).enumerate() {
            let mut w = [0u8; 4];
            w[..chunk.len()].copy_from_slice(chunk);
            self.set32(at + 4 * k, u32::from_le_bytes(w));
        }
    }
    /// The output ring's sample `i` (0 .. OUT_FRAMES * channels).
    fn sample(&self, i: usize) -> i16 {
        let w = self.get32(OUT_AT + (i & !1) * 2);
        let b = w.to_le_bytes();
        let k = (i & 1) * 2;
        i16::from_le_bytes([b[k], b[k + 1]])
    }
    /// A string the game wrote at `at` (`cap` bytes): `None` unless NUL-ended, UTF-8 and without control characters.
    #[must_use]
    pub fn text(&self, at: usize, cap: usize) -> Option<String> {
        let mut b = vec![0u8; cap];
        self.read_bytes(at, &mut b);
        let end = b.iter().position(|&c| c == 0)?;
        let s = std::str::from_utf8(&b[..end]).ok()?;
        (!s.chars().any(char::is_control)).then(|| s.to_owned())
    }
}

/// A device in a list.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dev {
    /// Outputs: `sdl:<driver>:<name>` (host/hos_sdl.c's ids, the saved setting's).
    pub id: String,
    /// What the rows show.
    pub name: String,
    /// The device's number for an open.
    pub token: u32,
    /// An output's channels (0 unknown).
    pub channels: u32,
    /// (Windows) Its device container (a pad's sound card is found by it); zeros none.
    pub container: [u8; 16],
}

/// The output's state the builder keeps (never the block's): what the device callback reads by.
#[derive(Default)]
struct OutState {
    /// Frames read, ever.
    read: u64,
    /// The channels of the open.
    channels: usize,
    /// Whether an open is live.
    live: bool,
    underruns: u32,
    overruns: u32,
}

/// The device callback's side: takes what the device asks for from the ring.
pub struct Puller {
    view: Arc<View>,
    out: Mutex<OutState>,
}

/// What a [`Puller::fill`] did.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Filled {
    /// Frames taken from the ring.
    pub frames: usize,
    /// Frames the ring did not have (silence instead).
    pub short: usize,
    /// The game's write place was past the ring's room or behind the read one: read again from where it is now.
    pub resync: bool,
}

impl Puller {
    /// A puller of `view`'s ring.
    #[must_use]
    pub fn new(view: Arc<View>) -> Puller {
        Puller { view, out: Mutex::new(OutState::default()) }
    }

    /// The ring started over for an open at `channels` (1..=6), from where the game's write place is now.
    pub fn start(&self, channels: usize) {
        let mut s = self.out.lock().unwrap_or_else(PoisonError::into_inner);
        s.read = self.view.get64(at::OUT_WRITE);
        s.channels = channels.clamp(1, OUT_MAX_CH);
        s.live = true;
        self.view.set64(at::OUT_READ, s.read);
    }

    /// No open: the ring read no more.
    pub fn stop(&self) {
        self.out.lock().unwrap_or_else(PoisonError::into_inner).live = false;
    }

    /// `out` (whole frames of the open's channels) filled from the ring, silence for what it lacks.
    pub fn fill(&self, out: &mut [i16]) -> Filled {
        let mut s = self.out.lock().unwrap_or_else(PoisonError::into_inner);
        let mut f = Filled::default();
        if !s.live || s.channels == 0 {
            out.fill(0);
            return f;
        }
        let ch = s.channels;
        let want = out.len() / ch;
        let w = self.view.get64(at::OUT_WRITE);
        let mut queued = w.wrapping_sub(s.read);
        if queued > OUT_FRAMES {
            // (more than the ring holds, or behind what was read: the game's place is wrong, not the builder's)
            f.resync = true;
            s.overruns = s.overruns.wrapping_add(1);
            s.read = w;
            queued = 0;
        }
        let take = want.min(usize::try_from(queued).unwrap_or(0));
        for k in 0..take {
            let frame = usize::try_from((s.read + k as u64) % OUT_FRAMES).unwrap_or(0);
            for c in 0..ch {
                out[k * ch + c] = self.view.sample(frame * ch + c);
            }
        }
        out[take * ch..].fill(0);
        s.read += take as u64;
        f.frames = take;
        f.short = want - take;
        if f.short > 0 {
            s.underruns = s.underruns.wrapping_add(1);
        }
        self.view.set64(at::OUT_READ, s.read);
        self.view.set32(at::UNDERRUNS, s.underruns);
        self.view.set32(at::OVERRUNS, s.overruns);
        f
    }
}

/// An open output; dropped: closed (its callback stopped first).
pub trait OutStream: Send {}
/// An open microphone.
pub trait MicStream: Send {
    /// Up to `out.len()` bytes it recorded since.
    fn read(&mut self, out: &mut [u8]) -> usize;
}

/// The sound devices: SDL3's ([`Sdl`]) or a test's.
pub trait Sound: Send + Sync {
    /// Whether there are any (the library found and its sound started).
    fn available(&self) -> bool;
    /// The outputs.
    fn outputs(&self) -> Vec<Dev>;
    /// The microphones.
    fn mics(&self) -> Vec<Dev>;
    /// The default output's channels (0 unknown).
    fn default_channels(&self) -> u32;
    /// An output opened: `token` the device (`None` the default), its callback `puller.fill`.
    fn open_output(&self, token: Option<u32>, channels: u32, mute: bool, puller: Arc<Puller>)
    -> Option<Box<dyn OutStream>>;
    /// A microphone opened (`token` 0 the default) at the game's format.
    fn open_mic(&self, token: u32, rate: u32, channels: u32, format: u16) -> Option<Box<dyn MicStream>>;
    /// A side stream opened on the output `token`: `channels` float at 48 kHz, its device buffer `frames` (0 the
    /// default), its callback `puller.fill`.
    fn open_aux(&self, token: u32, channels: u32, frames: u32, puller: Arc<AuxPuller>) -> Option<Box<dyn OutStream>>;
}

/// A side stream's device callback side: its ring's floats (the builder's own read place, as [`Puller`]'s).
pub struct AuxPuller {
    view: Arc<View>,
    slot: usize,
    channels: usize,
    read: Mutex<u64>,
}

impl AuxPuller {
    /// The puller of side stream `slot` at `channels` (1..=4), from the game's write place now.
    #[must_use]
    pub fn new(view: Arc<View>, slot: usize, channels: usize) -> AuxPuller {
        let read = view.get64(at::aux_game(slot) + 16);
        view.set64(at::aux_builder(slot) + 8, read);
        AuxPuller { view, slot: slot.min(AUX_SLOTS - 1), channels: channels.clamp(1, AUX_MAX_CH), read: Mutex::new(read) }
    }

    /// `out` (whole frames) filled from the ring, silence for what it lacks: the frames taken.
    pub fn fill(&self, out: &mut [f32]) -> usize {
        let mut r = self.read.lock().unwrap_or_else(PoisonError::into_inner);
        let ch = self.channels;
        let want = out.len() / ch;
        let w = self.view.get64(at::aux_game(self.slot) + 16);
        let mut queued = w.wrapping_sub(*r);
        if queued > AUX_FRAMES {
            *r = w;
            queued = 0;
        }
        let take = want.min(usize::try_from(queued).unwrap_or(0));
        let base = AUX_AT + self.slot * AUX_STRIDE;
        for k in 0..take {
            let f = usize::try_from((*r + k as u64) % AUX_FRAMES).unwrap_or(0);
            for c in 0..ch {
                let v = f32::from_bits(self.view.get32(base + (f * ch + c) * 4));
                // (the game's floats: a NaN or a blast past full scale is silence or clipped, never passed on)
                out[k * ch + c] = if v.is_finite() { v.clamp(-1.0, 1.0) } else { 0.0 };
            }
        }
        out[take * ch..].fill(0.0);
        *r += take as u64;
        self.view.set64(at::aux_builder(self.slot) + 8, *r);
        take
    }
}

/// The formats a microphone may be asked in (SDL's numbers): U8, S8, S16, S32, F32.
const MIC_FORMATS: [u16; 5] = [0x0008, 0x8008, 0x8010, 0x8020, 0x8120];

/// The service: what the game asked, done; the block's builder half kept up. One step every few ms ([`Service::step`]).
pub struct Service<S: Sound> {
    view: Arc<View>,
    sound: S,
    puller: Arc<Puller>,
    out: Option<Box<dyn OutStream>>,
    out_seq: u32,
    /// The open's wanted device, and whether the default stands in for it.
    want: Option<String>,
    standing_in: bool,
    open_channels: u32,
    open_mute: bool,
    mic: Option<Box<dyn MicStream>>,
    mic_seq: u32,
    mic_write: u64,
    lists_ask: u32,
    lists_seq: u32,
    outputs: Vec<Dev>,
    steps: u64,
    beat: u64,
    aux: Vec<(u32, Option<Box<dyn OutStream>>)>,
}

impl<S: Sound> Service<S> {
    /// The service of `view` (its builder half set: magic, version, state).
    pub fn new(view: Arc<View>, sound: S) -> Self {
        view.write_bytes(at::MAGIC, b"LSAUDIO1");
        view.set32(at::VERSION, VERSION);
        let puller = Arc::new(Puller::new(view.clone()));
        let mut s = Service {
            view,
            sound,
            puller,
            out: None,
            out_seq: 0,
            want: None,
            standing_in: false,
            open_channels: 2,
            open_mute: false,
            mic: None,
            mic_seq: 0,
            mic_write: 0,
            lists_ask: 0,
            lists_seq: 0,
            outputs: Vec::new(),
            steps: 0,
            beat: 0,
            aux: (0..AUX_SLOTS).map(|_| (0, None)).collect(),
        };
        let ok = s.sound.available();
        if ok {
            s.lists();
        }
        // (last: the game waits for it, then reads the rest)
        s.view.set32(at::BUILDER_STATE, if ok { SERVING } else { NO_LIBRARY });
        s
    }

    /// The device callback's side (tests drive it as the device would).
    #[must_use]
    pub fn puller(&self) -> Arc<Puller> {
        self.puller.clone()
    }

    fn lists(&mut self) {
        self.outputs = self.sound.outputs();
        let mics = self.sound.mics();
        for (base, list) in [(OUT_LIST_AT, &self.outputs), (MIC_LIST_AT, &mics)] {
            for (k, d) in list.iter().take(LIST_MAX).enumerate() {
                let e = base + k * ENTRY;
                let mut id = [0u8; ID_CAP];
                let mut name = [0u8; NAME_CAP];
                copy_cut(&mut id, &d.id);
                copy_cut(&mut name, &d.name);
                self.view.write_bytes(e, &id);
                self.view.write_bytes(e + ID_CAP, &name);
                self.view.set32(e + ID_CAP + NAME_CAP, d.token);
                self.view.set32(e + ID_CAP + NAME_CAP + 4, d.channels);
                self.view.write_bytes(e + ID_CAP + NAME_CAP + 8, &d.container);
            }
        }
        self.view.set32(at::OUT_COUNT, self.outputs.len().min(LIST_MAX) as u32);
        self.view.set32(at::MIC_COUNT, mics.len().min(LIST_MAX) as u32);
        self.view.set32(at::DEFAULT_CHANNELS, self.sound.default_channels());
        self.lists_seq = self.lists_seq.wrapping_add(1);
        self.view.set32(at::LISTS_SEQ, self.lists_seq);
    }

    /// The output (re)opened as the game asked (its fields read once, checked).
    fn open_out(&mut self) {
        self.out = None; // (its callback stopped before the ring starts over)
        self.puller.stop();
        let open = self.view.get32(at::OUT_OPEN) == 1;
        let mut state = 0;
        if open {
            let channels = self.view.get32(at::OUT_CHANNELS);
            let channels = if (1..=OUT_MAX_CH as u32).contains(&channels) { channels } else { 2 };
            let mute = self.view.get32(at::OUT_MUTE) == 1;
            let want = self.view.text(at::OUT_WANT, ID_CAP).filter(|s| !s.is_empty());
            let token = want.as_ref().and_then(|w| self.outputs.iter().find(|d| &d.id == w)).map(|d| d.token);
            self.puller.start(channels as usize);
            self.out = token.and_then(|t| self.sound.open_output(Some(t), channels, mute, self.puller.clone()));
            self.standing_in = want.is_some() && self.out.is_none();
            if self.out.is_none() {
                self.out = self.sound.open_output(None, channels, mute, self.puller.clone());
            }
            if self.out.is_none() {
                self.puller.stop();
                state = UNAVAILABLE;
                tracing::warn!("audio: no output device opened for the game");
            } else if self.standing_in {
                state = FALLBACK;
            }
            self.want = want;
            self.open_channels = channels;
            self.open_mute = mute;
            self.view.set32(at::OUT_DEV_CHANNELS, channels);
            self.view.set32(at::OUT_DEV_RATE, RATE);
        }
        self.view.set32(at::OUT_STATE, state);
    }

    /// The default standing in: the wanted device again once it is back (seamless for the game: the ring goes on).
    fn retry_named(&mut self) {
        let Some(w) = &self.want else { return };
        let Some(token) = self.outputs.iter().find(|d| &d.id == w).map(|d| d.token) else { return };
        let read = self.view.get64(at::OUT_READ);
        if let Some(s) = self.sound.open_output(Some(token), self.open_channels, self.open_mute, self.puller.clone()) {
            self.out = Some(s);
            self.standing_in = false;
            self.view.set32(at::OUT_STATE, 0);
            tracing::info!("audio: the game's chosen output is back (at frame {read})");
        }
    }

    fn open_mic(&mut self) {
        self.mic = None;
        let mut state = 0;
        if self.view.get32(at::MIC_OPEN) == 1 {
            let rate = self.view.get32(at::MIC_RATE);
            let channels = self.view.get32(at::MIC_CHANNELS);
            let format = u16::try_from(self.view.get32(at::MIC_FORMAT)).unwrap_or(0);
            if (1000..=192_000).contains(&rate) && (1..=8).contains(&channels) && MIC_FORMATS.contains(&format) {
                let token = self.view.get32(at::MIC_TOKEN);
                self.mic = self.sound.open_mic(token, rate, channels, format);
                state = u32::from(self.mic.is_some());
            }
        }
        self.view.set32(at::MIC_STATE, state);
    }

    fn pump_mic(&mut self) {
        let Some(m) = &mut self.mic else { return };
        let mut buf = [0u8; 4096];
        loop {
            let n = m.read(&mut buf).min(buf.len());
            if n == 0 {
                break;
            }
            for (k, &b) in buf[..n].iter().enumerate() {
                let place = (self.mic_write + k as u64) % MIC_BYTES;
                let word = MIC_AT + usize::try_from(place & !3).unwrap_or(0);
                let shift = (place & 3) * 8;
                let a = self.view.u32_at(word);
                // (the builder alone writes the ring's words: two steps, the game reads a whole byte either way)
                a.fetch_and(!(0xff << shift), Ordering::Relaxed);
                a.fetch_or(u32::from(b) << shift, Ordering::Release);
            }
            self.mic_write += n as u64;
            self.view.set64(at::MIC_WRITE, self.mic_write);
        }
    }

    /// One step: the heartbeat, what the game asked since, the microphone's sound.
    pub fn step(&mut self) {
        self.steps += 1;
        if self.steps % 10 == 1 {
            self.beat += 1;
            self.view.set64(at::HEARTBEAT, self.beat);
        }
        let seq = self.view.get32(at::OUT_SEQ);
        if seq != self.out_seq {
            self.out_seq = seq;
            self.open_out();
            self.view.set32(at::OUT_SERVED, seq);
        }
        let seq = self.view.get32(at::MIC_SEQ);
        if seq != self.mic_seq {
            self.mic_seq = seq;
            self.open_mic();
            self.view.set32(at::MIC_SERVED, seq);
        }
        let ask = self.view.get32(at::LISTS_ASK);
        if ask != self.lists_ask {
            self.lists_ask = ask;
            self.lists();
        }
        if self.standing_in && self.steps.is_multiple_of(400) {
            self.lists();
            self.retry_named();
        }
        for k in 0..AUX_SLOTS {
            let g = at::aux_game(k);
            let seq = self.view.get32(g);
            if seq != self.aux[k].0 {
                self.aux[k] = (seq, None);
                let mut state = 0;
                if self.view.get32(g + 4) == 1 {
                    let index = self.view.get32(g + 8) as usize;
                    let channels = self.view.get32(g + 12);
                    let frames = self.view.get32(g + 24).min(4800);
                    if let Some(d) = self.outputs.get(index)
                        && (1..=AUX_MAX_CH as u32).contains(&channels)
                    {
                        let p = Arc::new(AuxPuller::new(self.view.clone(), k, channels as usize));
                        self.aux[k].1 = self.sound.open_aux(d.token, channels, frames, p);
                        state = u32::from(self.aux[k].1.is_some());
                    }
                }
                self.view.set32(at::aux_builder(k) + 4, state);
                self.view.set32(at::aux_builder(k), seq);
            }
        }
        self.pump_mic();
    }
}

fn copy_cut(dst: &mut [u8], s: &str) {
    let mut n = s.len().min(dst.len() - 1);
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    dst[..n].copy_from_slice(&s.as_bytes()[..n]);
}

/// Whether the builder plays the game's sound for `cmd`: unless [`SWITCH`] is `0` (the command's, else the
/// builder's).
#[must_use]
pub fn wanted(cmd: &std::process::Command) -> bool {
    let set = cmd
        .get_envs()
        .find(|(k, _)| k.eq_ignore_ascii_case(std::ffi::OsStr::new(SWITCH)))
        .map(|(_, v)| v.map(std::ffi::OsStr::to_owned));
    let v = match set {
        Some(v) => v,
        None => std::env::var_os(SWITCH),
    };
    v.is_none_or(|v| v != "0")
}

/// The block's memory, mapped here.
pub struct Block {
    view: Arc<View>,
    #[cfg(unix)]
    fd: std::os::fd::OwnedFd,
    #[cfg(windows)]
    map: std::os::windows::io::OwnedHandle,
}

#[cfg(unix)]
impl Block {
    /// A new block: a memory file of [`SIZE`] bytes, mapped here (zeroed).
    pub fn new() -> std::io::Result<Block> {
        use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
        // SAFETY: plain calls; the descriptor is owned below, the mapping lives for the process (a game's block is
        // a few pages, one a start).
        unsafe {
            let fd = libc::memfd_create(c"longshot-audio".as_ptr(), libc::MFD_CLOEXEC);
            if fd < 0 {
                return Err(std::io::Error::last_os_error());
            }
            let fd = OwnedFd::from_raw_fd(fd);
            if libc::ftruncate(fd.as_raw_fd(), SIZE as libc::off_t) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let p = libc::mmap(
                std::ptr::null_mut(),
                SIZE,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd.as_raw_fd(),
                0,
            );
            if p == libc::MAP_FAILED {
                return Err(std::io::Error::last_os_error());
            }
            Ok(Block { view: Arc::new(View::new(p.cast())), fd })
        }
    }

    /// `cmd` given [`ENV`], the block's file open in the process it starts.
    pub fn prepare(&self, cmd: &mut std::process::Command) {
        use std::os::fd::AsRawFd;
        use std::os::unix::process::CommandExt;
        let fd = self.fd.as_raw_fd();
        cmd.env(ENV, fd.to_string());
        // SAFETY: only fcntl runs in the child between fork and exec, which is async-signal-safe.
        unsafe {
            cmd.pre_exec(move || {
                let flags = libc::fcntl(fd, libc::F_GETFD);
                if flags < 0 || libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) < 0 {
                    return Err(std::io::Error::last_os_error());
                }
                Ok(())
            });
        }
    }
}

#[cfg(windows)]
impl Block {
    /// A new block: a section of [`SIZE`] bytes, mapped here.
    pub fn new() -> std::io::Result<Block> {
        use std::os::windows::io::{FromRawHandle, OwnedHandle, RawHandle};
        use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
        use windows_sys::Win32::System::Memory::{CreateFileMappingW, FILE_MAP_ALL_ACCESS, MapViewOfFile, PAGE_READWRITE};
        // SAFETY: plain calls; the handle owned, the view living for the process.
        unsafe {
            let h = CreateFileMappingW(
                INVALID_HANDLE_VALUE,
                std::ptr::null(),
                PAGE_READWRITE,
                0,
                SIZE as u32,
                std::ptr::null(),
            );
            if h.is_null() {
                return Err(std::io::Error::last_os_error());
            }
            let map = OwnedHandle::from_raw_handle(h as RawHandle);
            let v = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, SIZE);
            if v.Value.is_null() {
                return Err(std::io::Error::last_os_error());
            }
            Ok(Block { view: Arc::new(View::new(v.Value.cast())), map })
        }
    }

    /// The handle the game is passed.
    #[must_use]
    pub fn handle(&self) -> std::os::windows::io::RawHandle {
        use std::os::windows::io::AsRawHandle;
        self.map.as_raw_handle()
    }

    /// `cmd` given [`ENV`], the section's handle inheritable until [`Block::uninherit`] (the confined start passes it
    /// in its handle list: [`handles_of`]).
    pub fn prepare(&self, cmd: &mut std::process::Command) {
        use windows_sys::Win32::Foundation::{HANDLE_FLAG_INHERIT, SetHandleInformation};
        cmd.env(ENV, format!("{:#x}", self.handle() as usize));
        // SAFETY: a handle this owns.
        unsafe { SetHandleInformation(self.handle(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) };
    }

    /// The handle made not inheritable again, once the game started.
    pub fn uninherit(&self) {
        use windows_sys::Win32::Foundation::{HANDLE_FLAG_INHERIT, SetHandleInformation};
        // SAFETY: a handle this owns.
        unsafe { SetHandleInformation(self.handle(), HANDLE_FLAG_INHERIT, 0) };
    }
}

impl Drop for Block {
    /// The view unmapped once nothing else holds it (the service's thread joined first, [`Served`]'s drop); else left
    /// mapped, said: never unmapped under a device's callback.
    fn drop(&mut self) {
        if Arc::strong_count(&self.view) != 1 {
            tracing::warn!("audio: the game's sound block is still in use: left mapped");
            return;
        }
        let p = self.view.ptr;
        // SAFETY: the mapping Block::new made, SIZE bytes, used by nothing now.
        #[cfg(unix)]
        unsafe {
            libc::munmap(p.cast(), SIZE);
        }
        // SAFETY: as above.
        #[cfg(windows)]
        unsafe {
            windows_sys::Win32::System::Memory::UnmapViewOfFile(windows_sys::Win32::System::Memory::MEMORY_MAPPED_VIEW_ADDRESS {
                Value: p.cast(),
            });
        }
    }
}

/// (Windows) The section's handle `cmd` names in [`ENV`], for the confined start's handle list.
#[must_use]
pub fn handles_of(cmd: &std::process::Command) -> Vec<usize> {
    cmd.get_envs()
        .find(|(k, _)| k.eq_ignore_ascii_case(std::ffi::OsStr::new(ENV)))
        .and_then(|(_, v)| v)
        .and_then(|v| v.to_str().and_then(|s| usize::from_str_radix(s.trim_start_matches("0x"), 16).ok()))
        .into_iter()
        .collect()
}

/// The builder's sound of one start of the game, served on a thread of its own until dropped (the game ended).
pub struct Served {
    /// (kept for the game's run; dropped after the thread, so unmapped last)
    #[cfg_attr(not(windows), allow(dead_code))]
    block: Block,
    stop: Arc<AtomicBool>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Served {
    /// The game started (Windows: the handle not inherited by a later child).
    pub fn started(&self) {
        #[cfg(windows)]
        self.block.uninherit();
    }
}

impl Drop for Served {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
        // (then the block's own drop unmaps it: the thread held the last other view)
    }
}

/// The sound served to the game `cmd` starts, unless [`wanted`] says no or the block cannot be made (the game then
/// plays its own, its sandbox keeping sound). `program_dir`: SDL3's fallback folder (the game's).
#[must_use]
pub fn serve(cmd: &mut std::process::Command) -> Option<Served> {
    if !wanted(cmd) {
        return None;
    }
    let program_dir = std::path::Path::new(cmd.get_program()).parent().map(std::path::Path::to_path_buf);
    let block = match Block::new() {
        Ok(b) => b,
        Err(e) => {
            tracing::warn!("audio: the game's sound block could not be made ({e}): it plays its own sound");
            return None;
        }
    };
    block.prepare(cmd);
    if cfg!(test) {
        // (a test's start: the block named, no SDL, no thread)
        return Some(Served { block, stop: Arc::new(AtomicBool::new(true)), thread: None });
    }
    let view = block.view.clone();
    let stop = Arc::new(AtomicBool::new(false));
    let stopping = stop.clone();
    let thread = std::thread::Builder::new()
        .name("game-audio".into())
        .spawn(move || {
            let sound = sdl::Sdl::load(program_dir.as_deref());
            let mut service = Service::new(view, sound);
            while !stopping.load(Ordering::Relaxed) {
                service.step();
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
        })
        .map_err(|e| tracing::warn!("audio: the game's sound could not be served ({e})"))
        .ok();
    Some(Served { block, stop, thread })
}

/// A Windows output endpoint as the builder reads it (its property store; no stream opened).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Endpoint {
    /// Its endpoint id (`{0.0.0.00000000}.{guid}`): what the game's Output device row saved before the builder played
    /// the sound (host/audio_output_devices.c), and keeps saving.
    pub id: String,
    /// Its friendly name (SDL's name for it).
    pub name: String,
    /// Its device container.
    pub container: [u8; 16],
    /// Its mix format's channels, whether the format is extensible, and its speaker mask.
    pub channels: u32,
    /// See [`Endpoint::channels`].
    pub extensible: bool,
    /// See [`Endpoint::channels`].
    pub mask: u32,
}

/// The speakers a mix format is (host/nn_audio.c's `au_layout_channels`): its channels when its mask names a centre and
/// a pair behind or beside the player (5.1, 7.1), else 2. An audio interface's 8 outputs of mask 0, quad, or no mask
/// at all are stereo: counted by channels, the game would mix 5.1 and put voices in outputs nobody listens to.
#[must_use]
pub fn layout_channels(channels: u32, extensible: bool, mask: u32) -> u32 {
    if channels <= 2 || !extensible {
        return 2;
    }
    let (front, back, side) = (0x7, 0x30, 0x600);
    if mask & front == front && (mask & back == back || mask & side == side) { channels } else { 2 }
}

/// SDL's outputs given their Windows endpoints, matched by name (one endpoint of that name, else left as SDL's): the
/// endpoint's id (so a choice saved before the builder played the sound is found), its container (a pad's sound card)
/// and its speakers by mask ([`layout_channels`]).
#[must_use]
pub fn with_endpoints(mut devs: Vec<Dev>, endpoints: &[Endpoint]) -> Vec<Dev> {
    for d in &mut devs {
        let mut same = endpoints.iter().filter(|e| e.name == d.name);
        if let (Some(e), None) = (same.next(), same.next())
            && !e.id.is_empty()
            && e.id.len() < ID_CAP
        {
            d.id.clone_from(&e.id);
            d.container = e.container;
            d.channels = layout_channels(e.channels, e.extensible, e.mask);
        }
    }
    devs
}

#[cfg(windows)]
mod windows {
    //! The outputs' endpoints, read from Windows' property stores (MMDevice's enumerator: no stream opened, no
    //! audio client). windows-sys has no COM interfaces: their few calls are laid out here.
    use super::Endpoint;
    use std::ffi::c_void;
    use windows_sys::Win32::System::Com::{CLSCTX_ALL, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize};
    use windows_sys::core::{GUID, HRESULT};

    type Fn0 = unsafe extern "system" fn(*mut c_void) -> u32;
    #[repr(C)]
    struct Unknown {
        qi: *const c_void,
        add_ref: Fn0,
        release: Fn0,
    }
    #[repr(C)]
    struct EnumeratorV {
        base: Unknown,
        enum_endpoints: unsafe extern "system" fn(*mut c_void, i32, u32, *mut *mut c_void) -> HRESULT,
        default_endpoint: unsafe extern "system" fn(*mut c_void, i32, i32, *mut *mut c_void) -> HRESULT,
    }
    #[repr(C)]
    struct CollectionV {
        base: Unknown,
        count: unsafe extern "system" fn(*mut c_void, *mut u32) -> HRESULT,
        item: unsafe extern "system" fn(*mut c_void, u32, *mut *mut c_void) -> HRESULT,
    }
    #[repr(C)]
    struct DeviceV {
        base: Unknown,
        activate: *const c_void,
        open_store: unsafe extern "system" fn(*mut c_void, u32, *mut *mut c_void) -> HRESULT,
        get_id: unsafe extern "system" fn(*mut c_void, *mut *mut u16) -> HRESULT,
    }
    #[repr(C)]
    struct StoreV {
        base: Unknown,
        count: *const c_void,
        at: *const c_void,
        get: unsafe extern "system" fn(*mut c_void, *const Key, *mut PropVariant) -> HRESULT,
    }
    #[repr(C)]
    struct Key {
        fmtid: GUID,
        pid: u32,
    }
    #[repr(C)]
    struct PropVariant {
        vt: u16,
        r: [u16; 3],
        a: usize,
        b: usize,
    }
    const VT_LPWSTR: u16 = 31;
    const VT_CLSID: u16 = 72;
    const VT_BLOB: u16 = 65;

    unsafe fn vt<T>(o: *mut c_void) -> &'static T {
        // SAFETY: a COM object's first word is its vtable.
        unsafe { &**o.cast::<*const T>() }
    }
    unsafe fn release(o: *mut c_void) {
        if !o.is_null() {
            // SAFETY: a live COM object.
            unsafe { (vt::<Unknown>(o).release)(o) };
        }
    }
    /// The variant's memory freed (PropVariantClear's work for the three kinds read here).
    unsafe fn clear(v: &mut PropVariant) {
        // SAFETY: the pointers COM gave the variant, freed with its allocator.
        unsafe {
            match v.vt {
                VT_LPWSTR | VT_CLSID => CoTaskMemFree(v.a as *const c_void),
                VT_BLOB => CoTaskMemFree(v.b as *const c_void),
                _ => {}
            }
        }
        v.vt = 0;
    }
    unsafe fn wide(p: *const u16) -> String {
        let mut n = 0;
        // SAFETY: a NUL-ended wide string.
        unsafe {
            while *p.add(n) != 0 {
                n += 1;
            }
            String::from_utf16_lossy(std::slice::from_raw_parts(p, n))
        }
    }

    const NAME: Key = Key { fmtid: GUID::from_u128(0xa45c254e_df1c_4efd_8020_67d146a850e0), pid: 14 };
    const CONTAINER: Key = Key { fmtid: GUID::from_u128(0x8c7ed206_3f8a_4827_b3ab_ae9e1faefc6c), pid: 2 };
    /// PKEY_AudioEngine_DeviceFormat: the shared mode's format, a WAVEFORMATEX(TENSIBLE) blob.
    const FORMAT: Key = Key { fmtid: GUID::from_u128(0xf19f064d_082c_4e27_bc73_6882a1bb8e4c), pid: 0 };

    /// One endpoint's properties.
    unsafe fn read(d: *mut c_void) -> Option<Endpoint> {
        let mut e = Endpoint::default();
        // SAFETY: the device and the store live across the calls; each variant cleared after its read.
        unsafe {
            let mut id: *mut u16 = std::ptr::null_mut();
            if (vt::<DeviceV>(d).get_id)(d, &raw mut id) < 0 || id.is_null() {
                return None;
            }
            e.id = wide(id);
            CoTaskMemFree(id as *const c_void);
            let mut store: *mut c_void = std::ptr::null_mut();
            if (vt::<DeviceV>(d).open_store)(d, 0, &raw mut store) < 0 || store.is_null() {
                return Some(e);
            }
            let get = vt::<StoreV>(store).get;
            let mut v = PropVariant { vt: 0, r: [0; 3], a: 0, b: 0 };
            if get(store, &NAME, &raw mut v) >= 0 && v.vt == VT_LPWSTR && v.a != 0 {
                e.name = wide(v.a as *const u16);
            }
            clear(&mut v);
            if get(store, &CONTAINER, &raw mut v) >= 0 && v.vt == VT_CLSID && v.a != 0 {
                e.container.copy_from_slice(std::slice::from_raw_parts(v.a as *const u8, 16));
            }
            clear(&mut v);
            if get(store, &FORMAT, &raw mut v) >= 0 && v.vt == VT_BLOB && v.b != 0 {
                let n = v.a & 0xffff_ffff;
                let f = std::slice::from_raw_parts(v.b as *const u8, n);
                if n >= 18 {
                    e.channels = u32::from(u16::from_le_bytes([f[2], f[3]]));
                    e.extensible = u16::from_le_bytes([f[0], f[1]]) == 0xfffe && n >= 40;
                    if e.extensible {
                        e.mask = u32::from_le_bytes([f[20], f[21], f[22], f[23]]);
                    }
                }
            }
            clear(&mut v);
            release(store);
        }
        Some(e)
    }

    fn with_enumerator<T: Default>(f: impl FnOnce(*mut c_void) -> T) -> T {
        let clsid = GUID::from_u128(0xbcde0395_e52f_467c_8e3d_c4579291692e);
        let iid = GUID::from_u128(0xa95664d2_9614_4f35_a746_de8db636179e);
        // SAFETY: COM started for the call on this thread and ended after; the enumerator released.
        unsafe {
            let com = CoInitializeEx(std::ptr::null(), COINIT_MULTITHREADED as u32);
            let mut e: *mut c_void = std::ptr::null_mut();
            let out = if CoCreateInstance(&clsid, std::ptr::null_mut(), CLSCTX_ALL, &iid, &raw mut e) >= 0 && !e.is_null()
            {
                let r = f(e);
                release(e);
                r
            } else {
                T::default()
            };
            if com >= 0 {
                CoUninitialize();
            }
            out
        }
    }

    /// The active render endpoints.
    pub fn endpoints() -> Vec<Endpoint> {
        with_enumerator(|e| {
            let mut out = Vec::new();
            // SAFETY: the enumerator's calls; the collection and each device released.
            unsafe {
                let mut list: *mut c_void = std::ptr::null_mut();
                // (eRender 0, DEVICE_STATE_ACTIVE 1)
                if (vt::<EnumeratorV>(e).enum_endpoints)(e, 0, 1, &raw mut list) < 0 || list.is_null() {
                    return out;
                }
                let mut n = 0u32;
                (vt::<CollectionV>(list).count)(list, &raw mut n);
                for i in 0..n.min(64) {
                    let mut d: *mut c_void = std::ptr::null_mut();
                    if (vt::<CollectionV>(list).item)(list, i, &raw mut d) >= 0 && !d.is_null() {
                        out.extend(read(d));
                        release(d);
                    }
                }
                release(list);
            }
            out
        })
    }

    /// The default output's endpoint.
    pub fn default_endpoint() -> Option<Endpoint> {
        with_enumerator(|e| {
            // SAFETY: as above. (eRender 0, eConsole 0)
            unsafe {
                let mut d: *mut c_void = std::ptr::null_mut();
                if (vt::<EnumeratorV>(e).default_endpoint)(e, 0, 0, &raw mut d) < 0 || d.is_null() {
                    return None;
                }
                let r = read(d);
                release(d);
                r
            }
        })
    }
}

pub use sdl::Sdl;

mod sdl {
    //! SDL3's sound, loaded as the pads' SDL3 is (crate::pads): beside the builder, else beside the game.
    use super::{AuxPuller, Dev, MicStream, OutStream, Puller, Sound};
    use crate::pads::sdl_lib::{FILE, open, symbol};
    use std::ffi::{CStr, c_char, c_int, c_void};
    use std::sync::Arc;

    macro_rules! calls {
        ($($field:ident : $name:literal : fn($($a:ty),*) $(-> $r:ty)?;)*) => {
            #[allow(non_snake_case)]
            struct Calls { $($field: unsafe extern "C" fn($($a),*) $(-> $r)?,)* }
            impl Calls {
                fn load(m: *mut c_void) -> Option<Self> {
                    // SAFETY: NUL-ended names of SDL3's exports, each of the signature SDL3's headers give it.
                    unsafe {
                        Some(Self { $($field: std::mem::transmute::<*const c_void, unsafe extern "C" fn($($a),*) $(-> $r)?>(
                            symbol(m, CStr::from_bytes_with_nul(concat!($name, "\0").as_bytes()).ok()?)?),)* })
                    }
                }
            }
        };
    }
    calls! {
        init: "SDL_InitSubSystem": fn(u32) -> bool;
        set_hint: "SDL_SetHint": fn(*const c_char, *const c_char) -> bool;
        playback: "SDL_GetAudioPlaybackDevices": fn(*mut c_int) -> *mut u32;
        recording: "SDL_GetAudioRecordingDevices": fn(*mut c_int) -> *mut u32;
        name: "SDL_GetAudioDeviceName": fn(u32) -> *const c_char;
        driver: "SDL_GetCurrentAudioDriver": fn() -> *const c_char;
        format: "SDL_GetAudioDeviceFormat": fn(u32, *mut Spec, *mut c_int) -> bool;
        open_stream: "SDL_OpenAudioDeviceStream": fn(u32, *const Spec, Option<Callback>, *mut c_void) -> *mut c_void;
        resume: "SDL_ResumeAudioStreamDevice": fn(*mut c_void) -> bool;
        destroy: "SDL_DestroyAudioStream": fn(*mut c_void);
        put: "SDL_PutAudioStreamData": fn(*mut c_void, *const c_void, c_int) -> bool;
        get: "SDL_GetAudioStreamData": fn(*mut c_void, *mut c_void, c_int) -> c_int;
        gain: "SDL_SetAudioStreamGain": fn(*mut c_void, f32) -> bool;
        free: "SDL_free": fn(*mut c_void);
    }

    type Callback = unsafe extern "C" fn(*mut c_void, *mut c_void, c_int, c_int);

    #[repr(C)]
    #[derive(Default)]
    struct Spec {
        format: u32,
        channels: c_int,
        freq: c_int,
    }

    /// `SDL_INIT_AUDIO`.
    const INIT_AUDIO: u32 = 0x10;
    /// `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK`, `..._RECORDING`.
    const DEFAULT_PLAYBACK: u32 = 0xFFFF_FFFF;
    const DEFAULT_RECORDING: u32 = 0xFFFF_FFFE;
    /// `SDL_AUDIO_S16LE`.
    const S16: u32 = 0x8010;
    /// `SDL_AUDIO_F32LE`.
    const F32: u32 = 0x8120;

    /// SDL3's sound, or none (no library, or its sound would not start).
    pub struct Sdl {
        calls: Option<&'static Calls>,
    }

    // SAFETY: SDL3's audio calls take its own locks.
    unsafe impl Send for Sdl {}
    // SAFETY: as above.
    unsafe impl Sync for Sdl {}

    impl Sdl {
        /// SDL3 found and its sound started.
        #[must_use]
        pub fn load(fallback: Option<&std::path::Path>) -> Sdl {
            let beside = std::env::current_exe().ok().and_then(|e| e.parent().map(std::path::Path::to_owned));
            let mut paths: Vec<std::path::PathBuf> =
                [beside.as_deref(), fallback].into_iter().flatten().map(|d| d.join(FILE)).collect();
            if cfg!(unix) {
                paths.push(FILE.into());
            }
            let calls = paths.iter().find_map(|p| open(p).and_then(Calls::load));
            let calls = calls.map(|c| &*Box::leak(Box::new(c)));
            // SAFETY: plain call.
            let calls = calls.filter(|c| unsafe { (c.init)(INIT_AUDIO) });
            if calls.is_none() {
                tracing::warn!("audio: no SDL3 sound in the builder: the game plays its own sound");
            }
            Sdl { calls }
        }

        fn list(&self, c: &Calls, recording: bool) -> Vec<Dev> {
            let mut n: c_int = 0;
            // SAFETY: SDL's array of n ids, freed with SDL_free; its strings copied before the next call.
            unsafe {
                let ids = if recording { (c.recording)(&raw mut n) } else { (c.playback)(&raw mut n) };
                if ids.is_null() {
                    return Vec::new();
                }
                let driver = (c.driver)();
                let driver = if driver.is_null() { String::new() } else { CStr::from_ptr(driver).to_string_lossy().into_owned() };
                let ids_s = std::slice::from_raw_parts(ids, usize::try_from(n).unwrap_or(0));
                let mut all: Vec<Dev> = Vec::new();
                for &id in ids_s {
                    let name = (c.name)(id);
                    if name.is_null() {
                        continue;
                    }
                    let name = CStr::from_ptr(name).to_string_lossy().into_owned();
                    let mut spec = Spec::default();
                    let mut frames: c_int = 0;
                    let channels = if (c.format)(id, &raw mut spec, &raw mut frames) {
                        u32::try_from(spec.channels).unwrap_or(0)
                    } else {
                        0
                    };
                    all.push(Dev { id: format!("sdl:{driver}:{name}"), name, token: id, channels, container: [0; 16] });
                }
                (c.free)(ids.cast());
                // (host/hos_sdl.c's rule: a name two devices have names neither, so neither is offered)
                let names: Vec<String> = all.iter().map(|d| d.name.clone()).collect();
                all.retain(|d| names.iter().filter(|n| **n == d.name).count() == 1);
                // (Windows: each output by its endpoint's id, its container and its speakers, super::windows)
                #[cfg(windows)]
                if !recording {
                    all = super::with_endpoints(all, &super::windows::endpoints());
                }
                all
            }
        }
    }

    struct Out {
        c: &'static Calls,
        stream: *mut c_void,
        // (boxed: the callback's user data is this Arc's address, which must not move)
        #[allow(clippy::redundant_allocation)]
        _user: Box<Arc<Puller>>,
    }
    // SAFETY: SDL's stream is used from one thread at a time (opened and destroyed by the service).
    unsafe impl Send for Out {}
    impl OutStream for Out {}
    impl Drop for Out {
        fn drop(&mut self) {
            // SAFETY: the stream this opened; destroying it waits for its callback, before the puller is dropped.
            unsafe { (self.c.destroy)(self.stream) };
        }
    }

    unsafe extern "C" fn pull(user: *mut c_void, stream: *mut c_void, additional: c_int, _total: c_int) {
        // SAFETY: the puller this stream was opened with, alive until the stream is destroyed.
        let puller = unsafe { &*user.cast::<Arc<Puller>>() };
        let Some(c) = CALLS.get() else { return };
        let mut buf = [0i16; 2880]; // (10 ms of 6 channels at 48 kHz)
        let mut left = usize::try_from(additional).unwrap_or(0) / 2;
        let ch = puller.out.lock().map(|s| s.channels).unwrap_or(2).max(1);
        while left > 0 {
            let n = left.min(buf.len() - buf.len() % ch).max(ch);
            let n = n - n % ch;
            puller.fill(&mut buf[..n]);
            // SAFETY: the stream this callback is for; n samples of the buffer.
            unsafe { (c.put)(stream, buf.as_ptr().cast(), (n * 2) as c_int) };
            left = left.saturating_sub(n);
        }
    }
    static CALLS: std::sync::OnceLock<&'static Calls> = std::sync::OnceLock::new();

    struct Aux {
        c: &'static Calls,
        stream: *mut c_void,
        #[allow(clippy::redundant_allocation)]
        _user: Box<Arc<AuxPuller>>,
    }
    // SAFETY: as Out.
    unsafe impl Send for Aux {}
    impl OutStream for Aux {}
    impl Drop for Aux {
        fn drop(&mut self) {
            // SAFETY: the stream this opened; destroying it waits for its callback.
            unsafe { (self.c.destroy)(self.stream) };
        }
    }
    unsafe extern "C" fn pull_aux(user: *mut c_void, stream: *mut c_void, additional: c_int, _total: c_int) {
        // SAFETY: the puller this stream was opened with, alive until the stream is destroyed.
        let puller = unsafe { &*user.cast::<Arc<AuxPuller>>() };
        let Some(c) = CALLS.get() else { return };
        let ch = puller.channels;
        let mut buf = [0f32; 2048];
        let mut left = usize::try_from(additional).unwrap_or(0) / 4;
        while left > 0 {
            let n = left.min(buf.len()).max(ch);
            let n = n - n % ch;
            puller.fill(&mut buf[..n]);
            // SAFETY: the stream this callback is for; n floats of the buffer.
            unsafe { (c.put)(stream, buf.as_ptr().cast(), (n * 4) as c_int) };
            left = left.saturating_sub(n);
        }
    }

    struct Mic {
        c: &'static Calls,
        stream: *mut c_void,
    }
    // SAFETY: as Out.
    unsafe impl Send for Mic {}
    impl MicStream for Mic {
        fn read(&mut self, out: &mut [u8]) -> usize {
            // SAFETY: the stream this opened; at most out's length.
            let n = unsafe { (self.c.get)(self.stream, out.as_mut_ptr().cast(), out.len() as c_int) };
            usize::try_from(n).unwrap_or(0)
        }
    }
    impl Drop for Mic {
        fn drop(&mut self) {
            // SAFETY: the stream this opened.
            unsafe { (self.c.destroy)(self.stream) };
        }
    }

    impl Sound for Sdl {
        fn available(&self) -> bool {
            self.calls.is_some()
        }
        fn outputs(&self) -> Vec<Dev> {
            self.calls.map(|c| self.list(c, false)).unwrap_or_default()
        }
        fn mics(&self) -> Vec<Dev> {
            self.calls.map(|c| self.list(c, true)).unwrap_or_default()
        }
        fn default_channels(&self) -> u32 {
            let Some(c) = self.calls else { return 0 };
            // (Windows: by the default endpoint's speaker mask, super::layout_channels)
            #[cfg(windows)]
            if let Some(e) = super::windows::default_endpoint().filter(|e| e.channels > 0) {
                return super::layout_channels(e.channels, e.extensible, e.mask);
            }
            let mut spec = Spec::default();
            let mut frames: c_int = 0;
            // SAFETY: plain call into an owned spec.
            if unsafe { (c.format)(DEFAULT_PLAYBACK, &raw mut spec, &raw mut frames) } {
                u32::try_from(spec.channels).unwrap_or(0)
            } else {
                0
            }
        }
        fn open_output(
            &self,
            token: Option<u32>,
            channels: u32,
            mute: bool,
            puller: Arc<Puller>,
        ) -> Option<Box<dyn OutStream>> {
            let c = self.calls?;
            let _ = CALLS.set(c);
            let spec = Spec { format: S16, channels: channels as c_int, freq: super::RATE as c_int };
            let user = Box::new(puller);
            // (the game's device buffer of 10 ms, as host/hos_sdl.c asked it: SDL_AUDIO_DEVICE_SAMPLE_FRAMES)
            let set = std::env::var_os("SDL_AUDIO_DEVICE_SAMPLE_FRAMES").is_none();
            // SAFETY: NUL-ended strings; the spec and the callback's user data outlive the stream (Out owns them).
            let stream = unsafe {
                if set {
                    (c.set_hint)(c"SDL_AUDIO_DEVICE_SAMPLE_FRAMES".as_ptr(), c"480".as_ptr());
                }
                let s = (c.open_stream)(
                    token.unwrap_or(DEFAULT_PLAYBACK),
                    &raw const spec,
                    Some(pull),
                    std::ptr::from_ref::<Arc<Puller>>(&user).cast_mut().cast(),
                );
                if set {
                    (c.set_hint)(c"SDL_AUDIO_DEVICE_SAMPLE_FRAMES".as_ptr(), std::ptr::null());
                }
                s
            };
            if stream.is_null() {
                return None;
            }
            let out = Out { c, stream, _user: user };
            // SAFETY: the stream just opened.
            unsafe {
                if mute {
                    (c.gain)(stream, 0.0);
                }
                if !(c.resume)(stream) {
                    return None;
                }
            }
            Some(Box::new(out))
        }
        fn open_aux(
            &self,
            token: u32,
            channels: u32,
            frames: u32,
            puller: Arc<AuxPuller>,
        ) -> Option<Box<dyn OutStream>> {
            let c = self.calls?;
            let _ = CALLS.set(c);
            let spec = Spec { format: F32, channels: channels as c_int, freq: super::RATE as c_int };
            let user = Box::new(puller);
            let frames = std::ffi::CString::new(if frames > 0 { frames } else { 480 }.to_string()).ok()?;
            let set = std::env::var_os("SDL_AUDIO_DEVICE_SAMPLE_FRAMES").is_none();
            // SAFETY: as open_output's.
            let stream = unsafe {
                if set {
                    (c.set_hint)(c"SDL_AUDIO_DEVICE_SAMPLE_FRAMES".as_ptr(), frames.as_ptr());
                }
                let s = (c.open_stream)(
                    token,
                    &raw const spec,
                    Some(pull_aux),
                    std::ptr::from_ref::<Arc<AuxPuller>>(&user).cast_mut().cast(),
                );
                if set {
                    (c.set_hint)(c"SDL_AUDIO_DEVICE_SAMPLE_FRAMES".as_ptr(), std::ptr::null());
                }
                s
            };
            if stream.is_null() {
                return None;
            }
            let a = Aux { c, stream, _user: user };
            // SAFETY: the stream just opened.
            if !unsafe { (c.resume)(stream) } {
                return None;
            }
            Some(Box::new(a))
        }
        fn open_mic(&self, token: u32, rate: u32, channels: u32, format: u16) -> Option<Box<dyn MicStream>> {
            let c = self.calls?;
            let spec = Spec { format: u32::from(format), channels: channels as c_int, freq: rate as c_int };
            let dev = if token == 0 { DEFAULT_RECORDING } else { token };
            // SAFETY: no callback; the stream polled by the service.
            let stream = unsafe { (c.open_stream)(dev, &raw const spec, None, std::ptr::null_mut()) };
            if stream.is_null() {
                return None;
            }
            let m = Mic { c, stream };
            // SAFETY: the stream just opened.
            if !unsafe { (c.resume)(stream) } {
                return None;
            }
            Some(Box::new(m))
        }
    }
}

#[cfg(test)]
mod tests;
