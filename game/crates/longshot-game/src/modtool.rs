//! The game binary's own command line for mod authors: `longshot mod <command>`, `longshot --version [--json]` and
//! `longshot --help` (`game_mod_tool`, which the host's main calls first, before anything of the game starts), and
//! `longshot mod format` (`game_mod_format`).
//!
//! `mod` runs mod-tools' JavaScript in QuickJS ([`script::modtool`]); this crate gives it the game's own parts
//! ([`GameParts`]: the version, the formatter, the manifest reader and the data readers of `content`).

use core::ffi::{CStr, c_char, c_int};
use std::io::Write;
use std::path::Path;
use std::sync::Arc;

use script::modtool::{self, ManifestRefusal, ManifestSummary, ToolHost};

/// The usage `longshot --help` prints.
const USAGE: &str = "\
usage: longshot [--romfs <dir>] [--user <dir>] [--mod-dev] ...    start the game
       longshot --version [--json]                                which Longshot this is
       longshot --help                                            this
       longshot mod <command> [options]                           tools for making mods (docs/modding/tools.md)

  longshot mod where [--json]      the game folder, its mods, saves, logs, SDK and the running game
  longshot mod doctor              what is there and what is missing, with what to do
  longshot mod new <name>          a new mod in mods/<owner>/<name>/ (--owner NAME)
  longshot mod run                 the game in its Dev profile, dev mode, the control bridge on
  longshot mod status [--json]     the running game and its mods
  longshot mod reload [id]         a folder mod loaded again (the mod of this folder by default)
  longshot mod log [id] [--follow] a mod's last lines, and then the new ones
  longshot mod stop                the running game closed
  longshot mod data [--json]       your own game's names as JSON (--out FILE): on this PC alone, never shared
  longshot mod format [folder]     the mod's JavaScript and TypeScript formatted (--check)
  longshot mod check [folder]      the mod checked as the game loads it (compile, link; types with a tsc)
  longshot mod lint [folder]       what the game, the launcher and the portal would say
  longshot mod pack [folder]       its .lsmod
  longshot mod types [folder]      longshot-env.d.ts (--game DIR: your game's component types too)
  longshot mod dev [folder]        each change checked, and the running game reloads it
  longshot mod test [folder]       the mod's tests against the fake game, on the game's own engine (--filter, --echo)
  longshot mod test --game         the mod's tests in this game
  longshot mod add, publish --dry-run, anim, skeleton

  longshot mod help                every command and option
";

/// The data readers' JSON at most (a whole table or flag list): the C's `mod_read_doc_json_max` limit.
const DATA_JSON: usize = 512 << 20;

/// The game's own parts the mod tool reaches (`longshot:host`).
pub struct GameParts;

impl ToolHost for GameParts {
    fn version(&self) -> String {
        host_sys::info::version()
    }

    fn format(&self, dir: &Path, check: bool) -> i32 {
        mod_format::command(dir, check)
    }

    fn manifest(&self, text: &[u8]) -> Result<ManifestSummary, ManifestRefusal> {
        match api::manifest::parse(text, api::manifest::Reader::Player) {
            Ok(m) => Ok(ManifestSummary { id: m.id, permissions: m.permissions.len() }),
            Err(e) => Err(ManifestRefusal { field: e.field.to_string(), why: e.message }),
        }
    }

    fn byml(&self, bytes: &[u8]) -> Result<String, String> {
        content::read::doc_json_max(bytes, DATA_JSON).map_err(|e| e.to_string())
    }

    fn sarc(&self, bytes: &[u8]) -> Result<Vec<(String, Vec<u8>)>, String> {
        let members = content::sarc::members(bytes).map_err(|_| "not one, or a member lies outside it".to_string())?;
        Ok(members.iter().map(|m| (String::from_utf8_lossy(m.name).into_owned(), m.data.to_vec())).collect())
    }

    fn msbt(&self, bytes: &[u8]) -> Result<Vec<(String, String)>, String> {
        let m = content::text::Msbt::read(bytes).map_err(|e| e.to_string())?;
        Ok(m.entries
            .iter()
            .filter_map(|e| {
                let label = e.label.as_ref()?;
                Some((String::from_utf8_lossy(label).into_owned(), content::read::plain(&e.text, m.encoding)))
            })
            .collect())
    }

    fn bars(&self, bytes: &[u8]) -> Result<Vec<String>, String> {
        bars_names(bytes)
    }

    fn archive_code(&self, language: &str) -> Option<String> {
        content::read::archive_code(language).map(str::to_string)
    }

    fn zstd(&self, bytes: &[u8], dictionary: Option<&[u8]>) -> Result<Vec<u8>, String> {
        zstd::decompress(bytes, dictionary)
    }
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    b.get(at..at + 4).map_or(0, |s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

/// The names of a sound archive's (BARS) assets, in its order (host/audio_source.h's table: a count at 0xc, that
/// many name hashes, then that many {AMTA offset, BWAV offset} pairs; each asset's name the last run of 4 or more name
/// characters of its AMTA block, the block bounded by the next one).
pub fn bars_names(b: &[u8]) -> Result<Vec<String>, String> {
    let n = b.len();
    if n < 0x10 || &b[..4] != b"BARS" || b[8..10] != [0xff, 0xfe] {
        return Err("not a sound archive (BARS)".into());
    }
    let count = u32_at(b, 0x0c) as usize;
    if count > (n - 0x10) / 12 {
        return Err("its table does not fit".into());
    }
    let pairs = 0x10 + 4 * count;
    let amta_of = |i: usize| u32_at(b, pairs + 8 * i) as usize;
    for i in 0..count {
        let amta = amta_of(i);
        if amta > n - 12 || &b[amta..amta + 4] != b"AMTA" {
            return Err("an asset's metadata lies outside it".into());
        }
    }
    let mut names = Vec::new();
    for i in 0..count {
        let amta = amta_of(i);
        let mut size = u32_at(b, amta + 8) as usize;
        if size < 12 || size > n - amta {
            size = n - amta;
        }
        for j in 0..count {
            for h in 0..2 {
                let other = u32_at(b, pairs + 8 * j + 4 * h) as usize;
                if other > amta && other - amta < size {
                    size = other - amta;
                }
            }
        }
        let name = asset_name(&b[amta..amta + size]);
        if !name.is_empty() {
            names.push(name);
        }
    }
    Ok(names)
}

/// An asset's name in its AMTA block: the last run of 4 or more name characters (A-Z a-z 0-9 _ - .), past the magic.
fn asset_name(amta: &[u8]) -> String {
    let is_name = |c: u8| c.is_ascii_alphanumeric() || c == b'_' || c == b'-' || c == b'.';
    let (mut best, mut run) = (None, 0usize);
    for i in 4..=amta.len() {
        if i < amta.len() && is_name(amta[i]) {
            run += 1;
            continue;
        }
        if run >= 4 {
            best = Some((i - run, run.min(127)));
        }
        run = 0;
    }
    best.map(|(at, len)| String::from_utf8_lossy(&amta[at..at + len]).into_owned()).unwrap_or_default()
}

/// zstd's decoder, which the game links (third_party/zstd, the host's): `longshot mod data` reads the player's RomFS
/// with it. A unit test links no zstd, so there it says so.
mod zstd {
    #[cfg(not(test))]
    #[allow(unsafe_code)]
    pub(super) fn decompress(src: &[u8], dict: Option<&[u8]>) -> Result<Vec<u8>, String> {
        use core::ffi::{CStr, c_char, c_void};

        #[repr(C)]
        struct InBuffer {
            src: *const c_void,
            size: usize,
            pos: usize,
        }
        #[repr(C)]
        struct OutBuffer {
            dst: *mut c_void,
            size: usize,
            pos: usize,
        }
        unsafe extern "C" {
            fn ZSTD_createDCtx() -> *mut c_void;
            fn ZSTD_freeDCtx(dctx: *mut c_void) -> usize;
            fn ZSTD_DCtx_loadDictionary(dctx: *mut c_void, dict: *const c_void, size: usize) -> usize;
            fn ZSTD_decompressStream(dctx: *mut c_void, output: *mut OutBuffer, input: *mut InBuffer) -> usize;
            fn ZSTD_isError(code: usize) -> u32;
            fn ZSTD_getErrorName(code: usize) -> *const c_char;
        }
        // SAFETY: zstd's own API: a context made and freed here; the buffers point into slices that live for the calls
        // and say their own sizes; an error's name is a static string of zstd's.
        unsafe {
            let z = ZSTD_createDCtx();
            if z.is_null() {
                return Err("zstd: out of memory".into());
            }
            let name = |r: usize| CStr::from_ptr(ZSTD_getErrorName(r)).to_string_lossy().into_owned();
            if let Some(d) = dict {
                let r = ZSTD_DCtx_loadDictionary(z, d.as_ptr().cast(), d.len());
                if ZSTD_isError(r) != 0 {
                    let why = name(r);
                    ZSTD_freeDCtx(z);
                    return Err(why);
                }
            }
            let mut out = vec![0u8; src.len().saturating_mul(4).saturating_add(4096)];
            let mut len = 0usize;
            let mut input = InBuffer { src: src.as_ptr().cast(), size: src.len(), pos: 0 };
            let result = loop {
                if len == out.len() {
                    out.resize(out.len() * 2, 0);
                }
                let mut o = OutBuffer { dst: out.as_mut_ptr().add(len).cast(), size: out.len() - len, pos: 0 };
                let r = ZSTD_decompressStream(z, &raw mut o, &raw mut input);
                len += o.pos;
                if ZSTD_isError(r) != 0 {
                    break Err(name(r));
                }
                if input.pos == input.size && (r == 0 || o.pos < o.size) {
                    // (all the input taken: the frames at their end, or one cut short)
                    break if r == 0 { Ok(()) } else { Err("zstd: not a whole zstd frame".to_string()) };
                }
            };
            ZSTD_freeDCtx(z);
            result.map(|()| {
                out.truncate(len);
                out
            })
        }
    }

    #[cfg(test)]
    pub(super) fn decompress(_src: &[u8], _dict: Option<&[u8]>) -> Result<Vec<u8>, String> {
        Err("zstd: not linked in a unit test".into())
    }
}

/// Windows: the release game is a GUI program, with no console. For these commands its output goes where the caller
/// pointed it (a pipe or a file it was given is kept); else the parent's console is attached (a terminal), else one is
/// made. Elsewhere nothing to do.
#[cfg(windows)]
fn console_up() {
    use core::ffi::c_void;
    unsafe extern "system" {
        fn GetStdHandle(which: u32) -> *mut c_void;
        fn GetFileType(handle: *mut c_void) -> u32;
        fn AttachConsole(pid: u32) -> i32;
        fn AllocConsole() -> i32;
        fn SetConsoleOutputCP(cp: u32) -> i32;
    }
    const STD_OUTPUT_HANDLE: u32 = -11i32 as u32;
    const STD_ERROR_HANDLE: u32 = -12i32 as u32;
    const ATTACH_PARENT_PROCESS: u32 = u32::MAX;
    const CP_UTF8: u32 = 65001;
    // SAFETY: plain calls on this process's standard handles and console.
    unsafe {
        let given = |which| {
            let h = GetStdHandle(which);
            !h.is_null() && h as isize != -1 && GetFileType(h) != 0
        };
        if !given(STD_OUTPUT_HANDLE) || !given(STD_ERROR_HANDLE) {
            if AttachConsole(ATTACH_PARENT_PROCESS) == 0 {
                AllocConsole();
            }
            SetConsoleOutputCP(CP_UTF8);
        }
    }
}

#[cfg(not(windows))]
fn console_up() {}

/// A JSON string's text (quotes and backslashes escaped), for `--version --json`.
fn json_text(s: &str) -> String {
    serde_json::to_string(s).unwrap_or_else(|_| "\"\"".into())
}

/// The command line `longshot <args...>` when it is the tools': its exit code, `None` for anything else (the game
/// starts). `args` is the whole command line, the exe first.
pub fn tool_command(args: &[String]) -> Option<i32> {
    let first = args.get(1)?.as_str();
    if !matches!(first, "mod" | "--version" | "--help" | "-h") {
        return None;
    }
    console_up();
    if first == "--help" || first == "-h" {
        let _ = std::io::stdout().lock().write_all(USAGE.as_bytes());
        return Some(0);
    }
    if first == "--version" {
        let version = host_sys::info::version();
        let api = api::bindings::API_VERSION;
        let mut out = std::io::stdout().lock();
        if args.get(2).is_some_and(|a| a == "--json") {
            let (_, sdk) = modtool::sdk_entry();
            let dir = modtool::game_dir().map(|d| d.display().to_string()).unwrap_or_default();
            let _ = writeln!(
                out,
                "{{\"version\":{},\"modsApi\":{},\"gameDir\":{},\"sdk\":{sdk}}}",
                json_text(&version),
                json_text(api),
                json_text(&dir)
            );
        } else {
            let _ = writeln!(out, "Longshot {version} (mods API {api})");
        }
        return Some(0);
    }
    // (format needs no SDK: the formatter is this binary's own)
    if args.get(2).is_some_and(|c| c == "format") && !modtool::sdk_entry().1 {
        let check = args.iter().skip(3).any(|a| a == "--check");
        let dir = args.iter().skip(3).find(|a| !a.starts_with('-')).map_or(".", String::as_str);
        return Some(mod_format::command(Path::new(dir), check));
    }
    match modtool::run(Arc::new(GameParts), args.to_vec()) {
        Ok(code) => Some(code),
        Err(e) => {
            eprintln!("longshot mod: {e}");
            Some(e.exit_code())
        }
    }
}

/// `longshot mod ...`, `longshot --version [--json]` and `longshot --help`: the host's main calls this first, with its
/// own `argc` and `argv`. The command's exit code, or -1 when the command line is not the tools' (the game starts).
///
/// # Safety
///
/// `argv` must be null or hold `argc` pointers, each null or a NUL-terminated string (UTF-8; on Windows the host's
/// main passes its narrowed UTF-8 command line).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_tool(argc: c_int, argv: *const *const c_char) -> c_int {
    if argv.is_null() || argc < 2 {
        return -1;
    }
    let n = usize::try_from(argc).unwrap_or(0);
    let args: Vec<String> = (0..n)
        .map(|i| {
            // SAFETY: the caller's contract: argc pointers, each null or a C string.
            let p = unsafe { *argv.add(i) };
            if p.is_null() {
                String::new()
            } else {
                // SAFETY: as above.
                unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
            }
        })
        .collect();
    // (the game's own start: dev mode is `--mod-dev` on its command line, which `longshot mod run` passes)
    if args.iter().skip(1).any(|a| a == "--mod-dev") {
        crate::runtime::set_dev_mode(true);
    }
    tool_command(&args).unwrap_or(-1)
}

/// `longshot mod format <dir> [--check]`: the mod's JavaScript and TypeScript formatted (the crate `mod-format`), its
/// lines printed to the standard output and error; the command's exit code (0, 1 not formatted or failed, 2 the
/// options could not be read).
///
/// # Safety
///
/// `dir` must be null or a NUL-terminated UTF-8 path.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_format(dir: *const c_char, check: c_int) -> c_int {
    if dir.is_null() {
        return 2;
    }
    // SAFETY: the caller's contract.
    let Ok(dir) = unsafe { CStr::from_ptr(dir) }.to_str() else { return 2 };
    mod_format::command(Path::new(dir), check != 0)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn args(a: &[&str]) -> Vec<String> {
        a.iter().map(ToString::to_string).collect()
    }

    #[test]
    fn only_the_tools_command_lines_are_taken() {
        assert_eq!(tool_command(&args(&["longshot"])), None);
        assert_eq!(tool_command(&args(&["longshot", "--romfs", "x"])), None);
        assert_eq!(tool_command(&args(&["longshot", "--help"])), Some(0));
        assert_eq!(tool_command(&args(&["longshot", "--version"])), Some(0));
    }

    #[test]
    fn a_game_without_its_sdk_says_so() {
        // (the test binary's folder has no sdk/; with LONGSHOT_SDK set the run is that SDK's, so not asked then)
        if std::env::var_os("LONGSHOT_SDK").is_none() {
            assert_eq!(tool_command(&args(&["longshot", "mod", "where"])), Some(2));
        }
    }

    #[test]
    fn game_mod_tool_reads_a_c_command_line() {
        let a = [c"longshot".as_ptr(), c"--help".as_ptr()];
        // SAFETY: two C strings.
        assert_eq!(unsafe { game_mod_tool(2, a.as_ptr()) }, 0);
        let b = [c"longshot".as_ptr(), c"--romfs".as_ptr()];
        // SAFETY: two C strings.
        assert_eq!(unsafe { game_mod_tool(2, b.as_ptr()) }, -1);
        // SAFETY: null is refused before it is read.
        assert_eq!(unsafe { game_mod_tool(2, std::ptr::null()) }, -1);
    }

    fn bars(names: &[&str]) -> Vec<u8> {
        let count = names.len();
        let mut b = Vec::new();
        b.extend_from_slice(b"BARS");
        b.extend_from_slice(&0u32.to_le_bytes());
        b.extend_from_slice(&[0xff, 0xfe, 0, 0]);
        b.extend_from_slice(&(count as u32).to_le_bytes());
        b.extend(std::iter::repeat_n(0u8, 4 * count));
        let table = b.len();
        b.extend(std::iter::repeat_n(0u8, 8 * count));
        for (i, name) in names.iter().enumerate() {
            let at = b.len() as u32;
            let mut block = b"AMTA".to_vec();
            block.extend_from_slice(&[0; 4]);
            let size = (12 + 4 + name.len() + 1) as u32;
            block.extend_from_slice(&size.to_le_bytes());
            block.extend_from_slice(&[1, 2, 3, 4]);
            block.extend_from_slice(name.as_bytes());
            block.push(0);
            b.extend_from_slice(&block);
            b[table + 8 * i..table + 8 * i + 4].copy_from_slice(&at.to_le_bytes());
            b[table + 8 * i + 4..table + 8 * i + 8].copy_from_slice(&u32::MAX.to_le_bytes());
        }
        b
    }

    #[test]
    fn a_sound_archives_names_are_read() {
        assert_eq!(bars_names(&bars(&["SE_Bomb", "BGM_Field"])).unwrap(), ["SE_Bomb", "BGM_Field"]);
        assert!(bars_names(b"BARS").is_err());
        assert!(bars_names(&[0u8; 32]).is_err());
    }

    #[test]
    fn a_manifest_that_is_not_json_is_refused() {
        let r = GameParts.manifest(b"not json").unwrap_err();
        assert!(!r.why.is_empty());
    }
}
