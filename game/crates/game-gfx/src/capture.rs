//! Guest state capture for the differential harness (`RX_VK_ENGINE_CAPTURE`).
//!
//! `RX_VK_ENGINE_CAPTURE=<site>[,<site>...]:<dir>` writes up to [`MAX_CASES_PER_SITE`] (1,000) v1 cases per named
//! site before the port runs:
//! - `C <fn hex>` (from `Locations::func`, or `0` when unnamed);
//! - `R <n> <hex>` for `x0..x30` and `sp` (`31`);
//! - `V <n> <hex32>` for any non-zero vector register;
//! - `M <addr hex> <bytes hex>` for each 4 KiB page at a register value in the guest window and at each 8-byte word in
//!   those pages (one pointer-chase level), capped at [`MAX_PAGES_PER_CALL`] (64) pages per call;
//! - `X 0` and `E` to close the v1 block so `emu_cases.py --from <dir>` can complete each case.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::fs::{File, OpenOptions};
use std::io::{BufWriter, Write as _};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Mutex, PoisonError};

use game_sites::{SiteCx, SiteFn, SiteId};
use guest::{GuestCtx, NULL_PAGE_END};

/// Environment switch selecting sites and output folder (`<site>[,<site>...]:<dir>`).
pub const SWITCH: &str = "RX_VK_ENGINE_CAPTURE";

/// Maximum cases written per site in one run.
pub const MAX_CASES_PER_SITE: usize = 1000;

/// Maximum 4 KiB guest pages captured per call.
pub const MAX_PAGES_PER_CALL: usize = 64;

const PAGE_SIZE: u64 = 4096;
const PAGE_MASK: u64 = !(PAGE_SIZE - 1);

struct SiteCapture {
    name: String,
    static_name: Option<&'static str>,
    count: AtomicUsize,
    writer: Mutex<Option<BufWriter<File>>>,
}

struct CaptureState {
    dir: PathBuf,
    sites: Vec<SiteCapture>,
}

#[cfg(not(test))]
mod store {
    use super::*;

    static ACTIVE: AtomicBool = AtomicBool::new(false);
    static STATE: Mutex<Option<CaptureState>> = Mutex::new(None);

    pub(super) fn is_active() -> bool {
        ACTIVE.load(Ordering::Relaxed)
    }

    pub(super) fn set(next: Option<CaptureState>) {
        let mut guard = STATE.lock().unwrap_or_else(PoisonError::into_inner);
        let on = next.is_some();
        *guard = next;
        ACTIVE.store(on, Ordering::Release);
    }

    pub(super) fn with<R>(f: impl FnOnce(Option<&CaptureState>) -> R) -> R {
        let guard = STATE.lock().unwrap_or_else(PoisonError::into_inner);
        f(guard.as_ref())
    }
}

#[cfg(test)]
mod store {
    use core::cell::RefCell;

    use super::*;

    std::thread_local! {
        static ACTIVE: AtomicBool = const { AtomicBool::new(false) };
        static STATE: RefCell<Option<CaptureState>> = const { RefCell::new(None) };
    }

    pub(super) fn is_active() -> bool {
        ACTIVE.with(|a| a.load(Ordering::Relaxed))
    }

    pub(super) fn set(next: Option<CaptureState>) {
        let on = next.is_some();
        STATE.with(|s| *s.borrow_mut() = next);
        ACTIVE.with(|a| a.store(on, Ordering::Release));
    }

    pub(super) fn with<R>(f: impl FnOnce(Option<&CaptureState>) -> R) -> R {
        STATE.with(|s| f(s.borrow().as_ref()))
    }
}

/// Parses `<site>[,<site>...]:<dir>`, splitting on the first `:` so Windows drive letters in `<dir>` stay intact.
fn parse_spec(spec: &str) -> Option<(Vec<String>, PathBuf)> {
    let (sites_part, dir_part) = spec.split_once(':')?;
    let dir_str = dir_part.trim();
    if dir_str.is_empty() {
        return None;
    }
    let mut sites = Vec::new();
    for raw in sites_part.split(',') {
        let name = raw.trim();
        if !name.is_empty() && !sites.iter().any(|s| s == name) {
            sites.push(name.to_owned());
        }
    }
    if sites.is_empty() {
        return None;
    }
    Some((sites, PathBuf::from(dir_str)))
}

