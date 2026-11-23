//! What a compile is asked to do ([`Options`]) and the switches it reads ([`Settings`]).
//!
//! The switches are the environment's (`docs/dev/reference/build.md`, "Build switches"), read once into [`Settings`]
//! by [`Settings::from_env`], or set by the caller: nothing below reads the environment itself.

use std::path::PathBuf;

/// What the compile makes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Mode {
    /// The game: its executable and the renderer's module.
    Game,
    /// The game alone, the renderer neither compiled nor linked (`RX_GAME_ONLY`: a development pack whose change
    /// cannot reach the renderer; never a player's build).
    GameOnly,
    /// The renderer alone, no lift needed (`RX_VK_ONLY`).
    RendererOnly,
    /// Everything up to the compile, without the lift's files (no game here): what would be compiled, and which files
    /// it reads are missing. Nothing is compiled (CI's check of a player's tree).
    DryRun,
    /// The release's set of third-party objects, into this folder ([`crate::prebuilt`]): those alone compiled, nothing
    /// linked, no game needed.
    ThirdPartySet(PathBuf),
}

/// A profile build's half: count branches, or build with a profile.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Pgo {
    /// Neither.
    Off,
    /// Count branches for a profile (`=gen`).
    Generate,
    /// Build with this merged profile.
    Use(PathBuf),
}

impl Pgo {
    fn from(value: Option<String>) -> Pgo {
        match value.as_deref().map(str::trim) {
            None | Some("") => Pgo::Off,
            Some("gen") => Pgo::Generate,
            Some(p) => Pgo::Use(PathBuf::from(p)),
        }
    }
}

/// Which lifted chunks `LONGSHOT_CHUNK_OPT` sends to its level.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ChunkOpt {
    /// None: the lifted chunks at the lifted code's level.
    Off,
    /// Every one.
    All,
    /// The chunks a file names: a `code_*.c` a line, or `f_` names for the chunks that define them.
    List(PathBuf),
}

/// An optimisation level.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Level {
    /// `-O0`.
    O0,
    /// `-O1`.
    O1,
    /// `-O2`.
    O2,
    /// `-O3`.
    O3,
}

impl Level {
    /// The flag.
    pub fn flag(self) -> &'static str {
        match self {
            Level::O0 => "-O0",
            Level::O1 => "-O1",
            Level::O2 => "-O2",
            Level::O3 => "-O3",
        }
    }

    /// `O1`, `-O2`, `o3`...; `None` for anything else.
    pub fn parse(text: &str) -> Option<Level> {
        match text.trim().trim_start_matches('-').to_ascii_uppercase().as_str() {
            "O0" => Some(Level::O0),
            "O1" => Some(Level::O1),
            "O2" => Some(Level::O2),
            "O3" => Some(Level::O3),
            _ => None,
        }
    }
}

