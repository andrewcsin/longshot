//! Every unit the compile builds, with its compiler and flags, and the two links (`build.py`'s `main` up to the compile).
//!
//! The game's executable is the lift's output (the lifted units and the lift's tables), the runtime in `host/`, and the
//! libraries it uses (libopus, zstd's decoder, Tracy's client in a Tracy build). The renderer, `longshot_vk.so` /
//! `longshot_vk.dll`, is a module of its own: `gpu/vk` with Eden's shader recompiler, sirit, Dear ImGui, ReShade's FX
//! compiler and zbic's zstd.
//!
//! The flags are today's (build.py's) unless said otherwise below; where a flag only existed to put something in
//! build.py's object keys (a profile's hash, the include order, the splitter's hash), it is left off the command and
//! the thing itself goes in the key ([`Unit::extra`]), as the compiled code is the same.

use crate::lifted;
use crate::options::{ChunkOpt, Level, Mode, Options, Pgo, Settings};
use crate::packages;
use crate::toolchain::Toolchain;
use build_core::{Error, IoContext, Result};
use std::path::{Path, PathBuf};

/// Which module a unit's object goes into.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Module {
    /// The game's executable.
    Game,
    /// The renderer's module.
    Renderer,
}

/// What a unit is, for its memory need, its time estimate and the failure's account.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// The old lifter's C chunk (`code_NNN.c`).
    LiftedC,
    /// The old lifter's hot piece (`code_hot*.c`).
    LiftedHotC,
    /// The new lifter's LLVM IR unit (`lifted_*.ll`).
    LiftedIr,
    /// The new lifter's hot unit (`lifted_hot_*.ll`).
    LiftedHotIr,
    /// The lift's other C: its tables, stubs, the runtime it is compiled against.
    LiftC,
    /// A source of the tree (host/, gpu/vk's own files).
    Tree,
    /// Third-party code (Eden's recompiler, sirit, Dear ImGui, zstd, libopus, ReShade's FX compiler, Tracy).
    ThirdParty,
    /// A file the build wrote (the fonts, the adapted preprocessor).
    Generated,
}

impl Kind {
    /// Whether the lift wrote it (a failure there may be the lift's: the driver lifts again).
    pub fn from_lift(self) -> bool {
        matches!(self, Kind::LiftedC | Kind::LiftedHotC | Kind::LiftedIr | Kind::LiftedHotIr | Kind::LiftC)
    }
}

/// A lifted file the last build let go ([`crate::kept`]): what was recorded of it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KeptFile {
    /// Its content's hash.
    pub sha1: String,
    /// Its size.
    pub size: u64,
    /// Its largest function, in bytes.
    pub largest: u64,
}

/// One compile.
#[derive(Clone, Debug)]
pub struct Unit {
    /// What the unit is called in the log and the events: its source's file name.
    pub name: String,
    /// Its module.
    pub module: Module,
    /// What it is.
    pub kind: Kind,
    /// The compiler.
    pub compiler: PathBuf,
    /// The source.
    pub source: PathBuf,
    /// The object, in the build's `obj/`.
    pub object: PathBuf,
    /// The flags (the depfile's are added by the compile).
    pub flags: Vec<String>,
    /// What the key holds besides the flags, the source and the headers (a profile's content).
    pub extra: Vec<(String, Vec<u8>)>,
    /// Whether the compile writes a depfile (every C and C++ unit; not LLVM IR, which includes nothing).
    pub depfile: bool,
    /// Whether the release's prebuilt set may hold its object.
    pub third_party: bool,
    /// The lifted source is not on disk: what the kept list says of it.
    pub kept: Option<KeptFile>,
}

/// The folders of the tree and the build.
#[derive(Clone, Debug)]
pub struct Layout {
    /// The tree.
    pub root: PathBuf,
    /// The work folder.
    pub work: PathBuf,
    /// The lift's output.
    pub gen_dir: PathBuf,
    /// The build's folder.
    pub out: PathBuf,
    /// The objects.
    pub obj: PathBuf,
    /// The files the build writes for the renderer.
    pub made: PathBuf,
    /// The runtime written from a64-kit's (`rt64/`).
    pub rt64: PathBuf,
}

impl Layout {
    /// The layout of a compile.
    pub fn of(o: &Options) -> Layout {
        let out = o.build_dir();
        Layout {
            root: o.root.clone(),
            work: o.work.clone(),
            gen_dir: o.gen_dir(),
            obj: out.join("obj"),
            made: out.join("gen"),
            rt64: out.join("rt64"),
            out,
        }
    }

    fn r(&self, rel: &str) -> PathBuf {
        self.root.join(rel)
    }
}

/// What the plan worked out beside the units.
#[derive(Clone, Debug, Default)]
pub struct Plan {
    /// The units, in link order.
    pub units: Vec<Unit>,
    /// The renderer's header packages (Vulkan, SPIR-V, VMA), when the renderer is built.
    pub vk_headers: Option<[PathBuf; 3]>,
    /// FFmpeg on Windows (the CPM cache's).
    pub ffmpeg_windows: Option<PathBuf>,
    /// FFmpeg's link flags on Linux.
    pub ffmpeg_linux_libs: Vec<String>,
    /// dav1d on Windows.
    pub dav1d: Option<PathBuf>,
    /// NVIDIA's NGX SDK, when DLSS is built.
    pub ngx: Option<PathBuf>,
    /// Whether the game's executable is linked.
    pub link_game: bool,
    /// Whether a lifted chunk was cut into parts (then no kept list: the parts are not the chunk's object).
    pub cut: bool,
    /// The log's lines about the plan.
    pub notes: Vec<String>,
}

fn s(v: &[&str]) -> Vec<String> {
    v.iter().map(|x| x.to_string()).collect()
}