fn sanitize_filename(site: &str) -> String {
    let mut s: String =
        site.chars().map(|c| if c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-') { c } else { '_' }).collect();
    s.push_str(".cases");
    s
}

/// Reads `RX_VK_ENGINE_CAPTURE` via `host_sys::paths::switch` and configures the capture state.
pub fn init() {
    let Some(raw) = host_sys::paths::switch(SWITCH) else {
        store::set(None);
        return;
    };
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        store::set(None);
        return;
    }
    let Some((names, dir)) = parse_spec(trimmed) else {
        host_sys::log::warn(&format!("engine: capture: invalid {SWITCH} value {raw:?}, expected <site>[,...]:<dir>"));
        store::set(None);
        return;
    };
    let sites = names
        .into_iter()
        .map(|name| {
            let static_name = SiteId::by_name(&name).map(SiteId::name);
            SiteCapture { name, static_name, count: AtomicUsize::new(0), writer: Mutex::new(None) }
        })
        .collect();
    store::set(Some(CaptureState { dir, sites }));
}

/// Returns capture-only callbacks (`on_site`) for configured sites known to `game-sites`.
#[must_use]
pub fn sites() -> Vec<(&'static str, SiteFn)> {
    if !store::is_active() {
        return Vec::new();
    }
    store::with(|state| {
        let Some(state) = state else { return Vec::new() };
        state.sites.iter().filter_map(|s| s.static_name.map(|name| (name, on_site as SiteFn))).collect()
    })
}

/// Capture-only site callback: records the entry state when enabled and returns `0` so the lifted code runs.
pub fn on_site(cx: &mut SiteCx<'_, '_>) -> i32 {
    before(cx);
    0
}

/// Records one call at `cx`'s site before the port runs, if `RX_VK_ENGINE_CAPTURE` names that site.
pub fn before(cx: &mut SiteCx<'_, '_>) {
    if !store::is_active() {
        return;
    }
    let site = cx.site().name();
    let fn_addr = crate::locations().and_then(|l| l.func(site)).unwrap_or(0);
    record_guest(site, fn_addr, cx.guest());
}

fn try_capture_page(addr: u64, pages: &mut BTreeMap<u64, [u8; PAGE_SIZE as usize]>) {
    if pages.len() >= MAX_PAGES_PER_CALL || addr < NULL_PAGE_END {
        return;
    }
    let page = addr & PAGE_MASK;
    if page < NULL_PAGE_END || pages.contains_key(&page) {
        return;
    }
    let mut buf = [0u8; PAGE_SIZE as usize];
    if host_sys::mem::copy_out(page, &mut buf) {
        pages.insert(page, buf);
    }
}

/// Captures registers and up to [`MAX_PAGES_PER_CALL`] 4 KiB pages (direct + 1-level 8-byte pointer chase) as a v1
/// case string.
#[must_use]
pub fn format_case(fn_addr: u64, g: &GuestCtx<'_>) -> String {
    let mut out = String::new();
    let _ = writeln!(out, "C {fn_addr:x}");
    for r in 0..32 {
        let _ = writeln!(out, "R {r} {:x}", g.x(r));
    }
    for v in 0..32 {
        let [lo, hi] = g.vreg(v);
        if lo != 0 || hi != 0 {
            let _ = writeln!(out, "V {v} {hi:016x}{lo:016x}");
        }
    }

    let mut pages: BTreeMap<u64, [u8; PAGE_SIZE as usize]> = BTreeMap::new();
    for r in 0..32 {
        try_capture_page(g.x(r), &mut pages);
    }
    let level0: Vec<[u8; PAGE_SIZE as usize]> = pages.values().copied().collect();
    'chase: for page_bytes in &level0 {
        for word in page_bytes.as_chunks::<8>().0 {
            if pages.len() >= MAX_PAGES_PER_CALL {
                break 'chase;
            }
            let ptr = u64::from_le_bytes(*word);
            try_capture_page(ptr, &mut pages);
        }
    }

    for (addr, bytes) in &pages {
        let _ = write!(out, "M {addr:x} ");
        out.reserve(bytes.len() * 2 + 1);
        for &b in bytes {
            let _ = write!(out, "{b:02x}");
        }
        out.push('\n');
    }
    out.push_str("X 0\nE\n");
    out
}

fn open_site_writer(dir: &Path, site: &str) -> std::io::Result<BufWriter<File>> {
    std::fs::create_dir_all(dir)?;
    let file = OpenOptions::new().create(true).write(true).truncate(true).open(dir.join(sanitize_filename(site)))?;
    Ok(BufWriter::new(file))
}

