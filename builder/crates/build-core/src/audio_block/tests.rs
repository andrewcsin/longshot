//! The builder's sound game-free: the ring under a hostile writer, underruns and overruns, a device change, the
//! microphone's way back, and what the ring adds to the sound's latency (`cargo test -p build-core audio_block --
//! --nocapture` prints the numbers).

use super::*;
use std::sync::atomic::AtomicUsize;

/// A block in the test's own memory (8-aligned).
struct Mem {
    _buf: Box<[u64]>,
    view: Arc<View>,
}

fn mem() -> Mem {
    let mut buf = vec![0u64; SIZE / 8].into_boxed_slice();
    // SAFETY: SIZE bytes, 8-aligned, alive as long as Mem (the view's users are dropped first in each test).
    let view = Arc::new(unsafe { View::new(buf.as_mut_ptr().cast()) });
    Mem { _buf: buf, view }
}

/// The game's side, as host/audio_broker.c writes it.
fn game_write(v: &View, pcm: &[i16], channels: usize) -> bool {
    let frames = pcm.len() / channels;
    let w = v.get64(at::OUT_WRITE);
    let r = v.get64(at::OUT_READ);
    let q = w.wrapping_sub(r);
    if q > OUT_FRAMES || OUT_FRAMES - q < frames as u64 {
        return false;
    }
    for k in 0..frames {
        let f = ((w + k as u64) % OUT_FRAMES) as usize;
        for c in 0..channels {
            let i = f * channels + c;
            let word = OUT_AT + (i & !1) * 2;
            let old = v.get32(word).to_le_bytes();
            let s = pcm[k * channels + c].to_le_bytes();
            let mut b = old;
            b[(i & 1) * 2] = s[0];
            b[(i & 1) * 2 + 1] = s[1];
            v.set32(word, u32::from_le_bytes(b));
        }
    }
    v.set64(at::OUT_WRITE, w + frames as u64);
    true
}

fn game_open(v: &View, channels: u32, want: &str) {
    let mut id = [0u8; ID_CAP];
    id[..want.len()].copy_from_slice(want.as_bytes());
    v.write_bytes(at::OUT_WANT, &id);
    v.set32(at::OUT_CHANNELS, channels);
    v.set32(at::OUT_OPEN, 1);
    v.set32(at::OUT_SEQ, v.get32(at::OUT_SEQ) + 1);
}

/// What a test's devices opened: the device (None the default) and its channels, in order.
type Opened = Vec<(Option<u32>, u32)>;

/// A test's devices: what was opened, in order.
#[derive(Default, Clone)]
struct Fake {
    outputs: Arc<Mutex<Vec<Dev>>>,
    opened: Arc<Mutex<Opened>>,
    refuse: Arc<Mutex<Vec<u32>>>,
    mic_bytes: Arc<Mutex<Vec<u8>>>,
    mics_opened: Arc<AtomicUsize>,
    aux: Arc<Mutex<Option<Arc<AuxPuller>>>>,
}
struct FakeOut;
impl OutStream for FakeOut {}
struct FakeMic(Arc<Mutex<Vec<u8>>>);
impl MicStream for FakeMic {
    fn read(&mut self, out: &mut [u8]) -> usize {
        let mut b = self.0.lock().unwrap();
        let n = out.len().min(b.len());
        out[..n].copy_from_slice(&b[..n]);
        b.drain(..n);
        n
    }
}
impl Sound for Fake {
    fn available(&self) -> bool {
        true
    }
    fn outputs(&self) -> Vec<Dev> {
        self.outputs.lock().unwrap().clone()
    }
    fn mics(&self) -> Vec<Dev> {
        vec![Dev { id: String::new(), name: "Mic".into(), token: 7, channels: 1, container: [0; 16] }]
    }
    fn default_channels(&self) -> u32 {
        6
    }
    fn open_output(&self, token: Option<u32>, channels: u32, _: bool, _: Arc<Puller>) -> Option<Box<dyn OutStream>> {
        if token.is_some_and(|t| self.refuse.lock().unwrap().contains(&t)) {
            return None;
        }
        self.opened.lock().unwrap().push((token, channels));
        Some(Box::new(FakeOut))
    }
    fn open_aux(&self, token: u32, channels: u32, _: u32, p: Arc<AuxPuller>) -> Option<Box<dyn OutStream>> {
        self.opened.lock().unwrap().push((Some(token), channels));
        *self.aux.lock().unwrap() = Some(p);
        Some(Box::new(FakeOut))
    }
    fn open_mic(&self, _: u32, _: u32, _: u32, _: u16) -> Option<Box<dyn MicStream>> {
        self.mics_opened.fetch_add(1, Ordering::Relaxed);
        Some(Box::new(FakeMic(self.mic_bytes.clone())))
    }
}