fn inc(p: &Path) -> String {
    format!("-I{}", p.display())
}

fn sorted_files(dir: &Path, keep: impl Fn(&str) -> bool) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(dir)
        .map(|r| r.flatten().filter(|e| e.path().is_file()).map(|e| e.path()).collect())
        .unwrap_or_default();
    v.retain(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(&keep));
    v.sort();
    v
}

fn file_name(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

/// The light passes: the module passes -O1 runs that LLVM marks optional, turned off for ordinary lifted chunks
/// (measured on single chunks: -21..-34 % compile time, +3..5 % code, the same peak memory; -O1's inliner barely
/// inlines lifted code). A chunk with a function of `light_passes_kb` or more keeps them: without the module passes a
/// giant's later passes blow up.
pub const LIGHT_PASSES: [&str; 14] = [
    "ipsccp",
    "called-value-propagation",
    "globalopt",
    "openmp-opt",
    "deadargelim",
    "globaldce",
    "elim-avail-extern",
    "rpo-function-attrs",
    "function-attrs",
    "constmerge",
    "cg-profile",
    "rel-lookup-table-converter",
    "inline",
    "inliner-ml-advisor-release",
];

/// The light passes' flags (the option prints a line per pass and function without the second).
pub fn light_flags() -> Vec<String> {
    vec![
        "-mllvm".into(),
        format!("-opt-disable={}", LIGHT_PASSES.join(",")),
        "-mllvm".into(),
        "-opt-bisect-verbose=false".into(),
    ]
}

/// `flags` with the level `from` replaced by `to`.
fn relevel(flags: &[String], from: Level, to: Level) -> Vec<String> {
    flags.iter().map(|f| if f == from.flag() { to.flag().to_string() } else { f.clone() }).collect()
}

/// The lifted C's chunks `LONGSHOT_CHUNK_OPT` selects (`None`: none; `Some(None)`: all).
fn chunk_selection(s: &Settings, gen_dir: &Path) -> Result<Option<Option<Vec<String>>>> {
    match &s.chunk_opt {
        ChunkOpt::Off => Ok(None),
        ChunkOpt::All => Ok(Some(None)),
        ChunkOpt::List(file) => {
            let text = std::fs::read_to_string(file).map_err(|e| {
                Error::player(
                    "chunk_opt_unreadable",
                    format!("LONGSHOT_CHUNK_OPT: cannot read {} ({e})", file.display()),
                )
            })?;
            let (mut chunks, mut want) = (Vec::new(), std::collections::HashSet::new());
            for n in text.lines().map(str::trim).filter(|l| !l.is_empty()) {
                if n.starts_with("code_") {
                    chunks.push(n.to_string());
                } else {
                    want.insert(n.as_bytes().to_vec());
                }
            }
            if !want.is_empty() {
                for p in sorted_files(gen_dir, |n| n.starts_with("code_") && n.ends_with(".c")) {
                    let name = file_name(&p);
                    if chunks.contains(&name) {
                        continue;
                    }
                    let text = std::fs::read(&p).at(&p)?;
                    if lifted::definitions(&text).iter().any(|d| want.contains(d.name(&text))) {
                        chunks.push(name);
                    }
                }
            }
            Ok(Some(Some(chunks)))
        }
    }
}

/// Context for the plan: what it reads besides the options.
pub struct Inputs<'a> {
    /// The compile.
    pub options: &'a Options,
    /// The tools.
    pub tc: &'a Toolchain,
    /// The folders.
    pub layout: &'a Layout,
    /// The lifted files the last build let go, when the lifted C is not on disk.
    pub kept: &'a std::collections::BTreeMap<String, KeptFile>,
    /// Whether the compiler takes the light passes' flags.
    pub light_ok: bool,
    /// A lifted file's largest function (from the state, or read).
    pub largest: &'a dyn Fn(&Path) -> Result<u64>,
    /// The version line's define.
    pub version: String,
    /// The shader translator's stamp (when the renderer is built).
    pub shader_stamp: Option<String>,
}