/// The build's switches.
#[derive(Clone, Debug)]
pub struct Settings {
    /// The game is built for Windows (on Windows, or `RX_TARGET=windows` with llvm-mingw).
    pub windows: bool,
    /// `LONGSHOT_MINGW`: llvm-mingw's folder, whose clang, headers and libraries build the Windows game.
    pub mingw: Option<PathBuf>,
    /// `EMSDK`: where clang and lld are looked for when not on the PATH.
    pub emsdk: PathBuf,
    /// `LONGSHOT_SYSROOT`: the root a Linux build compiles and links against (the AppImage's).
    pub sysroot: Option<PathBuf>,
    /// `RX_MARCH`: the CPU level, else this PC's CPU.
    pub march: Option<String>,
    /// `RX_CPM`: a CPM package cache, looked in first.
    pub cpm: Option<PathBuf>,
    /// `LONGSHOT_VULKAN_HEADERS`, `LONGSHOT_SPIRV_HEADERS`, `LONGSHOT_VMA_HEADERS`: a package root or its `include/`.
    pub header_dirs: [Option<PathBuf>; 3],
    /// `LONGSHOT_FFMPEG`: a prefix with FFmpeg's static libraries (Linux; else pkg-config's).
    pub ffmpeg: Option<PathBuf>,
    /// `LONGSHOT_SDL2`: `libSDL2-2.0.so.0` to put beside a Linux game.
    pub sdl2: Option<PathBuf>,
    /// `LONGSHOT_NGX_SDK`: NVIDIA's NGX SDK (DLSS).
    pub ngx_sdk: Option<PathBuf>,
    /// `LONGSHOT_FSR=1`: AMD FSR 4.
    pub fsr: bool,
    /// `LONGSHOT_TRACY=1`: a Tracy build (a developer's).
    pub tracy: bool,
    /// `LONGSHOT_TRACY_FIBERS=1`: the game's fibers told to Tracy.
    pub tracy_fibers: bool,
    /// `RX_RELEASE=1`: a release (no console window; shaders prepared before the title).
    pub release: bool,
    /// `RX_PGO`: the hot code's profile.
    pub pgo: Pgo,
    /// `RX_VK_PGO`: the renderer's profile.
    pub vk_pgo: Pgo,
    /// `RX_MARK_BITMAP` (on unless off): lifted stores mark only GPU pages.
    pub mark_bitmap: bool,
    /// The lifted code's level (today -O1). Not a switch of build.py's: see [`Settings::ir_level`].
    pub lifted_level: Level,
    /// `RX_HOT_OPT`: the hot pieces' and hot units' level (O2).
    pub hot_level: Level,
    /// `RX_A64_RT_O2` (on unless off): the shared A64 helpers at -O2.
    pub a64_rt_o2: bool,
    /// `LONGSHOT_LIGHT_PASSES` / `_KB`: lifted chunks whose largest function is under this many KB compile without
    /// -O1's module passes; `None`: off.
    pub light_passes_kb: Option<u64>,
    /// `LONGSHOT_CHUNK_OPT`.
    pub chunk_opt: ChunkOpt,
    /// `LONGSHOT_CHUNK_LEVEL` (O2).
    pub chunk_level: Level,
    /// `LONGSHOT_CHUNK_PART_MB` (6): a chunk sent to `chunk_level` is cut into parts of about this much compile cost.
    pub chunk_part_mb: u64,
    /// The new lifter's units' level (`LONGSHOT_IR_LEVEL`, default the lifted code's, as build.py compiles them).
    pub ir_level: Level,
    /// `RX_NO_ORDER`: no link order from `hot_order.txt`.
    pub no_order: bool,
    /// `LONGSHOT_MEM_GATE=0`: compilers start by the job count alone.
    pub mem_gate: bool,
    /// `LONGSHOT_OBJ_STORE`: one object store for every work folder; else the work folder's own.
    pub obj_store: Option<PathBuf>,
    /// `LONGSHOT_THIRD_PARTY_OBJECTS`: the prebuilt third-party set (`None`: the tools' own; `Some(None)`: off).
    pub third_party_objects: Option<Option<PathBuf>>,
    /// `LONGSHOT_JOBS`, as given (the driver's `--jobs` wins).
    pub jobs_env: Option<String>,
    /// `LONGSHOT_VERSION`: the release's name, else the tree's `VERSION` file or git's.
    pub version: Option<String>,
}

/// An on/off switch, the game's rule (`gpu/vk/compat/longshot_env.h`): unset, empty, 0, false, off or no is off.
pub fn on(value: Option<&str>) -> bool {
    !matches!(value.map(|v| v.trim().to_ascii_lowercase()).as_deref(), None | Some("" | "0" | "false" | "off" | "no"))
}

fn path(value: Option<String>) -> Option<PathBuf> {
    value.map(|v| v.trim().to_string()).filter(|v| !v.is_empty()).map(PathBuf::from)
}

impl Settings {
    /// The switches as the environment sets them.
    pub fn from_env() -> Settings {
        Settings::from_lookup(|name| std::env::var(name).ok())
    }