fn dev(id: &str, token: u32) -> Dev {
    Dev { id: id.into(), name: id.into(), token, channels: 2, container: [0; 16] }
}

#[test]
fn the_layout_is_host_audio_broker_h_s() {
    let h = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../host/audio_broker.h")).unwrap();
    let def = |name: &str| -> usize {
        let line = h.lines().find(|l| l.starts_with(&format!("#define {name} "))).unwrap_or_else(|| panic!("{name}"));
        line.split_whitespace().nth(2).unwrap().parse().unwrap()
    };
    assert_eq!(def("HOS_AUDIO_BLOCK_SIZE"), SIZE);
    assert_eq!(def("HOS_AUDIO_BLOCK_VERSION"), VERSION as usize);
    assert_eq!(def("HOS_AUDIO_OUT_FRAMES") as u64, OUT_FRAMES);
    assert_eq!(def("HOS_AUDIO_OUT_MAX_CH"), OUT_MAX_CH);
    assert_eq!(def("HOS_AUDIO_OUT_AT"), OUT_AT);
    assert_eq!(def("HOS_AUDIO_MIC_AT"), MIC_AT);
    assert_eq!(def("HOS_AUDIO_MIC_BYTES") as u64, MIC_BYTES);
    assert_eq!(def("HOS_AUDIO_LIST_MAX"), LIST_MAX);
    assert_eq!(def("HOS_AUDIO_ID_CAP"), ID_CAP);
    assert_eq!(def("HOS_AUDIO_NAME_CAP"), NAME_CAP);
    assert_eq!(def("HOS_AUDIO_OUT_LIST_AT"), OUT_LIST_AT);
    assert_eq!(def("HOS_AUDIO_MIC_LIST_AT"), MIC_LIST_AT);
    assert_eq!(def("HOS_AUDIO_AUX_SLOTS"), AUX_SLOTS);
    assert_eq!(def("HOS_AUDIO_AUX_FRAMES") as u64, AUX_FRAMES);
    assert_eq!(def("HOS_AUDIO_AUX_MAX_CH"), AUX_MAX_CH);
    assert_eq!(def("HOS_AUDIO_AUX_AT"), AUX_AT);
    assert_eq!(def("HOS_AUDIO_AUX_STRIDE"), AUX_STRIDE);
    const _: () = assert!(MIC_LIST_AT + LIST_MAX * ENTRY <= AUX_AT);
    const _: () = assert!(AUX_FRAMES as usize * AUX_MAX_CH * 4 <= AUX_STRIDE);
    const _: () = assert!(AUX_AT + AUX_SLOTS * AUX_STRIDE <= SIZE);
    assert!(h.contains("HosAudioAuxGame aux[HOS_AUDIO_AUX_SLOTS];   /* 320 */") && at::aux_game(0) == 320);
    assert!(h.contains("aux_b[HOS_AUDIO_AUX_SLOTS];   /* 1096 */") && at::aux_builder(0) == 1096);
    // (no region over another, all inside)
    const _: () = assert!(OUT_AT + OUT_FRAMES as usize * OUT_MAX_CH * 2 <= MIC_AT);
    const _: () = assert!(MIC_AT + MIC_BYTES as usize <= OUT_LIST_AT);
    const _: () = assert!(OUT_LIST_AT + LIST_MAX * ENTRY <= MIC_LIST_AT);
    const _: () = assert!(MIC_LIST_AT + LIST_MAX * ENTRY <= SIZE);
    const _: () = assert!(at::DEFAULT_CHANNELS + 4 <= OUT_AT);
    // (each field's place is the struct's: the comments in the header name them)
    for (name, place) in [
        ("attached", at::ATTACHED),
        ("out_write", at::OUT_WRITE),
        ("mic_read", at::MIC_READ),
        ("out_want", at::OUT_WANT),
        ("heartbeat", at::HEARTBEAT),
        ("mic_write", at::MIC_WRITE),
        ("lists_seq", at::LISTS_SEQ),
        ("default_channels", at::DEFAULT_CHANNELS),
    ] {
        let line = h.lines().find(|l| l.contains(&format!(" {name};")) || l.contains(&format!(" {name}["))
            || l.contains(&format!(", {name};"))).unwrap_or_else(|| panic!("{name}"));
        assert!(line.contains(&format!("/* {place}")), "{name} at {place}: {line}");
    }
}