/// The plan of a compile.
pub fn plan(i: &Inputs) -> Result<Plan> {
    let (o, tc, l) = (i.options, i.tc, i.layout);
    let st = &o.settings;
    let linux = !tc.windows;
    let mut p = Plan::default();
    let tp_cpu = &tc.third_party_cpu;
    let with_lift = !matches!(o.mode, Mode::RendererOnly);
    let game = !matches!(o.mode, Mode::RendererOnly);
    let renderer = matches!(o.mode, Mode::Game | Mode::RendererOnly | Mode::DryRun | Mode::ThirdPartySet(_));
    let gen_dir = &l.gen_dir;
    let unit = |name: String, module, kind, cc: &Path, src: PathBuf, obj: &str, flags: Vec<String>| Unit {
        name,
        module,
        kind,
        compiler: cc.to_path_buf(),
        source: src,
        object: l.obj.join(obj),
        flags,
        extra: Vec::new(),
        depfile: true,
        third_party: false,
        kept: None,
    };

    // ---- the lift's output
    let base = [tc.target.clone(), tc.cpu.clone()].concat();
    let mut fl = base.clone();
    fl.extend([inc(&l.rt64), inc(gen_dir), inc(&l.r("third_party/a64-kit/rt"))]);
    // (the old lifter's C includes headers of nx2/rt; the new lifter's IR includes nothing)
    fl.push(inc(&l.r("nx2/rt")));
    fl.extend(s(&["-Wno-everything", "-fno-strict-aliasing", "-mcx16", st.lifted_level.flag(), "-g0"]));
    // (LoopRotate's header copies capped: most of the compile time in goto-dense giants otherwise; capture tracking
    // past LLVM's 100 uses: the context parameter is noescape)
    fl.extend(s(&["-mllvm", "-rotation-max-header-size=0", "-ffunction-sections"]));
    fl.extend(s(&["-mllvm", "-capture-tracking-max-uses-to-explore=5000", "-DA64_POLLING", "-DA64_WRITE_TRACK"]));
    if st.mark_bitmap {
        fl.push("-DA64_MARK_BITMAP".into());
    }
    let lifted_level = st.lifted_level;
    let mut hot_fl = relevel(&fl, lifted_level, st.hot_level);
    let mut hot_extra = Vec::new();
    match &st.pgo {
        Pgo::Off => {}
        // (counted at -O1, which builds much sooner; the counters are placed before the optimiser, so a profile from it
        // fits the -O2 build)
        Pgo::Generate => {
            hot_fl = relevel(&hot_fl, Level::O2, Level::O1);
            hot_fl.extend(s(&["-fprofile-instr-generate", "-mllvm", "-disable-vp=true"]));
        }
        Pgo::Use(prof) => {
            let bytes = std::fs::read(prof).at(prof)?;
            hot_fl.push(format!("-fprofile-instr-use={}", prof.display()));
            // (the profile's content in the key, not its path: an update with a new profile at the same path builds again)
            hot_extra.push(("profile".to_string(), sha1_smol::Sha1::from(&bytes).digest().to_string().into_bytes()));
        }
    }
    let rt_fl = if st.a64_rt_o2 { relevel(&fl, lifted_level, Level::O2) } else { fl.clone() };
    p.notes.push(format!(
        "shared A64 runtime helpers at {} (RX_A64_RT_O2=0: the lifted code's level)",
        if st.a64_rt_o2 { "O2" } else { lifted_level.flag() }
    ));
    // (the new lifter's IR: the lifted flags that reach code generation; -I and -D mean nothing to IR)
    let ir_fl: Vec<String> = fl
        .iter()
        .filter(|f| !f.starts_with("-I") && !f.starts_with("-D") && *f != "-fno-strict-aliasing")
        .map(|f| if f == lifted_level.flag() { st.ir_level.flag().to_string() } else { f.clone() })
        .collect();
    let ir_hot_fl = relevel(&ir_fl, st.ir_level, st.hot_level);
    let light_kb = st.light_passes_kb.filter(|_| i.light_ok);
    let chunks_sel = chunk_selection(st, gen_dir)?;
    let part_mb = if chunks_sel.is_some() && i.kept.is_empty() { st.chunk_part_mb } else { 0 };
    let mut light_names = Vec::new();

    if with_lift {
        let mut lifted: Vec<(PathBuf, Option<KeptFile>)> =
            sorted_files(gen_dir, |n| n.starts_with("code_") && n.ends_with(".c"))
                .into_iter()
                .map(|p| (p, None))
                .collect();
        lifted.extend(
            sorted_files(gen_dir, |n| n.starts_with("lifted_") && n.ends_with(".ll")).into_iter().map(|p| (p, None)),
        );
        if o.kept_lift && lifted.is_empty() {
            lifted = i.kept.iter().map(|(n, k)| (gen_dir.join(n), Some(k.clone()))).collect();
        }
        for (src, kept) in lifted {
            let name = file_name(&src);
            let stem = name.rsplit_once('.').map_or(name.as_str(), |x| x.0).to_string();
            let mut u =
                unit(name.clone(), Module::Game, Kind::LiftedC, &tc.cc, src.clone(), &format!("{stem}.o"), fl.clone());
            if name.starts_with("lifted_hot_") && name.ends_with(".ll") {
                // (the guest profile's hottest: branch weights and entry counts are in the IR itself)
                (u.kind, u.flags, u.depfile) = (Kind::LiftedHotIr, ir_hot_fl.clone(), false);
            } else if name.ends_with(".ll") {
                (u.kind, u.flags, u.depfile) = (Kind::LiftedIr, ir_fl.clone(), false);
            } else if name.starts_with("code_hot") {
                (u.kind, u.flags, u.extra) = (Kind::LiftedHotC, hot_fl.clone(), hot_extra.clone());
            } else {
                let selected = chunks_sel.as_ref().is_some_and(|sel| sel.as_ref().is_none_or(|v| v.contains(&name)));
                if selected {
                    u.flags = relevel(&fl, lifted_level, st.chunk_level);
                    if part_mb > 0
                        && let Some(parts) = chunk_parts(&src, part_mb, &l.out.join("split"))?
                    {
                        p.cut = true;
                        for (n, part) in parts.into_iter().enumerate() {
                            let mut pu = u.clone();
                            pu.name = file_name(&part);
                            pu.source = part;
                            pu.object = l.obj.join(format!("{stem}.p{n}.o"));
                            pu.extra.push(("chunk part".into(), format!("{part_mb}").into_bytes()));
                            p.units.push(pu);
                        }
                        continue;
                    }
                } else if let Some(kb) = light_kb {
                    let largest = match &kept {
                        Some(k) => k.largest,
                        None => (i.largest)(&src)?,
                    };
                    if largest < kb * 1024 {
                        u.flags.extend(light_flags());
                        light_names.push(name.clone());
                    }
                }
            }
            u.kept = kept;
            p.units.push(u);
        }
        let mut lift_c: Vec<PathBuf> =
            ["a64_table.c", "a64_hooks.c", "a64_suyu.c"].iter().map(|f| gen_dir.join(f)).collect();
        lift_c.push(l.rt64.join("a64_rt.c"));
        lift_c.extend(["a64_stubs.c", "hos_image.c", "nvn2_exports.c"].iter().map(|f| gen_dir.join(f)));
        for src in lift_c {
            let name = file_name(&src);
            let flags = if name == "a64_rt.c" || name == "a64_suyu.c" { rt_fl.clone() } else { fl.clone() };
            let obj = format!("{}.o", &name[..name.len() - 2]);
            p.units.push(unit(name, Module::Game, Kind::LiftC, &tc.cc, src, &obj, flags));
        }
    }
    if let Some(sel) = &chunks_sel {
        let level = st.chunk_level.flag();
        p.notes.push(match sel {
            None => format!("LONGSHOT_CHUNK_OPT=all: every lifted chunk at {level}"),
            Some(v) => format!("LONGSHOT_CHUNK_OPT: {} lifted chunks at {level}: {}", v.len(), v.join(" ")),
        });
    }
    if let Some(kb) = light_kb {
        p.notes.push(format!(
            "{} lifted chunks without -O1's module passes (LONGSHOT_LIGHT_PASSES, functions under {kb} KB): {}",
            light_names.len(),
            light_names.join(" ")
        ));
    }

    // ---- the runtime (host/), and what only it uses
    let dirs = packages::cpm_dirs(st, &l.root, &l.work);
    let host = l.r("host");
    let posix = host.join("posix");
    let tracy_public = l.r("third_party/tracy/public");
    let mut tracy_flags = Vec::new();
    if st.tracy {
        if st.tracy_fibers {
            tracy_flags.push("-DTRACY_FIBERS".to_string());
        }
        tracy_flags.extend(s(&[
            "-DTRACY_ENABLE",
            "-DTRACY_ON_DEMAND",
            "-DTRACY_ONLY_LOCALHOST",
            "-DTRACY_NO_BROADCAST",
            "-DTRACY_NO_CRASH_HANDLER",
            "-DTRACY_NO_CODE_TRANSFER",
            "-DTRACY_DELAYED_INIT",
            "-DTRACY_MANUAL_LIFETIME",
            "-fno-omit-frame-pointer",
        ]));
        tracy_flags.push(inc(&tracy_public));
    }
    if game {
        p.link_game = matches!(o.mode, Mode::Game | Mode::GameOnly);
        if linux {
            match packages::ffmpeg_linux(st) {
                Ok((c, libs)) => {
                    p.ffmpeg_linux_libs = libs;
                    p.notes.push(format!("FFmpeg: {}", c.join(" ")));
                    plan_host(i, &mut p, &host, &posix, &tracy_flags, &c, &dirs)?;
                }
                Err(missing) => {
                    if matches!(o.mode, Mode::ThirdPartySet(_)) {
                        plan_host(i, &mut p, &host, &posix, &tracy_flags, &[], &dirs)?;
                    } else {
                        return Err(Error::player("ffmpeg_missing", missing.join(" ")));
                    }
                }
            }
        } else {
            p.ffmpeg_windows = packages::ffmpeg_windows(&dirs);
            plan_host(i, &mut p, &host, &posix, &tracy_flags, &[], &dirs)?;
        }
        let cc = &tc.cc;
        if st.tracy {
            p.notes.push(
                "the game: with the Tracy profiler's client (LONGSHOT_TRACY: 127.0.0.1 only, a developer's build)"
                    .into(),
            );
            let mut f = base.clone();
            f.extend(s(&["-std=c++17", "-O2", "-g0", "-DNDEBUG", "-Wno-everything"]));
            f.extend(tracy_flags.iter().cloned());
            f.push("-DTRACY_EXPORTS".into());
            let mut u = unit(
                "TracyClient.cpp".into(),
                Module::Game,
                Kind::ThirdParty,
                &tc.cxx,
                tracy_public.join("TracyClient.cpp"),
                "host_tracy_client.o",
                f,
            );
            u.third_party = false; // (Tracy builds are a developer's: not in the release's set)
            p.units.push(u);
        }
        // (libopus 1.5.2: nn::codec's Opus decoder, host/nn_codec.c)
        let opus = l.r("third_party/opus");
        let mut of = [tc.target.clone(), tp_cpu.clone()].concat();
        of.extend(s(&[
            "-O2",
            "-g0",
            "-Wno-everything",
            "-DOPUS_BUILD",
            "-DUSE_ALLOCA",
            "-DHAVE_LRINTF",
            "-DHAVE_LRINT",
        ]));
        of.extend(["include", "celt", "silk", "silk/float", "src"].iter().map(|d| inc(&opus.join(d))));
        let list = opus.join("sources.txt");
        let sources = std::fs::read_to_string(&list).at(&list)?;
        for rel in sources.split_whitespace() {
            let obj = format!("opus_{}.o", rel.replace('/', "_").trim_end_matches(".c"));
            let mut u =
                unit(file_name(Path::new(rel)), Module::Game, Kind::ThirdParty, cc, opus.join(rel), &obj, of.clone());
            u.third_party = true;
            p.units.push(u);
        }
        // (zstd's decoder: host/prompts.c reads a mod's size table with it, host/hos_zstd.c the game's streams)
        let mut zf = [tc.target.clone(), tp_cpu.clone()].concat();
        zf.extend(s(&["-O2", "-g0", "-DNDEBUG", "-Wno-everything", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0"]));
        zf.push("-DZSTD_MULTITHREAD=0".into());
        p.units.extend(zstd_units(l, cc, &zf).into_iter().map(|mut u| {
            u.object = l.obj.join(format!("zstd_{}", file_name(&u.object)));
            u
        }));
    }

    // ---- the renderer
    if renderer && !matches!(o.mode, Mode::GameOnly) {
        let found: Vec<Option<PathBuf>> = packages::VK_HEADERS
            .iter()
            .zip(&st.header_dirs)
            .map(|(pkg, env)| packages::header_package(pkg, env.as_deref(), &dirs))
            .collect();
        if found.iter().any(Option::is_none) {
            // (was silent once: the exe linked, the renderer fell through to a stub, a black window)
            let missing: Vec<&str> =
                packages::VK_HEADERS.iter().zip(&found).filter(|(_, f)| f.is_none()).map(|(p, _)| p.label).collect();
            return Err(Error::player(
                "vulkan_headers_missing",
                format!(
                    "no headers for {} (missing {}). Set RX_CPM to a CPM cache, or LONGSHOT_VULKAN_HEADERS / \
                     LONGSHOT_SPIRV_HEADERS / LONGSHOT_VMA_HEADERS (package root or its include/ folder), or install \
                     distro packages vulkan-headers + spirv-headers + vulkan-memory-allocator.",
                    if linux { "longshot_vk.so" } else { "longshot_vk.dll" },
                    missing.join(", ")
                ),
            ));
        }
        let [vkh, spv, vma] = [
            found[0].clone().unwrap_or_default(),
            found[1].clone().unwrap_or_default(),
            found[2].clone().unwrap_or_default(),
        ];
        p.notes.push(format!(
            "the Vulkan back end: Vulkan {}, SPIR-V {}, VMA {}",
            vkh.display(),
            spv.display(),
            vma.display()
        ));
        p.vk_headers = Some([vkh, spv, vma]);
        plan_renderer(i, &mut p, &tracy_flags, &dirs)?;
    }
    if matches!(o.mode, Mode::DryRun | Mode::ThirdPartySet(_)) {
        // (the lift's files: there is no game here; the runtime from a64-kit's stays)
        p.units.retain(|u| u.source.parent() != Some(gen_dir.as_path()));
    }
    if let Mode::ThirdPartySet(_) = o.mode {
        p.units.retain(|u| u.third_party);
    }
    Ok(p)
}

/// The files of zstd's decoder (third_party/zstd: in the runtime, and once in the renderer before zbic).
const ZSTD_FILES: [&str; 10] = [
    "common/debug.c",
    "common/entropy_common.c",
    "common/error_private.c",
    "common/fse_decompress.c",
    "common/xxhash.c",
    "common/zstd_common.c",
    "decompress/huf_decompress.c",
    "decompress/zstd_ddict.c",
    "decompress/zstd_decompress.c",
    "decompress/zstd_decompress_block.c",
];

fn zstd_units(l: &Layout, cc: &Path, flags: &[String]) -> Vec<Unit> {
    let zstd = l.r("third_party/zstd/lib");
    ZSTD_FILES
        .iter()
        .map(|f| {
            let name = file_name(Path::new(f));
            Unit {
                name: name.clone(),
                module: Module::Game,
                kind: Kind::ThirdParty,
                compiler: cc.to_path_buf(),
                source: zstd.join(f),
                object: PathBuf::from(format!("{}.o", &name[..name.len() - 2])),
                flags: flags.to_vec(),
                extra: Vec::new(),
                depfile: true,
                third_party: true,
                kept: None,
            }
        })
        .collect()
}

/// The host files that use zstd's decoder: a mod's size table, the game's streams, the mods' packs, the sound
/// archives, the heart containers' ids.
const ZSTD_HOST: [&str; 5] = ["prompts.c", "hos_zstd.c", "zs.c", "audio_source.c", "oot_heart_containers.c"];

fn plan_host(
    i: &Inputs,
    p: &mut Plan,
    host: &Path,
    posix: &Path,
    tracy_flags: &[String],
    ffmpeg_cflags: &[String],
    dirs: &[PathBuf],
) -> Result<()> {
    let (o, tc, l) = (i.options, i.tc, i.layout);
    let st = &o.settings;
    let linux = !tc.windows;
    let dav1d = packages::dav1d_windows(st, dirs);
    if let Some(d) = &dav1d {
        p.notes.push(format!("AV1 movies: dav1d ({})", d.display()));
    }
    p.dav1d = dav1d.clone();
    let mut srcs = sorted_files(host, |f| {
        f.ends_with(".c")
            && (f != "pgo_rt.c" || st.pgo == Pgo::Generate)
            && (f != "hos_tracy_game.c" || st.tracy)
            && !(linux && matches!(f, "display.c" | "mf_av1.c" | "rx_nowgpu.c"))
            && (f != "dav1d_av1.c" || dav1d.is_some())
    });
    srcs.extend(sorted_files(&host.join("game"), |f| f.ends_with(".c")));
    if linux {
        srcs.extend(["win32_posix.c", "display_sdl.c", "linux_stubs.c", "prof.c"].iter().map(|f| posix.join(f)));
    }
    let mut hf = [tc.target.clone(), tc.cpu.clone()].concat();
    if linux {
        hf.extend([inc(posix), "-D_GNU_SOURCE".into()]);
    }
    hf.extend([inc(host), inc(&l.rt64), inc(&l.gen_dir)]);
    hf.extend(s(&["-Wno-everything", "-O2", "-g0", "-mcx16", "-DA64_POLLING", "-DA64_WRITE_TRACK"]));
    if st.tracy {
        hf.extend(tracy_flags.iter().cloned());
        hf.push("-DTRACY_EXPORTS".into());
    }
    let opus_inc = inc(&l.r("third_party/opus/include"));
    let zstd_inc = inc(&l.r("third_party/zstd/lib"));
    for src in srcs {
        let name = file_name(&src);
        let in_game = src.parent() == Some(host.join("game").as_path());
        let obj = format!("{}{}.o", if in_game { "host_game_" } else { "host_" }, &name[..name.len() - 2]);
        let mut f = hf.clone();
        f.push(opus_inc.clone());
        if let Some(ff) = &p.ffmpeg_windows {
            f.push(inc(&ff.join("include")));
        }
        f.extend(ffmpeg_cflags.iter().cloned());
        if name == "version.c" {
            f.push(i.version.clone());
        }
        if ZSTD_HOST.contains(&name.as_str()) {
            f.push(zstd_inc.clone());
        }
        if let Some(d) = dav1d.as_ref().filter(|_| matches!(name.as_str(), "nn_video.c" | "dav1d_av1.c")) {
            f.extend(["-DLONGSHOT_DAV1D".to_string(), inc(&d.join("include"))]);
        }
        p.units.push(Unit {
            name,
            module: Module::Game,
            kind: Kind::Tree,
            compiler: tc.cc.clone(),
            source: src,
            object: l.obj.join(obj),
            flags: f,
            extra: Vec::new(),
            depfile: true,
            third_party: false,
            kept: None,
        });
    }
    Ok(())
}

/// The renderer's own files: `gpu/vk/*.cpp` (bar the NGX runtime shim), its Insert menu's modules, Eden's
/// recompiler and sirit, suyu's texture decoders.
pub fn vk_sources(gpu: &Path) -> Vec<PathBuf> {
    let vk = gpu.join("vk");
    let mut out = Vec::new();
    for sub in ["eden", "sirit/src"] {
        let base = vk.join(sub);
        out.extend(
            build_core::fsx::files_under(&base)
                .unwrap_or_default()
                .into_iter()
                .filter(|r| r.extension().is_some_and(|e| e == "cpp"))
                .map(|r| base.join(r)),
        );
    }
    out.extend(sorted_files(&vk, |f| f.ends_with(".cpp") && f != NGX_MSVC_RT));
    out.extend(sorted_files(&vk.join("menu"), |f| f.ends_with(".cpp")));
    let textures = gpu.join("third_party/suyu/video_core/textures");
    out.extend(["decoders.cpp", "astc.cpp"].iter().map(|f| textures.join(f)));
    out.sort();
    out
}

/// llvm-mingw: what NVIDIA's static library asks of Microsoft's C++ runtime.
const NGX_MSVC_RT: &str = "vk_ngx_msvc_rt.cpp";

fn plan_renderer(i: &Inputs, p: &mut Plan, tracy_flags: &[String], _dirs: &[PathBuf]) -> Result<()> {
    let (o, tc, l) = (i.options, i.tc, i.layout);
    let st = &o.settings;
    let linux = !tc.windows;
    let gpu = l.r("gpu");
    let vk = gpu.join("vk");
    let Some([vkh, spv, vma]) = p.vk_headers.clone() else { return Ok(()) };
    let pic: Vec<String> = if linux { s(&["-fPIC"]) } else { vec![] };
    let mut vf = [tc.target.clone(), tc.cpu.clone()].concat();
    let head = vf.len(); // (what follows the target and the CPU: the third-party parts' flags too)
    if linux {
        vf.extend(["-fPIC".to_string(), inc(&l.r("host/posix")), "-D_GNU_SOURCE".into()]);
    }
    // (what the code takes for granted, which newer C++ libraries bring in by themselves and older ones do not: issue 48)
    for h in ["algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"] {
        vf.extend(["-include".to_string(), h.to_string()]);
    }
    vf.extend(s(&[
        "-std=c++20",
        "-O2",
        "-g0",
        "-DNDEBUG",
        "-Wno-everything",
        "-DVK_NO_PROTOTYPES",
        "-DMKWVK_BUILDING",
    ]));
    if st.release {
        vf.push("-DLONGSHOT_RELEASE".into()); // (the shaders prepared before the game)
    }
    // (Eden's recompiler before suyu's root: suyu has its own shader_recompiler/ headers, and a Shader::Info of the other
    // layout in some objects crashed the descriptor walk. The order is in the key, with the -I flags)
    for d in
        [vk.join("compat"), gpu.join("compat"), vk.join("eden"), gpu.join("third_party/suyu"), vk.join("sirit/include")]
    {
        vf.push(inc(&d));
    }
    vf.push(inc(&vk.join("sirit/src")));
    vf.extend([inc(&spv.join("include")), inc(&spv.join("include/spirv/unified1")), inc(&vkh.join("include"))]);
    vf.extend([inc(&vma.join("include")), inc(&vk), inc(&l.made), inc(&l.r("third_party/zbic"))]);
    // (the third-party parts: the same, at the third-party CPU level, and without the release's define, which none of
    // them reads, so a set made for players fits a developer's build too)
    let mut tpf = [tc.target.clone(), tc.third_party_cpu.clone()].concat();
    tpf.extend(vf[head..].iter().filter(|f| *f != "-DLONGSHOT_RELEASE").cloned());
    let ngx = packages::ngx_sdk(st);
    if let Some(why) = ngx.1 {
        p.notes.push(why);
    }
    p.ngx = ngx.0.clone();
    let ngx_flags: Vec<String> = match &p.ngx {
        Some(sdk) => {
            p.notes.push(format!("the Vulkan back end: with NVIDIA DLSS (NVIDIA's NGX SDK in {})", sdk.display()));
            vec!["-DLONGSHOT_NGX".into(), inc(&sdk.join("include"))]
        }
        None => vec![],
    };
    let fsr_flags: Vec<String> = if st.fsr {
        p.notes.push("the Vulkan back end: with AMD FSR 4 (AMD's FSR API headers, third_party/fidelityfx)".into());
        vec!["-DLONGSHOT_FSR".into(), inc(&l.r("third_party/fidelityfx"))]
    } else {
        vec![]
    };
    // (Intel XeSS in every Windows build: it loads the player's own libxess.dll at run time, never shipped; Intel ships
    // no Linux library, so there the stubs say XeSS is Windows only)
    let xess_flags: Vec<String> =
        if linux { vec![] } else { vec!["-DLONGSHOT_XESS".into(), inc(&l.r("third_party/xess/inc"))] };
    let imgui = l.r("third_party/imgui");
    let mut imgui_flags = vec![inc(&imgui)];
    imgui_flags.extend(s(&[
        "-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES",
        "-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS",
        "-DIMGUI_DISABLE_WIN32_FUNCTIONS",
        "-DIMGUI_DISABLE_DEMO_WINDOWS",
        "-DIMGUI_DISABLE_DEBUG_TOOLS",
    ]));
    let imgui_users = ["vk_imgui.cpp", "vk_menu.cpp", "vk_crash_window.cpp", "reshade.cpp"];
    let vu = |name: String, kind, cc: &Path, src: PathBuf, obj: String, flags: Vec<String>, tp: bool| Unit {
        name,
        module: Module::Renderer,
        kind,
        compiler: cc.to_path_buf(),
        source: src,
        object: l.obj.join(obj),
        flags,
        extra: Vec::new(),
        depfile: true,
        third_party: tp,
        kept: None,
    };
    let (cc, cxx) = (&tc.cc, &tc.cxx);
    for f in ["imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp", "backends/imgui_impl_vulkan.cpp"]
    {
        let name = file_name(Path::new(f));
        let obj = format!("vk_imgui_{}.o", &name[..name.len() - 4]);
        p.units.push(vu(
            name,
            Kind::ThirdParty,
            cxx,
            imgui.join(f),
            obj,
            [tpf.clone(), imgui_flags.clone()].concat(),
            true,
        ));
    }
    let mut ff = tc.target.clone();
    ff.extend(pic.iter().cloned());
    ff.extend(s(&["-O0", "-g0", "-w"]));
    p.units.push(vu(
        "ui_fonts.cpp".into(),
        Kind::Generated,
        cxx,
        l.made.join("ui_fonts.cpp"),
        "vk_ui_fonts.o".into(),
        ff,
        false,
    ));
    let mut pgo_flags = Vec::new();
    let mut pgo_extra = Vec::new();
    match &st.vk_pgo {
        Pgo::Off => {}
        Pgo::Generate => {
            pgo_flags = s(&["-fprofile-instr-generate", "-mllvm", "-disable-vp=true"]);
            p.notes.push("the Vulkan back end: counting its branches for a profile (RX_VK_PGO=gen; RX_VK_PGO_FILE=<file> in a run)".into());
        }
        Pgo::Use(prof) => {
            let bytes = std::fs::read(prof).at(prof)?;
            pgo_flags.push(format!("-fprofile-instr-use={}", prof.display()));
            pgo_extra.push(("profile".to_string(), sha1_smol::Sha1::from(&bytes).digest().to_string().into_bytes()));
            p.notes.push(format!("the Vulkan back end: built with the profile {}", prof.display()));
        }
    }
    if st.tracy {
        pgo_flags.extend(tracy_flags.iter().cloned());
        pgo_flags.push("-DTRACY_IMPORTS".into());
        p.notes.push("the Vulkan back end: with the Tracy profiler's zones (LONGSHOT_TRACY)".into());
    }
    let shader_stamp = format!("-DLONGSHOT_SHADER_STAMP=0x{}ull", i.shader_stamp.clone().unwrap_or_default());
    for src in vk_sources(&gpu) {
        let rel = src.strip_prefix(&vk).map(|r| r.to_string_lossy().replace('\\', "/"));
        let (name, lib) = match &rel {
            Ok(r) => (r.trim_end_matches(".cpp").replace('/', "_"), r.starts_with("eden/") || r.starts_with("sirit/")),
            Err(_) => (format!("suyu_{}", file_name(&src).trim_end_matches(".cpp")), false),
        };
        let base = file_name(&src);
        if lib {
            p.units.push(vu(base, Kind::ThirdParty, cxx, src, format!("vk_{name}.o"), tpf.clone(), true));
            continue;
        }
        let mut f = [vf.clone(), pgo_flags.clone()].concat();
        match base.as_str() {
            "vk_shader.cpp" => f.push(shader_stamp.clone()),
            "vk_version.cpp" => f.push(i.version.clone()),
            "vk_dlss.cpp" => f.extend(ngx_flags.iter().cloned()),
            "vk_fsr4.cpp" => f.extend(fsr_flags.iter().cloned()),
            "vk_xess.cpp" => f.extend(xess_flags.iter().cloned()),
            _ => {}
        }
        if imgui_users.contains(&base.as_str()) {
            f.extend(imgui_flags.iter().cloned());
        }
        let mut u = vu(base, Kind::Tree, cxx, src, format!("vk_{name}.o"), f, false);
        u.extra = pgo_extra.clone();
        p.units.push(u);
    }
    // (ReShade's FX compiler: the upstream files are third-party; the adapted preprocessor is the build's own)
    let upstream = l.r("third_party/reshade_fx/source");
    let bridge = vk.join("reshade");
    let fx_inc = [inc(&upstream), inc(&bridge)];
    let mut fx_vendor = [tpf.clone(), fx_inc.to_vec(), s(&["-fno-char8_t"])].concat();
    if !linux {
        fx_vendor.extend(s(&["-include", "share.h"]));
    }
    for name in ["codegen_spirv", "expression", "lexer", "parser_exp", "parser_stmt", "preprocessor", "symbol_table"] {
        let (src, kind, tp) = if name == "preprocessor" {
            (l.made.join("reshade_preprocessor.cpp"), Kind::Generated, false)
        } else {
            (upstream.join(format!("effect_{name}.cpp")), Kind::ThirdParty, true)
        };
        let mut f = fx_vendor.clone();
        if name == "symbol_table" {
            f.push("-O0".into()); // (optimising the generated intrinsics table dominates the build; FX compiles on a worker)
        }
        p.units.push(vu(file_name(&src), kind, cxx, src, format!("vk_reshade_vendor_{name}.o"), f, tp));
    }
    for name in ["compile", "files", "pipeline_cache", "preset", "runtime", "texture"] {
        let mut f = [vf.clone(), pgo_flags.clone(), fx_inc.to_vec()].concat();
        if name == "texture" {
            f.push(inc(&l.r("third_party/stb_image")));
        }
        let src = bridge.join(format!("fx_{name}.cpp"));
        let mut u = vu(file_name(&src), Kind::Tree, cxx, src, format!("vk_reshade_fx_{name}.o"), f, false);
        u.extra = pgo_extra.clone();
        p.units.push(u);
    }
    // (the program cache's zstd: third_party/zbic's single file, as C into the same module)
    let zbic = l.r("third_party/zbic");
    let mut zf = [tc.target.clone(), tc.third_party_cpu.clone(), pic.clone()].concat();
    zf.extend(s(&["-O2", "-g0", "-DNDEBUG", "-Wno-everything", "-fvisibility=hidden"]));
    zf.push(inc(&zbic));
    p.units.push(vu("zstd.c".into(), Kind::ThirdParty, cc, zbic.join("zstd.c"), "vk_zstd.o".into(), zf, true));
    if p.ngx.is_some() && tc.mingw.is_some() {
        // (NVIDIA's library was built with Microsoft's compiler for its static runtime: what it asks of that runtime)
        let f = [vf.clone(), ngx_flags.clone()].concat();
        p.units.push(vu(
            NGX_MSVC_RT.into(),
            Kind::Tree,
            cxx,
            vk.join(NGX_MSVC_RT),
            "vk_ngx_msvc_rt.o".into(),
            f,
            false,
        ));
        let mut f = tc.target.clone();
        f.extend(s(&["-O2", "-g0", "-Wno-everything"]));
        let src = l.r("host/mingw_msvc_shims.c");
        p.units.push(vu(
            "mingw_msvc_shims.c".into(),
            Kind::Tree,
            cc,
            src,
            "vk_ngx_mingw_msvc_shims.o".into(),
            f,
            false,
        ));
    }
    let posix = l.r("host/posix");
    if linux {
        // (the module's own copy of the Win32 calls on POSIX)
        let mut f = [tc.target.clone(), tc.cpu.clone()].concat();
        f.extend(s(&["-fPIC", "-O2", "-g0", "-Wno-everything", "-D_GNU_SOURCE"]));
        f.push(inc(&posix));
        p.units.push(vu(
            "win32_posix.c".into(),
            Kind::Tree,
            cc,
            posix.join("win32_posix.c"),
            "vk_posix_win32_posix.o".into(),
            f,
            false,
        ));
    }
    if st.vk_pgo == Pgo::Generate {
        // (the counters' writer, the module's own copy: the sections it reads are the module's)
        let mut f = tc.target.clone();
        if linux {
            f.extend(tc.cpu.iter().cloned());
            f.extend(["-fPIC".to_string(), "-D_GNU_SOURCE".into(), inc(&posix)]);
        }
        f.extend(s(&["-O2", "-g0", "-Wno-everything", "-DPGO_ENV=\"RX_VK_PGO_FILE\""]));
        p.units.push(vu("pgo_rt.c".into(), Kind::Tree, cc, l.r("host/pgo_rt.c"), "vk_pgo_rt.o".into(), f, false));
    }
    Ok(())
}

/// A lifted chunk cut at function starts into parts of about `part_mb` MB of compile cost ([`lifted::cut`]), written
/// beside the build's objects with the chunk's declarations; the parts' paths, or `None` when it stays whole. A stamp
/// beside them names the chunk's content, so a build that changed nothing writes nothing.
fn chunk_parts(src: &Path, part_mb: u64, dir: &Path) -> Result<Option<Vec<PathBuf>>> {
    let name = file_name(src);
    let stem = &name[..name.len() - 2];
    let text = std::fs::read(src).at(src)?;
    let sha = sha1_smol::Sha1::from(&text).digest().to_string();
    let stamp = dir.join(format!("{name}.split"));
    let want = format!("{sha} {part_mb}\n");
    let part = |n: usize| dir.join(format!("{stem}.p{n}.c"));
    if let Ok(have) = std::fs::read_to_string(&stamp)
        && let Some(n) = have.strip_prefix(&want).and_then(|r| r.trim().parse::<usize>().ok())
    {
        let paths: Vec<PathBuf> = (0..n).map(part).collect();
        if paths.iter().all(|p| p.exists()) {
            return Ok(Some(paths));
        }
    }
    let old = |keep: usize| {
        for f in sorted_files(dir, |f| f.starts_with(&format!("{stem}.p")) && f.ends_with(".c")) {
            let n = file_name(&f)[stem.len() + 2..].trim_end_matches(".c").parse::<usize>();
            if n.is_ok_and(|n| n >= keep) {
                let _ = std::fs::remove_file(&f);
            }
        }
    };
    let Some(pieces) = lifted::cut(&text, part_mb << 20) else {
        old(0); // (a chunk that is small now: an earlier cut's parts are not used)
        let _ = std::fs::remove_file(&stamp);
        return Ok(None);
    };
    let paths: Vec<PathBuf> = (0..pieces.len()).map(part).collect();
    for (path, (body, _)) in paths.iter().zip(&pieces) {
        build_core::fsx::write_if_changed(path, body)?;
    }
    old(paths.len());
    build_core::fsx::write_atomic(&stamp, format!("{want}{}\n", paths.len()).as_bytes())?;
    Ok(Some(paths))
}