/// Records one call for `site` with entry `fn_addr` and guest context `g` if `site` is enabled and under the limit.
pub fn record_guest(site: &str, fn_addr: u64, g: &GuestCtx<'_>) {
    if !store::is_active() {
        return;
    }
    store::with(|state| {
        let Some(state) = state else { return };
        let Some(sc) = state.sites.iter().find(|s| s.name == site) else { return };
        if sc
            .count
            .try_update(Ordering::Relaxed, Ordering::Relaxed, |c| (c < MAX_CASES_PER_SITE).then_some(c + 1))
            .is_err()
        {
            return;
        }
        let case_text = format_case(fn_addr, g);
        let mut writer_guard = sc.writer.lock().unwrap_or_else(PoisonError::into_inner);
        if writer_guard.is_none() {
            match open_site_writer(&state.dir, &sc.name) {
                Ok(w) => *writer_guard = Some(w),
                Err(e) => {
                    host_sys::log::warn(&format!("engine: capture: {}: {e}", state.dir.display()));
                    return;
                }
            }
        }
        if let Some(w) = writer_guard.as_mut() {
            let _ = w.write_all(case_text.as_bytes());
            let _ = w.flush();
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::{Ctx, fake};

    fn temp_dir(name: &str) -> PathBuf {
        let mut p = std::env::temp_dir();
        p.push(format!("longshot_gfx_capture_{}_{}", std::process::id(), name));
        let _ = std::fs::remove_dir_all(&p);
        p
    }

    #[test]
    fn parses_windows_drive_colon_and_multi_site() {
        let (sites, dir) = parse_spec("compute.f6, compute.f31 : E:/LongshotTools/cap").unwrap();
        assert_eq!(sites, ["compute.f6", "compute.f31"]);
        assert_eq!(dir, PathBuf::from("E:/LongshotTools/cap"));
        assert!(parse_spec("no_colon").is_none());
        assert!(parse_spec(":E:/dir").is_none());
        assert!(parse_spec("compute.f6:").is_none());
    }

    #[test]
    fn captures_pages_with_one_level_chase_and_caps_at_64() {
        fake::reset();
        fake::map(0x2000_0000, 0x1000);
        fake::map(0x2001_0000, 0x1000);
        fake::map(0x2002_0000, 0x1000);
        fake::write(0x2000_0010, &0x2001_0123u64.to_le_bytes());
        fake::write(0x2001_0000, &0x2002_0456u64.to_le_bytes());
        fake::write(0x2000_0018, &0x1000u64.to_le_bytes());

        let mut raw = Ctx::zeroed();
        raw.x[0] = 0x2000_0abc;
        raw.x[1] = 0x5000;
        raw.x[2] = 0x9000_0000;
        raw.x[31] = 0x2000_0ff0;
        raw.vreg[3] = [0x1122_3344_5566_7788, 0x99aa_bbcc_ddee_ff00];
        let g = GuestCtx::new(&mut raw);
        let text = format_case(0x8066_0320, &g);

        assert!(text.starts_with("C 80660320\n"));
        assert!(text.contains("R 0 20000abc\n"));
        assert!(text.contains("R 31 20000ff0\n"));
        assert!(text.contains("V 3 99aabbccddeeff001122334455667788\n"));
        assert!(text.contains("M 20000000 "));
        assert!(text.contains("M 20010000 "));
        assert!(!text.contains("M 20020000 "), "only 1 level of pointer chasing");
        assert!(text.ends_with("X 0\nE\n"));

        fake::reset();
        fake::map(0x3000_0000, 0x1000);
        for i in 1..=80u64 {
            let page = 0x3000_0000 + i * 0x1000;
            fake::map(page, 0x1000);
            fake::write(0x3000_0000 + (i - 1) * 8, &page.to_le_bytes());
        }
        let mut raw2 = Ctx::zeroed();
        raw2.x[0] = 0x3000_0000;
        let g2 = GuestCtx::new(&mut raw2);
        let text2 = format_case(0x8066_0320, &g2);
        let m_count = text2.lines().filter(|l| l.starts_with("M ")).count();
        assert_eq!(m_count, MAX_PAGES_PER_CALL);
    }

    #[test]
    fn writes_up_to_1000_cases_per_site_and_wires_callbacks() {
        fake::reset();
        let dir = temp_dir("limit");
        let spec = format!("opening.request:{}", dir.display());
        fake::set_switch(SWITCH, &spec);

        struct NoLocs;
        impl crate::Locations for NoLocs {
            fn func(&self, name: &str) -> Option<u64> {
                (name == "opening.request").then_some(0x8000_1234)
            }
        }
        let cbs = crate::callbacks(&NoLocs);
        assert_eq!(cbs.len(), 1);
        assert_eq!(cbs[0].0, "opening.request");

        let mut raw = Ctx::zeroed();
        raw.x[0] = 42;
        let g = GuestCtx::new(&mut raw);
        for _ in 0..1005 {
            record_guest("opening.request", 0x8000_1234, &g);
        }
        let written = std::fs::read_to_string(dir.join("opening.request.cases")).unwrap();
        let count = written.lines().filter(|l| l.starts_with("C ")).count();
        assert_eq!(count, MAX_CASES_PER_SITE);

        fake::reset();
        init();
        let _ = std::fs::remove_dir_all(&dir);
    }
}