#[test]
fn the_ring_plays_what_the_game_wrote_and_silence_for_what_it_lacks() {
    let m = mem();
    let p = Puller::new(m.view.clone());
    p.start(2);
    let pcm: Vec<i16> = (0..480).map(|i| i as i16).collect();
    assert!(game_write(&m.view, &pcm, 2));
    let mut out = vec![7i16; 960];
    let f = p.fill(&mut out);
    assert_eq!((f.frames, f.short, f.resync), (240, 240, false), "an underrun: half had, half silence");
    assert_eq!(&out[..480], &pcm[..]);
    assert!(out[480..].iter().all(|&s| s == 0));
    assert_eq!(m.view.get32(at::UNDERRUNS), 1);
    assert_eq!(m.view.get64(at::OUT_READ), 240, "how far it read published");
    // (the ring's end crossed: the game's frames whole and in order)
    for round in 0..50 {
        let pcm: Vec<i16> = (0..480).map(|i| (round * 1000 + i) as i16).collect();
        assert!(game_write(&m.view, &pcm, 2));
        let mut out = vec![0i16; 480];
        assert_eq!(p.fill(&mut out).frames, 240);
        assert_eq!(out, pcm);
    }
}

#[test]
fn a_full_ring_takes_no_more_and_the_game_s_frame_is_dropped() {
    let m = mem();
    let p = Puller::new(m.view.clone());
    p.start(6);
    let frame = vec![1i16; 240 * 6];
    let mut n = 0;
    while game_write(&m.view, &frame, 6) {
        n += 1;
    }
    assert_eq!(n, 20, "100 ms of 5 ms frames: the device behind, the 21st dropped (waveOut's 10 blocks of 10 ms)");
    let mut out = vec![0i16; 480 * 6];
    assert_eq!(p.fill(&mut out).frames, 480);
    assert!(game_write(&m.view, &frame, 6), "room again");
}

#[test]
fn a_hostile_game_moves_its_write_place_anywhere_and_the_builder_resyncs() {
    let m = mem();
    let p = Puller::new(m.view.clone());
    p.start(2);
    let mut out = vec![0i16; 960];
    for w in [u64::MAX, OUT_FRAMES + 1, 1 << 40, 3] {
        m.view.set64(at::OUT_WRITE, w);
        let f = p.fill(&mut out);
        assert!(f.frames <= 480 && f.frames + f.short == 480);
    }
    // (behind what was read: a resync, not 2^64 frames)
    m.view.set64(at::OUT_WRITE, 0);
    let f = p.fill(&mut out);
    assert!(f.resync && f.frames == 0, "{f:?}");
    assert!(m.view.get32(at::OVERRUNS) >= 2);
    // (the game scribbling the builder's own read place changes nothing the builder reads by)
    m.view.set64(at::OUT_READ, 12345);
    m.view.set64(at::OUT_WRITE, 10);
    let f = p.fill(&mut out);
    assert_eq!(f.frames, 10, "read from the builder's place (0), not the block's");
}

#[test]
fn a_hostile_writer_racing_the_device_never_upsets_the_builder() {
    let m = mem();
    let view = m.view.clone();
    let p = Arc::new(Puller::new(view.clone()));
    let fake = Fake::default();
    let mut svc = Service::new(view.clone(), fake.clone());
    let stop = Arc::new(AtomicBool::new(false));
    let hostile = {
        let (view, stop) = (view.clone(), stop.clone());
        std::thread::spawn(move || {
            let mut x: u64 = 0x9e37_79b9_7f4a_7c15;
            while !stop.load(Ordering::Relaxed) {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                // (any word of the game's half and the rings, any value: the builder's half the game can write too)
                let place = (x as usize % (SIZE / 4)) * 4;
                view.set32(place, (x >> 32) as u32);
                if x.is_multiple_of(7) {
                    view.set64(at::OUT_WRITE, x);
                }
                if x.is_multiple_of(11) {
                    view.set32(at::OUT_SEQ, (x >> 8) as u32);
                }
            }
        })
    };
    let mut out = vec![0i16; 2880];
    for k in 0..20_000 {
        p.start(1 + k % 6);
        let f = p.fill(&mut out[..(1 + k % 6) * 480]);
        assert!(f.frames <= 480);
        svc.step();
    }
    stop.store(true, Ordering::Relaxed);
    hostile.join().unwrap();
    // (the strings: never past their room, never a control character)
    view.write_bytes(at::OUT_WANT, &[b'a'; ID_CAP]);
    assert_eq!(view.text(at::OUT_WANT, ID_CAP), None, "no NUL in its room: no id");
    let mut bad = [0u8; ID_CAP];
    bad[..3].copy_from_slice(b"a\nb");
    view.write_bytes(at::OUT_WANT, &bad);
    assert_eq!(view.text(at::OUT_WANT, ID_CAP), None);
    let mut bad = [0u8; ID_CAP];
    bad[..2].copy_from_slice(&[0xff, 0xfe]);
    view.write_bytes(at::OUT_WANT, &bad);
    assert_eq!(view.text(at::OUT_WANT, ID_CAP), None, "not UTF-8");
}