    /// The switches as `get` gives each variable (a test's table).
    pub fn from_lookup(get: impl Fn(&str) -> Option<String>) -> Settings {
        let windows = cfg!(windows) || get("RX_TARGET").is_some_and(|t| t.eq_ignore_ascii_case("windows"));
        let home = get(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).unwrap_or_default();
        let emsdk = path(get("EMSDK")).unwrap_or_else(|| {
            if cfg!(windows) { PathBuf::from(r"C:\emsdk") } else { PathBuf::from(home).join("emsdk") }
        });
        let light_passes_kb = (!matches!(
            get("LONGSHOT_LIGHT_PASSES").map(|v| v.trim().to_ascii_lowercase()).as_deref(),
            Some("0" | "false" | "off" | "no")
        ))
        .then(|| get("LONGSHOT_LIGHT_PASSES_KB").and_then(|v| v.trim().parse::<u64>().ok()).unwrap_or(1024).max(1));
        let chunk_opt = match get("LONGSHOT_CHUNK_OPT").map(|v| v.trim().to_string()) {
            None => ChunkOpt::Off,
            Some(v) if v.is_empty() || !on(Some(&v)) => ChunkOpt::Off,
            Some(v) if v.eq_ignore_ascii_case("all") => ChunkOpt::All,
            Some(v) => ChunkOpt::List(PathBuf::from(v)),
        };
        let level = |name: &str, default: Level| get(name).and_then(|v| Level::parse(&v)).unwrap_or(default);
        let third_party_objects = match get("LONGSHOT_THIRD_PARTY_OBJECTS").map(|v| v.trim().to_string()) {
            None => None,
            Some(v) if v.is_empty() => None,
            Some(v) if !on(Some(&v)) => Some(None),
            Some(v) => Some(Some(PathBuf::from(v))),
        };
        Settings {
            windows,
            mingw: if windows { path(get("LONGSHOT_MINGW")) } else { None },
            emsdk,
            sysroot: path(get("LONGSHOT_SYSROOT")),
            march: get("RX_MARCH").map(|v| v.trim().to_string()).filter(|v| !v.is_empty()),
            cpm: path(get("RX_CPM")),
            header_dirs: [
                path(get("LONGSHOT_VULKAN_HEADERS")),
                path(get("LONGSHOT_SPIRV_HEADERS")),
                path(get("LONGSHOT_VMA_HEADERS")),
            ],
            ffmpeg: path(get("LONGSHOT_FFMPEG")),
            sdl2: path(get("LONGSHOT_SDL2")),
            ngx_sdk: path(get("LONGSHOT_NGX_SDK")),
            fsr: get("LONGSHOT_FSR").as_deref() == Some("1"),
            tracy: get("LONGSHOT_TRACY").as_deref() == Some("1"),
            tracy_fibers: get("LONGSHOT_TRACY_FIBERS").as_deref() == Some("1"),
            release: get("RX_RELEASE").as_deref() == Some("1"),
            pgo: Pgo::from(get("RX_PGO")),
            vk_pgo: Pgo::from(get("RX_VK_PGO")),
            mark_bitmap: !matches!(
                get("RX_MARK_BITMAP").map(|v| v.trim().to_ascii_lowercase()).as_deref(),
                Some("0" | "off" | "false" | "no")
            ),
            lifted_level: Level::O1,
            hot_level: level("RX_HOT_OPT", Level::O2),
            a64_rt_o2: !matches!(
                get("RX_A64_RT_O2").map(|v| v.trim().to_ascii_lowercase()).as_deref(),
                Some("" | "0" | "false" | "off" | "no")
            ),
            light_passes_kb,
            chunk_opt,
            chunk_level: level("LONGSHOT_CHUNK_LEVEL", Level::O2),
            chunk_part_mb: get("LONGSHOT_CHUNK_PART_MB").and_then(|v| v.trim().parse().ok()).unwrap_or(6),
            ir_level: level("LONGSHOT_IR_LEVEL", Level::O1),
            no_order: get("RX_NO_ORDER").is_some_and(|v| !v.is_empty()),
            mem_gate: get("LONGSHOT_MEM_GATE").as_deref() != Some("0"),
            obj_store: path(get("LONGSHOT_OBJ_STORE")).filter(|p| p.as_os_str() != "0"),
            third_party_objects,
            jobs_env: get("LONGSHOT_JOBS"),
            version: get("LONGSHOT_VERSION"),
        }
    }
}