#[test]
fn the_game_s_open_is_served_with_its_channels_checked() {
    let m = mem();
    let fake = Fake::default();
    let mut svc = Service::new(m.view.clone(), fake.clone());
    assert_eq!(m.view.get32(at::BUILDER_STATE), SERVING);
    let mut magic = [0u8; 8];
    m.view.read_bytes(at::MAGIC, &mut magic);
    assert_eq!(&magic, b"LSAUDIO1");
    assert_eq!(m.view.get32(at::DEFAULT_CHANNELS), 6, "Auto's speakers: the default output's");
    game_open(&m.view, 99, "");
    svc.step();
    assert_eq!(m.view.get32(at::OUT_SERVED), m.view.get32(at::OUT_SEQ));
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(None, 2)), "99 channels: stereo");
    assert!(m.view.get64(at::HEARTBEAT) > 0);
}

#[test]
fn a_device_change_reopens_on_the_chosen_one_and_the_default_stands_in_until_it_is_back() {
    let m = mem();
    let fake = Fake::default();
    fake.outputs.lock().unwrap().extend([dev("sdl:pulse:Speakers", 1), dev("sdl:pulse:Headset", 2)]);
    let mut svc = Service::new(m.view.clone(), fake.clone());
    assert_eq!(m.view.get32(at::OUT_COUNT), 2);
    let mut id = [0u8; ID_CAP];
    m.view.read_bytes(OUT_LIST_AT + ENTRY, &mut id);
    assert!(id.starts_with(b"sdl:pulse:Headset\0"), "the rows' list in the block");
    game_open(&m.view, 2, "sdl:pulse:Headset");
    svc.step();
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(Some(2), 2)));
    assert_eq!(m.view.get32(at::OUT_STATE), 0);
    // (the headset taken away, the game asks again: the default stands in, said)
    fake.outputs.lock().unwrap().truncate(1);
    m.view.set32(at::LISTS_ASK, 1);
    svc.step();
    game_open(&m.view, 6, "sdl:pulse:Headset");
    svc.step();
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(None, 6)));
    assert_eq!(m.view.get32(at::OUT_STATE), FALLBACK);
    // (back: the builder goes back to it by itself)
    fake.outputs.lock().unwrap().push(dev("sdl:pulse:Headset", 3));
    for _ in 0..400 {
        svc.step();
    }
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(Some(3), 6)));
    assert_eq!(m.view.get32(at::OUT_STATE), 0);
    // (one that refuses to open: the default, and said)
    fake.refuse.lock().unwrap().push(1);
    game_open(&m.view, 2, "sdl:pulse:Speakers");
    svc.step();
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(None, 2)));
    assert_eq!(m.view.get32(at::OUT_STATE), FALLBACK);
    // (closed)
    m.view.set32(at::OUT_OPEN, 0);
    m.view.set32(at::OUT_SEQ, m.view.get32(at::OUT_SEQ) + 1);
    svc.step();
    assert_eq!(m.view.get32(at::OUT_STATE), 0);
}