/// A compile.
#[derive(Clone, Debug)]
pub struct Options {
    /// The builder's source tree: `host/`, `gpu/`, `third_party/`, `nx2/rt`, `assets/`.
    pub root: PathBuf,
    /// The work folder: the lift's output in `sa/gen`, the build in `sa/build`.
    pub work: PathBuf,
    /// What to make.
    pub mode: Mode,
    /// Compilers at once (`--jobs`); `None`: `LONGSHOT_JOBS`, else one per CPU thread but one.
    pub jobs: Option<usize>,
    /// The lifted C was let go after the last build: its objects are taken by the kept list ([`crate::kept`]).
    pub kept_lift: bool,
    /// The object store's folder: one the builder's updates leave alone (a per-user cache the driver chooses), else
    /// `LONGSHOT_OBJ_STORE`, else the work folder's `objects/`.
    pub store: Option<PathBuf>,
    /// The switches.
    pub settings: Settings,
}

impl Options {
    /// A compile of the game in `work`, from the tree at `root`, with the environment's switches.
    pub fn new(root: impl Into<PathBuf>, work: impl Into<PathBuf>) -> Options {
        let settings = Settings::from_env();
        let mode = if on(std::env::var("RX_VK_ONLY").ok().as_deref()) {
            Mode::RendererOnly
        } else if on(std::env::var("RX_GAME_ONLY").ok().as_deref()) {
            Mode::GameOnly
        } else {
            Mode::Game
        };
        Options { root: root.into(), work: work.into(), mode, jobs: None, kept_lift: false, store: None, settings }
    }

    /// The lift's output (`<work>/sa/gen`).
    pub fn gen_dir(&self) -> PathBuf {
        self.work.join("sa").join("gen")
    }

    /// The object store's folder.
    pub fn store_dir(&self) -> PathBuf {
        self.store.clone().or_else(|| self.settings.obj_store.clone()).unwrap_or_else(|| self.work.join("objects"))
    }

    /// The build's folder (`<work>/sa/build`).
    pub fn build_dir(&self) -> PathBuf {
        self.work.join("sa").join("build")
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    fn settings(vars: &[(&str, &str)]) -> Settings {
        let m: HashMap<String, String> = vars.iter().map(|(a, b)| (a.to_string(), b.to_string())).collect();
        Settings::from_lookup(|n| m.get(n).cloned())
    }

    #[test]
    fn the_switches_read_as_build_py_reads_them() {
        let s = settings(&[]);
        assert!(s.mark_bitmap && s.a64_rt_o2 && s.mem_gate);
        assert_eq!(s.light_passes_kb, Some(1024));
        assert_eq!((s.hot_level, s.chunk_level, s.chunk_part_mb), (Level::O2, Level::O2, 6));
        assert_eq!(s.chunk_opt, ChunkOpt::Off);
        let s = settings(&[
            ("LONGSHOT_LIGHT_PASSES", "off"),
            ("RX_HOT_OPT", "O1"),
            ("RX_PGO", "gen"),
            ("RX_VK_PGO", "/p.profdata"),
            ("LONGSHOT_CHUNK_OPT", "all"),
            ("RX_A64_RT_O2", ""),
            ("LONGSHOT_THIRD_PARTY_OBJECTS", "0"),
        ]);
        assert_eq!(s.light_passes_kb, None);
        assert_eq!(s.hot_level, Level::O1);
        assert_eq!((s.pgo, s.vk_pgo), (Pgo::Generate, Pgo::Use("/p.profdata".into())));
        assert_eq!(s.chunk_opt, ChunkOpt::All);
        assert!(!s.a64_rt_o2, "RX_A64_RT_O2 set but empty is off");
        assert_eq!(s.third_party_objects, Some(None));
        assert_eq!(settings(&[("LONGSHOT_CHUNK_OPT", "no")]).chunk_opt, ChunkOpt::Off);
        assert_eq!(settings(&[("LONGSHOT_LIGHT_PASSES_KB", "x")]).light_passes_kb, Some(1024));
    }
}