#[test]
fn the_microphone_s_sound_comes_back_in_its_ring_and_a_bad_format_opens_nothing() {
    let m = mem();
    let fake = Fake::default();
    let mut svc = Service::new(m.view.clone(), fake.clone());
    assert_eq!(m.view.get32(at::MIC_COUNT), 1);
    m.view.set32(at::MIC_RATE, 48_000);
    m.view.set32(at::MIC_CHANNELS, 1);
    m.view.set32(at::MIC_FORMAT, 0x1234);
    m.view.set32(at::MIC_OPEN, 1);
    m.view.set32(at::MIC_SEQ, 1);
    svc.step();
    assert_eq!((m.view.get32(at::MIC_SERVED), m.view.get32(at::MIC_STATE)), (1, 0), "an unknown format: no microphone");
    assert_eq!(fake.mics_opened.load(Ordering::Relaxed), 0);
    m.view.set32(at::MIC_FORMAT, 0x8010);
    m.view.set32(at::MIC_SEQ, 2);
    svc.step();
    assert_eq!(m.view.get32(at::MIC_STATE), 1);
    let sent: Vec<u8> = (0..70_000u32).map(|i| (i % 251) as u8).collect();
    fake.mic_bytes.lock().unwrap().extend_from_slice(&sent);
    svc.step();
    let w = m.view.get64(at::MIC_WRITE);
    assert_eq!(w, sent.len() as u64);
    // (the newest ring's worth kept, in order)
    let mut ring = vec![0u8; MIC_BYTES as usize];
    m.view.read_bytes(MIC_AT, &mut ring);
    for k in w - 1000..w {
        assert_eq!(ring[(k % MIC_BYTES) as usize], sent[k as usize]);
    }
}

#[test]
fn ring_adds_no_latency() {
    // A game mixing 240 frames every 5 ms and a device taking 480 every 10 ms (SDL's 10 ms buffer, as host/hos_sdl.c
    // asked it): how long a frame waits in the ring, and what the handoff itself costs. The ring is the waveOut queue
    // it replaces (the same 100 ms room, the same blocks), so the wait is the two clocks' phase, as before; the
    // handoff, a few microseconds a callback, is what moving the device into the builder adds.
    let m = mem();
    let p = Arc::new(Puller::new(m.view.clone()));
    p.start(2);
    let t0 = std::time::Instant::now();
    let written = Arc::new(Mutex::new(Vec::<(u64, f64)>::new()));
    let stop = Arc::new(AtomicBool::new(false));
    let game = {
        let (view, written, stop) = (m.view.clone(), written.clone(), stop.clone());
        std::thread::spawn(move || {
            let mut n: u64 = 0;
            let mut next = std::time::Instant::now();
            while !stop.load(Ordering::Relaxed) {
                // (each frame's first sample its number: the device side finds when it was written)
                let mut pcm = vec![0i16; 480];
                pcm[0] = (n % 30000) as i16;
                if game_write(&view, &pcm, 2) {
                    written.lock().unwrap().push((n, t0.elapsed().as_secs_f64()));
                    n += 1;
                }
                next += std::time::Duration::from_millis(5);
                std::thread::sleep(next.saturating_duration_since(std::time::Instant::now()));
            }
        })
    };
    let mut waits = Vec::new();
    let mut costs = Vec::new();
    let mut next = std::time::Instant::now(); // (the device started with the game, as an open is)
    let mut out = vec![0i16; 960];
    let mut seen: u64 = 0;
    for _ in 0..200 {
        std::thread::sleep(next.saturating_duration_since(std::time::Instant::now()));
        next += std::time::Duration::from_millis(10);
        let c = std::time::Instant::now();
        let f = p.fill(&mut out);
        costs.push(c.elapsed().as_secs_f64() * 1e6);
        let now = t0.elapsed().as_secs_f64();
        let w = written.lock().unwrap();
        for k in (0..f.frames).step_by(240) {
            let num = out[k * 2] as u64;
            if let Some(&(_, at)) = w.iter().rev().find(|(n, _)| n % 30000 == num) {
                waits.push((now - at) * 1e3);
            }
            seen += 1;
        }
    }
    stop.store(true, Ordering::Relaxed);
    game.join().unwrap();
    waits.sort_by(f64::total_cmp);
    costs.sort_by(f64::total_cmp);
    let q = |v: &Vec<f64>, x: f64| v[((v.len() - 1) as f64 * x) as usize];
    println!(
        "audio ring: {seen} game frames through; wait in the ring median {:.2} ms, p99 {:.2} ms, max {:.2} ms; \
         handoff (one 10 ms callback) median {:.1} us, p99 {:.1} us",
        q(&waits, 0.5),
        q(&waits, 0.99),
        q(&waits, 1.0),
        q(&costs, 0.5),
        q(&costs, 0.99)
    );
    assert!(!waits.is_empty());
    // (a 10 ms device period: a frame waits at most about one period plus a scheduler's jitter; the median well under)
    assert!(q(&waits, 0.5) < 12.0, "median wait {:.2} ms", q(&waits, 0.5));
    assert!(q(&costs, 0.5) < 500.0, "handoff {:.1} us", q(&costs, 0.5));
}

#[test]
fn a_pad_s_side_stream_plays_through_the_builder_and_its_floats_are_checked() {
    let m = mem();
    let fake = Fake::default();
    let mut pad = dev("sdl:wasapi:DualSense", 9);
    pad.container = [7; 16];
    fake.outputs.lock().unwrap().extend([dev("sdl:wasapi:Speakers", 1), pad]);
    let mut svc = Service::new(m.view.clone(), fake.clone());
    let mut c = [0u8; 16];
    m.view.read_bytes(OUT_LIST_AT + ENTRY + ID_CAP + NAME_CAP + 8, &mut c);
    assert_eq!(c, [7; 16], "the pad's container in the list: the game finds its sound card by it");
    let g = at::aux_game(1);
    m.view.set32(g + 8, 1); // (the list's second: the pad's)
    m.view.set32(g + 12, 4);
    m.view.set32(g + 4, 1);
    m.view.set32(g, 1);
    svc.step();
    assert_eq!(fake.opened.lock().unwrap().last(), Some(&(Some(9), 4)));
    assert_eq!((m.view.get32(at::aux_builder(1)), m.view.get32(at::aux_builder(1) + 4)), (1, 1));
    let p = fake.aux.lock().unwrap().clone().unwrap();
    // (three frames written by the game: a NaN, a blast, a sample)
    let base = AUX_AT + AUX_STRIDE;
    let vals = [f32::NAN, 40.0, 0.25, -0.5, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0];
    for (i, v) in vals.iter().enumerate() {
        m.view.set32(base + i * 4, v.to_bits());
    }
    m.view.set64(g + 16, 3);
    let mut out = [9.0f32; 16];
    assert_eq!(p.fill(&mut out), 3);
    assert_eq!(&out[..4], &[0.0, 1.0, 0.25, -0.5]);
    assert!(out[12..].iter().all(|&v| v == 0.0), "the fourth frame: silence");
    assert_eq!(m.view.get64(at::aux_builder(1) + 8), 3);
    m.view.set64(g + 16, u64::MAX); // (hostile: resync, not 2^64 frames)
    assert_eq!(p.fill(&mut out), 0);
    // (an index past the list, or 9 channels: nothing opened)
    m.view.set32(g + 8, 99);
    m.view.set32(g, 2);
    svc.step();
    assert_eq!(m.view.get32(at::aux_builder(1) + 4), 0);
}

#[test]
fn windows_outputs_keep_their_endpoint_ids_and_count_speakers_by_mask() {
    let devs = vec![dev("Speakers (Realtek)", 1), dev("Scarlett 8i6", 2), dev("Twin", 3)];
    let ep = |id: &str, name: &str, ch: u32, mask: u32| Endpoint {
        id: id.into(),
        name: name.into(),
        container: [id.len() as u8; 16],
        channels: ch,
        extensible: true,
        mask,
    };
    let endpoints = [
        ep("{0.0.0.00000000}.{aaaa}", "Speakers (Realtek)", 6, 0x3f),
        ep("{0.0.0.00000000}.{bbbb}", "Scarlett 8i6", 8, 0),
        ep("{0.0.0.00000000}.{c1}", "Twin", 2, 3),
        ep("{0.0.0.00000000}.{c2}", "Twin", 2, 3),
    ];
    let got = with_endpoints(
        devs.into_iter().map(|mut d| {
            d.name = d.id.clone();
            d
        }).collect(),
        &endpoints,
    );
    assert_eq!(got[0].id, "{0.0.0.00000000}.{aaaa}", "a saved WASAPI choice is the builder's id too");
    assert_eq!(got[0].channels, 6, "5.1 by its mask");
    assert_eq!(got[1].channels, 2, "an interface's 8 outputs of no mask: stereo");
    assert_eq!(got[2].id, "Twin", "two endpoints of one name: neither guessed");
    assert_eq!(layout_channels(8, true, 0x63f), 8);
    assert_eq!(layout_channels(4, true, 0x33), 2, "quad: no centre");
    assert_eq!(layout_channels(6, false, 0x3f), 2);
}

#[test]
fn a_dropped_block_is_unmapped() {
    let b = Block::new().unwrap();
    let v = b.view.clone();
    drop(v);
    drop(b); // (unmapped: a later block maps afresh)
    let b = Block::new().unwrap();
    b.view.set32(at::ATTACHED, 1);
    assert_eq!(b.view.get32(at::ATTACHED), 1);
}
