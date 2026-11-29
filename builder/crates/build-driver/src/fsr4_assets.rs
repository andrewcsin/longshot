//! AMD's shaders and network data for the FSR 4 library a Linux build makes (`--build-fsr4-linux`,
//! [`crate::fsr4_linux`]): the asset step of fsr4up-vk's build, done by the builder.
//!
//! fsr4up-vk does this step with three Python scripts (`tools/setup.py`, `tools/carve.py`, `tools/reflect.py`), and no
//! player's build runs Python (docs/dev/standards.md). So this is those scripts in Rust, rule for rule, at the commit
//! [`crate::fsr4_linux`] pins. It writes the two files they write, which fsr4up-vk's `src/assets.S` and
//! `src/fsr4up.cpp` include: `assets.bin` (every blob, end to end) and `assets_gen.h` (the tables that index it). The
//! bytes are the scripts', but for the header's first line, which names what made it.
//!
//! AMD's DLL is read as data: nothing of it is run. What to take from it is fsr4up-vk's `data/model.json`, downloaded
//! with its sources: the DLL's SHA-256, where the networks' initializer buffers are, and each SPIR-V module by the
//! SHA-256 of its bytes. The modules are found by inflating every zlib stream of the file that starts as SPIR-V does.
//! Nothing in this file is AMD's: the tables below are the names the shaders give their variables and SPIR-V's own
//! numbers, as fsr4up-vk's scripts have them.
//!
//! Ported from fsr4up-vk (<https://github.com/auz466/fsr4up-vk>), whose license is:
//!
//! ```text
//! MIT License
//!
//! Copyright (c) 2026 Austin
//!
//! Permission is hereby granted, free of charge, to any person obtaining a copy
//! of this software and associated documentation files (the "Software"), to deal
//! in the Software without restriction, including without limitation the rights
//! to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//! copies of the Software, and to permit persons to whom the Software is
//! furnished to do so, subject to the following conditions:
//!
//! The above copyright notice and this permission notice shall be included in all
//! copies or substantial portions of the Software.
//!
//! THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//! IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//! FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//! AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//! LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//! OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//! SOFTWARE.
//! ```

use serde::Deserialize;
use sha2::Digest;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::path::Path;

/// The step's result: what failed, in words for the build's warning.
type Step<T> = std::result::Result<T, String>;

/// How this step makes the two files. Another number when its output changes for the same DLL and model, so a library
/// made by an earlier builder is made again ([`crate::fsr4_linux::stamp_text`]).
pub const VERSION: u32 = 1;

/// SPIR-V's first word, as the file has it.
const MAGIC: [u8; 4] = [0x03, 0x02, 0x23, 0x07];

/// What a shader variable is bound to, by its name in the SPIR-V (reflect.py's `NAMES`).
const NAMES: &[(&str, &str)] = &[
    ("ScratchBuffer", "SCRATCH"),
    ("InitializerBuffer", "INIT"),
    ("CsTensorSizes", "UBO_TENSOR"),
    ("MLSR_Optimized_Constants", "UBO_MLSR"),
    ("g_history_sampler", "SAMPLER"),
    ("r_history_color", "HISTORY"),
    ("rw_history_color", "HISTORY"),
    ("r_velocity", "MOTION"),
    ("r_depth", "DEPTH"),
    ("r_input_color", "COLOR"),
    ("r_input_exposure", "EXPOSURE"),
    ("r_recurrent_0", "RECURRENT"),
    ("rw_recurrent_0", "RECURRENT"),
    ("r_reprojected_color", "REPROJECTED"),
    ("rw_reprojected_color", "REPROJECTED"),
    ("r_auto_exposure_texture", "AUTOEXP"),
    ("rw_auto_exposure_texture", "AUTOEXP"),
    ("rw_mlsr_output_color", "MLSR_OUT"),
    ("rw_debug_visualization", "DEBUG_VIS"),
    ("r_debug_visualization", "DEBUG_VIS"),
    ("r_result_color", "RESULT"),
    ("r_rcas_input", "RCAS_IN"),
    ("rw_rcas_output", "RCAS_OUT"),
    ("cbRCAS", "UBO_RCAS"),
    ("AutoExposureSPDConstants", "UBO_SPD"),
    ("rw_spd_global_atomic", "SPD_ATOMIC"),
    ("rw_autoexp_mip_5", "SPD_MIP5"),
    ("WatermarkCB", "UBO_WATERMARK"),
    ("rw_target", "MLSR_OUT"),
];

/// The resources a module binds, in the header's `Res` order (reflect.py's `RESOURCES`).
const RESOURCES: &[&str] = &[
    "SCRATCH",
    "INIT",
    "UBO_TENSOR",
    "UBO_MLSR",
    "SAMPLER",
    "HISTORY",
    "MOTION",
    "DEPTH",
    "COLOR",
    "EXPOSURE",
    "RECURRENT",
    "REPROJECTED",
    "AUTOEXP",
    "MLSR_OUT",
    "DEBUG_VIS",
    "RESULT",
    "RCAS_IN",
    "RCAS_OUT",
    "UBO_RCAS",
    "UBO_SPD",
    "SPD_ATOMIC",
    "SPD_MIP5",
    "UBO_WATERMARK",
];

/// How a variable is bound, in the header's `Kind` order (reflect.py's `KINDS`).
const KINDS: &[&str] = &["SAMPLER", "SAMPLED", "STORAGE", "UBO", "SSBO"];

/// The SPIR-V capabilities the network passes declare, by number, and the name the library checks the device for each
/// by (setup.py's `CAPS`, in its order: the header's `GenCap` bits).
const CAPS: &[(u32, &str)] = &[
    (1, "SHADER"),
    (9, "FLOAT16"),
    (22, "INT16"),
    (39, "INT8"),
    (49, "IMAGE_EXTENDED_FORMATS"),
    (56, "IMAGE_WRITE_WITHOUT_FORMAT"),
    (61, "GROUP_NON_UNIFORM"),
    (68, "IMAGE_QUERY"),
    (4212, "FLOAT8"),
    (4213, "FLOAT8_COOPERATIVE_MATRIX"),
    (4433, "STORAGE_BUFFER_16BIT"),
    (4441, "VARIABLE_POINTERS_STORAGE_BUFFER"),
    (4442, "VARIABLE_POINTERS"),
    (5345, "VULKAN_MEMORY_MODEL"),
    (5350, "DERIVATIVE_GROUP_LINEAR"),
    (5431, "COOPERATIVE_MATRIX_CONVERSIONS_NV"),
    (6018, "DOT_PRODUCT_4X8_PACKED"),
    (6019, "DOT_PRODUCT"),
    (6022, "COOPERATIVE_MATRIX"),
];

/// The INT8 networks of the model's `int8`, in the header's order after FP8 (AMD's FSR4-i8, FSR4-i8-2 and FSR4L-i8).
const INT8: [&str; 3] = ["i8", "i8_navi2", "lite"];

/// The modules beside the networks' (the model's `extra`), in the header's order.
const EXTRA: [&str; 9] =
    ["spd", "rcas_219", "rcas_220", "rcas_222", "rcas_223", "rcas_225", "debug", "debug_b", "watermark"];

/// The largest module taken out of a stream: far over any shader's, so a file that is not the DLL can't fill the memory.
const MODULE_LIMIT: usize = 256 << 20;

/// An initializer buffer of a network: where it is in the DLL, and its SHA-256.
#[derive(Deserialize)]
struct Init {
    offset: usize,
    size: usize,
    sha256: String,
}

/// A pass's groups: the border pass (`"post"`), or `[s, a, b]`.
#[derive(Deserialize)]
#[serde(untagged)]
enum Group {
    /// `"post"`: a border pass, whose count its module gives.
    Post(String),
    /// `{s, a, b}`.
    Sized([i64; 3]),
}

/// A preset's passes, each module by the first 16 hex digits of its SHA-256.
#[derive(Deserialize)]
struct Preset {
    model: Vec<String>,
    groups: Vec<Group>,
    prepass: Vec<String>,
    postpass: Vec<String>,
}

/// A size bucket of the FP8 network: one set of passes for both presets, the groups and scratch size the model's own.
#[derive(Deserialize)]
struct Fp8Bucket {
    name: String,
    max: [i64; 2],
    model: Vec<String>,
    prepass: Vec<String>,
    postpass: Vec<String>,
}

/// A size bucket of an INT8 network.
#[derive(Deserialize)]
struct Int8Bucket {
    name: String,
    max: [i64; 2],
    scratch: i64,
    standard: Preset,
    ultra: Preset,
}

/// An INT8 network.
#[derive(Deserialize)]
struct Int8Net {
    amd_name: String,
    tensor_shift: Vec<i64>,
    buckets: Vec<Int8Bucket>,
    initializer: Init,
    initializer_ultra: Init,
}

/// fsr4up-vk's `data/model.json`: the FP8 network at its top level, the INT8 ones under `int8`.
#[derive(Deserialize)]
struct Model {
    dll_sha256: String,
    version: String,
    initializer: Init,
    initializer_ultra: Init,
    scratch: BTreeMap<String, i64>,
    groups: Vec<Group>,
    tensor_shift: Vec<i64>,
    extra: BTreeMap<String, String>,
    buckets: Vec<Fp8Bucket>,
    int8: BTreeMap<String, Int8Net>,
}

/// A preset as the tables are made from it.
#[derive(Clone, Copy)]
struct Passes<'a> {
    model: &'a [String],
    groups: &'a [Group],
    prepass: &'a [String],
    postpass: &'a [String],
}

impl<'a> Passes<'a> {
    /// Every module the preset names, in the order the scripts list them.
    fn modules(self) -> impl Iterator<Item = &'a str> {
        self.model.iter().chain(self.prepass).chain(self.postpass).map(String::as_str)
    }
}

/// A size bucket as the tables are made from it: the standard and ultra performance presets.
struct Bucket<'a> {
    name: &'a str,
    max: [i64; 2],
    scratch: i64,
    presets: [Passes<'a>; 2],
}

/// A network as the tables are made from it.
struct Net<'a> {
    name: &'a str,
    amd_name: &'a str,
    tensor_shift: &'a [i64],
    inits: [&'a [u8]; 2],
    buckets: Vec<Bucket<'a>>,
}

/// A SHA-256, lower-case hex.
fn sha256(bytes: &[u8]) -> String {
    build_core::key::to_hex(&sha2::Sha256::digest(bytes))
}

/// Whether the zlib stream `z` starts gives SPIR-V's first word (carve.py: the first 1024 bytes inflated to 8).
fn starts_as_spirv(z: &[u8]) -> bool {
    let mut head = [0u8; 8];
    let mut o = flate2::Decompress::new(true);
    o.decompress(&z[..z.len().min(1024)], &mut head, flate2::FlushDecompress::None).is_ok()
        && o.total_out() >= 4
        && head[..4] == MAGIC
}

/// The zlib stream `z` starts inflated, and how many bytes of `z` it took.
fn inflate(z: &[u8]) -> Step<(Vec<u8>, usize)> {
    let mut o = flate2::Decompress::new(true);
    let mut out = Vec::with_capacity(1 << 16);
    let read = |o: &flate2::Decompress| usize::try_from(o.total_in()).unwrap_or(z.len()).min(z.len());
    loop {
        let before = (o.total_in(), o.total_out());
        let status = o
            .decompress_vec(&z[read(&o)..], &mut out, flate2::FlushDecompress::None)
            .map_err(|e| format!("a stream that starts as a module does not inflate: {e}"))?;
        if status == flate2::Status::StreamEnd {
            break;
        }
        if out.len() == out.capacity() {
            if out.len() >= MODULE_LIMIT {
                return Err("a stream that starts as a module is larger than any module".into());
            }
            out.reserve(out.capacity());
        } else if (o.total_in(), o.total_out()) == before {
            break; // (the file ends inside the stream: what there is of it, as zlib's own decompress gives)
        }
    }
    Ok((out, read(&o)))
}

/// Every zlib stream of `d` that inflates to SPIR-V, in the file's order: the module of each (carve.py's `streams`).
fn streams(d: &[u8]) -> Step<Vec<Vec<u8>>> {
    let mut found = Vec::new();
    let mut i = 0;
    while let Some(at) = d[i..].windows(2).position(|w| w == [0x78, 0xda]) {
        i += at;
        if !starts_as_spirv(&d[i..]) {
            i += 1;
            continue;
        }
        let (module, used) = inflate(&d[i..])?;
        found.push(module);
        i += used.max(1);
    }
    Ok(found)
}

/// A module's words.
fn words(blob: &[u8]) -> Step<Vec<u32>> {
    if !blob.len().is_multiple_of(4) || blob.len() < 20 || blob[..4] != MAGIC {
        return Err("a module that is not SPIR-V".into());
    }
    Ok(blob.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect())
}

/// A module's instructions after its header: (opcode, operands).
fn instructions(w: &[u32]) -> Step<Vec<(u32, &[u32])>> {
    let mut all = Vec::new();
    let mut p = 5;
    while p < w.len() {
        let (op, count) = (w[p] & 0xffff, usize::try_from(w[p] >> 16).unwrap_or(0));
        if count == 0 {
            return Err("a module with an instruction of no words".into());
        }
        all.push((op, &w[p + 1..(p + count).min(w.len())]));
        p += count;
    }
    Ok(all)
}

/// A string operand: its bytes up to the first NUL.
fn string(ws: &[u32]) -> Step<String> {
    let bytes: Vec<u8> = ws.iter().flat_map(|w| w.to_le_bytes()).collect();
    let end = bytes.iter().position(|&b| b == 0).ok_or("a module with a string that does not end")?;
    String::from_utf8(bytes[..end].to_vec()).map_err(|_| "a module with a string that is not UTF-8".to_string())
}

/// The operand `i` of an instruction.
fn operand(a: &[u32], i: usize) -> Step<u32> {
    a.get(i).copied().ok_or_else(|| "a module with an instruction shorter than its kind".to_string())
}

/// The capabilities a module declares (`OpCapability`).
fn capabilities(blob: &[u8]) -> Step<BTreeSet<u32>> {
    let w = words(blob)?;
    instructions(&w)?.into_iter().filter(|&(op, _)| op == 17).map(|(_, a)| operand(a, 0)).collect()
}

/// What a module binds and how (reflect.py's `reflect`).
#[derive(Debug, PartialEq, Eq)]
struct Reflected {
    /// The entry point's name.
    entry: String,
    /// The local size: x * y * z.
    local: u64,
    /// (binding, kind, resource) of each variable the module uses, sorted.
    binds: Vec<(u32, &'static str, &'static str)>,
    /// A border pass's (tensor index, B x, B y, cap x, cap y).
    post: Option<[u32; 5]>,
}

/// Reflection of a module: only the variables it uses are listed (SPIR-V 1.4 and later name every global an entry point
/// touches in its `OpEntryPoint`), which is what AMD's DLL binds.
fn reflect(blob: &[u8]) -> Step<Reflected> {
    let w = words(blob)?;
    let ins = instructions(&w)?;
    let (mut names, mut binding, mut sets) = (HashMap::new(), HashMap::new(), HashMap::new());
    let mut types: HashMap<u32, (u32, &[u32])> = HashMap::new();
    let (mut consts, mut composites) = (HashMap::new(), HashMap::<u32, &[u32]>::new());
    let (mut declared, mut variables) = (Vec::new(), HashMap::new());
    let (mut entry, mut interface, mut local) = (None, Vec::new(), None);
    let rest = |a: &'_ [u32], from: usize| a.get(from..).unwrap_or(&[]).to_vec();
    for &(op, a) in &ins {
        match op {
            5 => {
                names.insert(operand(a, 0)?, string(&rest(a, 1))?);
            }
            15 => {
                let name = string(&rest(a, 2))?;
                interface = rest(a, 2 + (name.len() + 4) / 4);
                entry = Some(name);
            }
            16 if a.get(1) == Some(&17) => {
                local = Some(u64::from(operand(a, 2)?) * u64::from(operand(a, 3)?) * u64::from(operand(a, 4)?));
            }
            71 if a.get(1) == Some(&33) => {
                binding.insert(operand(a, 0)?, operand(a, 2)?);
            }
            71 if a.get(1) == Some(&34) => {
                sets.insert(operand(a, 0)?, operand(a, 2)?);
            }
            21 | 23 | 25 | 26 | 30 | 32 => {
                types.insert(operand(a, 0)?, (op, a));
            }
            43 => {
                consts.insert(operand(a, 1)?, operand(a, 2)?);
            }
            44 => {
                composites.insert(operand(a, 1)?, a.get(2..).unwrap_or(&[]));
            }
            59 => {
                let id = operand(a, 1)?;
                if variables.insert(id, (operand(a, 0)?, operand(a, 2)?)).is_none() {
                    declared.push(id);
                }
            }
            _ => {}
        }
    }
    if w[1] < 0x10400 {
        // (before SPIR-V 1.4 the interface lists only inputs and outputs: every bound variable)
        interface = declared.into_iter().filter(|v| binding.contains_key(v)).collect();
    }
    let mut binds = Vec::new();
    for v in &interface {
        let Some(&at) = binding.get(v) else { continue };
        if sets.get(v).copied().unwrap_or(0) != 0 {
            return Err("a module with a descriptor set other than 0".into());
        }
        let &(pointer, storage) = variables.get(v).ok_or("a module that binds a variable it does not declare")?;
        let pointee = types
            .get(&pointer)
            .and_then(|(_, a)| a.get(2))
            .and_then(|t| types.get(t))
            .ok_or("a module that binds a variable of a type this does not know")?;
        let kind = match pointee.0 {
            26 => "SAMPLER",
            25 if operand(pointee.1, 6)? == 2 => "STORAGE",
            25 => "SAMPLED",
            _ if storage == 2 => "UBO",
            _ => "SSBO",
        };
        let name = names.get(v).map_or("?", String::as_str);
        let resource = NAMES.iter().find(|(n, _)| *n == name).ok_or(format!("unknown shader variable {name}"))?.1;
        binds.push((at, kind, resource));
    }
    binds.sort_unstable();
    let entry = entry.ok_or("a module with no entry point")?;
    let mut post = None;
    if entry.ends_with("_post") {
        // the border pass: count = f(T, B, cap) with T = CsTensorSizes.tensorSizes[k].xy; B and cap are constants
        // (ISub B - T; UMin(B - T, cap)); k: the index of the access chain into CsTensorSizes
        let moved = "a border pass whose counts are not where they were";
        let sizes = interface
            .iter()
            .copied()
            .find(|v| names.get(v).map(String::as_str) == Some("CsTensorSizes"))
            .ok_or("a border pass without CsTensorSizes")?;
        let constant = |id: u32| consts.get(&id).copied().ok_or(moved);
        let pair = |id: u32| -> Step<[u32; 2]> {
            let of = composites.get(&id).ok_or(moved)?;
            Ok([constant(operand(of, 0)?)?, constant(operand(of, 1)?)?])
        };
        let (mut k, mut b, mut cap) = (None, None, None);
        for &(op, a) in &ins {
            match op {
                65 if k.is_none() && a.get(2) == Some(&sizes) => k = Some(constant(operand(a, 4)?)?),
                130 if b.is_none() && a.get(2).is_some_and(|x| composites.contains_key(x)) => {
                    b = Some(pair(operand(a, 2)?)?);
                }
                // (GLSL.std.450 UMin)
                12 if cap.is_none() && a.get(3) == Some(&38) => cap = Some(pair(operand(a, 5)?)?),
                _ => {}
            }
        }
        let (Some(k), Some(b), Some(cap)) = (k, b, cap) else { return Err(moved.into()) };
        post = Some([k, b[0], b[1], cap[0], cap[1]]);
    }
    Ok(Reflected { entry, local: local.ok_or("a module with no local size")?, binds, post })
}

/// `assets.bin` being put together: every blob at a multiple of 16.
#[derive(Default)]
struct Pack(Vec<u8>);

impl Pack {
    /// `blob` added: (where, its size).
    fn add(&mut self, blob: &[u8]) -> (usize, usize) {
        self.0.resize(self.0.len().next_multiple_of(16), 0);
        let at = self.0.len();
        self.0.extend_from_slice(blob);
        (at, blob.len())
    }
}

/// The networks the model describes, FP8 first, with their initializer buffers out of the DLL `d`.
fn networks<'a>(d: &'a [u8], model: &'a Model) -> Step<Vec<Net<'a>>> {
    let init = |i: &Init, what: String| -> Step<&'a [u8]> {
        let moved = || format!("the {what} buffer is not where it was");
        let blob = i.offset.checked_add(i.size).and_then(|end| d.get(i.offset..end)).ok_or_else(moved)?;
        if sha256(blob) == i.sha256 { Ok(blob) } else { Err(moved()) }
    };
    // FP8: the model's top level; its two presets are the same passes
    let mut buckets = Vec::new();
    for b in &model.buckets {
        let passes = Passes { model: &b.model, groups: &model.groups, prepass: &b.prepass, postpass: &b.postpass };
        let scratch = *model.scratch.get(&b.name).ok_or(format!("the model has no scratch size for {}", b.name))?;
        buckets.push(Bucket { name: &b.name, max: b.max, scratch, presets: [passes; 2] });
    }
    let mut nets = vec![Net {
        name: "fp8",
        amd_name: "FSR4",
        tensor_shift: &model.tensor_shift,
        inits: [
            init(&model.initializer, "initializer".into())?,
            init(&model.initializer_ultra, "initializer_ultra".into())?,
        ],
        buckets,
    }];
    for name in INT8 {
        let net = model.int8.get(name).ok_or(format!("the model has no {name} network"))?;
        let passes =
            |p: &'a Preset| Passes { model: &p.model, groups: &p.groups, prepass: &p.prepass, postpass: &p.postpass };
        nets.push(Net {
            name,
            amd_name: &net.amd_name,
            tensor_shift: &net.tensor_shift,
            inits: [
                init(&net.initializer, format!("{name} initializer"))?,
                init(&net.initializer_ultra, format!("{name} initializer_ultra"))?,
            ],
            buckets: net
                .buckets
                .iter()
                .map(|b| Bucket {
                    name: &b.name,
                    max: b.max,
                    scratch: b.scratch,
                    presets: [passes(&b.standard), passes(&b.ultra)],
                })
                .collect(),
        });
    }
    Ok(nets)
}

/// A list as the header has it: its items with `, ` between.
fn list<T: ToString>(items: impl IntoIterator<Item = T>) -> String {
    items.into_iter().map(|x| x.to_string()).collect::<Vec<_>>().join(", ")
}

/// `assets.bin` and `assets_gen.h` from the DLL's bytes and the model, and how many modules they hold (setup.py's
/// `main`).
fn generate(d: &[u8], model: &Model) -> Step<(Vec<u8>, String, usize)> {
    if sha256(d) != model.dll_sha256 {
        return Err(format!(
            "not the DLL this was made for: amd_fidelityfx_upscaler_vk.dll of FSR SDK 2.4.0, {} (SHA-256 {})",
            model.version, model.dll_sha256
        ));
    }
    let nets = networks(d, model)?;
    let mut by_sha: HashMap<String, Vec<u8>> = HashMap::new();
    for module in streams(d)? {
        by_sha.entry(sha256(&module)[..16].to_string()).or_insert(module);
    }
    let extra = |k: &str| model.extra.get(k).map(String::as_str).ok_or(format!("the model has no {k} module"));

    // every module the tables name, once, in a stable order (FP8's first, then the ones beside the networks')
    let (mut order, mut seen) = (Vec::new(), HashSet::new());
    for net in &nets {
        let named = net.buckets.iter().flat_map(|b| b.presets).flat_map(Passes::modules);
        order.extend(named.filter(|s| seen.insert(*s)));
        if net.name == "fp8" {
            for k in EXTRA {
                let sha = extra(k)?;
                if seen.insert(sha) {
                    order.push(sha);
                }
            }
        }
    }
    let missing: Vec<&str> = order.iter().copied().filter(|s| !by_sha.contains_key(*s)).collect();
    if !missing.is_empty() {
        return Err(format!("modules not found in the DLL: {}", missing.join(", ")));
    }

    let mut pack = Pack::default();
    let mut out: Vec<String> = vec![
        format!(
            "// Generated by longshot-builder, as fsr4up-vk's tools/setup.py makes it, from AMD's \
             amd_fidelityfx_upscaler_vk.dll (FSR SDK 2.4.0, {}). Not edited by hand.",
            model.version
        ),
        "#pragma once".into(),
        String::new(),
        format!("enum Res : uint8_t {{ {}, RES_COUNT }};", list(RESOURCES.iter().map(|r| format!("RES_{r}")))),
        format!("enum Kind : uint8_t {{ {} }};", list(KINDS.iter().map(|k| format!("KIND_{k}")))),
        "struct GenBind { uint16_t binding; Kind kind; Res res; };".into(),
        "// post: a border pass (zeros around a tensor in the scratch buffer): tensor index, B (x, y), cap (x, y); see \
         post_groups()"
            .into(),
        "struct GenModule { uint32_t offset, size; const char* entry; uint16_t local; uint8_t bind_count; GenBind \
         binds[16]; int8_t post_tensor; uint16_t post_b[2], post_cap[2]; };"
            .into(),
        "static const GenModule GEN_MODULES[] = {".into(),
    ];
    let mut number = HashMap::new();
    for (n, sha) in order.iter().copied().enumerate() {
        let blob = &by_sha[sha];
        let r = reflect(blob).map_err(|e| format!("{e} ({sha})"))?;
        if r.binds.len() > 16 {
            return Err(format!("too many bindings: {sha}"));
        }
        let (at, size) = pack.add(blob);
        let post = r.post.map_or_else(
            || "-1, {0, 0}, {0, 0}".to_string(),
            |p| format!("{}, {{{}, {}}}, {{{}, {}}}", p[0], p[1], p[2], p[3], p[4]),
        );
        let binds = list(r.binds.iter().map(|(b, kind, res)| format!("{{{b}, KIND_{kind}, RES_{res}}}")));
        out.push(format!(
            "    {{{at}, {size}, \"{}\", {}, {}, {{{binds}}}, {post}}},   // {n}: {sha}",
            r.entry,
            r.local,
            r.binds.len()
        ));
        number.insert(sha, n);
    }
    out.extend(
        [
            "};",
            "",
            "// a pass's groups: {s, a, b} for (ceil((W8 >> s) / a), ceil((H8 >> s) / b)), W8 and H8 the display size \
             rounded up to 8;",
            "// s = 255: a border pass, whose count its module gives (post_groups())",
            "struct GenGroups { uint16_t s, a, b; };",
            "// a preset of a size bucket: the network's passes in order, the groups of the prepass, each of those and \
             the postpass,",
            "// and the prepass and postpass by flags (see prepass_key() and postpass_key() in fsr4up.cpp)",
            "struct GenPreset { uint16_t model[25]; GenGroups groups[27]; uint16_t prepass[128]; uint16_t \
             postpass[32]; };",
            "// a size bucket: the largest display size of it, AMD's scratch buffer size, the standard and ultra \
             performance presets",
            "struct GenBucket { uint32_t max_w, max_h; uint64_t scratch; GenPreset preset[2]; };",
            "// a network: AMD's name of it, how many passes it has between the prepass and postpass, its tensors \
             (CsTensorSizes) by",
            "// level, the initializer buffers of its standard and ultra performance presets",
            "// caps: what the SPIR-V of its passes declares (OpCapability), as CAP_ bits",
        ]
        .map(String::from),
    );
    out.push(format!(
        "enum GenCap : uint32_t {{ {} }};",
        list(CAPS.iter().enumerate().map(|(i, (_, name))| format!("CAP_{name} = 1u << {i}")))
    ));
    out.push(
        "struct GenNet { const char* name; const char* amd_name; uint8_t passes, tensors; uint8_t tensor_shift[17]; \
         uint32_t init_offset[2], init_size; uint32_t caps; GenBucket buckets[3]; };"
            .into(),
    );
    out.push(format!(
        "enum GenNetId : uint8_t {{ {}, NET_COUNT }};",
        list(nets.iter().map(|n| format!("NET_{}", n.name.to_uppercase())))
    ));
    out.push("static const GenNet GEN_NETS[NET_COUNT] = {".into());
    let numbers = |shas: &[String]| list(shas.iter().map(|s| number[s.as_str()]));
    for net in &nets {
        let (first, second) = (pack.add(net.inits[0]), pack.add(net.inits[1]));
        if first.1 != second.1 {
            return Err(format!("the two initializer buffers of {} differ in size", net.name));
        }
        let mut caps = BTreeSet::new();
        for sha in net.buckets.iter().flat_map(|b| b.presets).flat_map(Passes::modules) {
            caps.extend(capabilities(&by_sha[sha])?);
        }
        let name_of = |c: &u32| CAPS.iter().find(|(n, _)| n == c).map(|(_, name)| format!("CAP_{name}"));
        let unknown: Vec<&u32> = caps.iter().filter(|c| name_of(c).is_none()).collect();
        if !unknown.is_empty() {
            return Err(format!("{}: capabilities this library does not know: {unknown:?}", net.name));
        }
        let passes = net.buckets.first().ok_or(format!("{}: no size buckets", net.name))?.presets[0].model.len();
        out.push(format!(
            "  {{\"{}\", \"{}\", {passes}, {}, {{{}}}, {{{}, {}}}, {}, {}, {{",
            net.name,
            net.amd_name,
            net.tensor_shift.len(),
            list(net.tensor_shift),
            first.0,
            second.0,
            first.1,
            caps.iter().filter_map(name_of).collect::<Vec<_>>().join(" | ")
        ));
        for bucket in &net.buckets {
            out.push(format!("    {{{}, {}, {}ull, {{", bucket.max[0], bucket.max[1], bucket.scratch));
            for p in bucket.presets {
                if p.model.len() != passes || p.groups.len() != p.model.len() + 2 {
                    return Err(format!("{} {}: the passes do not match", net.name, bucket.name));
                }
                let mut groups = Vec::new();
                for g in p.groups {
                    groups.push(match g {
                        Group::Post(word) if word == "post" => "{255, 0, 0}".to_string(),
                        Group::Post(word) => return Err(format!("{} {}: groups of {word}", net.name, bucket.name)),
                        Group::Sized(x) => format!("{{{}, {}, {}}}", x[0], x[1], x[2]),
                    });
                }
                out.push(format!(
                    "      {{{{{}}},\n       {{{}}},\n       {{{}}},\n       {{{}}}}},",
                    numbers(p.model),
                    groups.join(", "),
                    numbers(p.prepass),
                    numbers(p.postpass)
                ));
            }
            out.push("    }},".into());
        }
        out.push("  }},".into());
    }
    out.push("};".into());
    for k in EXTRA {
        out.push(format!("static const uint16_t GEN_{} = {};", k.to_uppercase(), number[extra(k)?]));
    }
    Ok((pack.0, out.join("\n") + "\n", order.len()))
}

/// `<generated>/assets.bin` and `<generated>/assets_gen.h` made from AMD's DLL as fsr4up-vk's `data/model.json` says:
/// what was made, for the log. An error is the step's: why, for the build's warning.
pub fn make(dll: &Path, model: &Path, generated: &Path) -> std::result::Result<String, String> {
    let read = |path: &Path| std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()));
    let model: Model =
        serde_json::from_slice(&read(model)?).map_err(|e| format!("fsr4up-vk's data/model.json does not read: {e}"))?;
    let (pack, header, modules) = generate(&read(dll)?, &model)?;
    std::fs::create_dir_all(generated).map_err(|e| format!("{}: {e}", generated.display()))?;
    // (written in place: the library's stamp is written after the compile, so a file cut short here is made again)
    for (name, bytes) in [("assets.bin", pack.as_slice()), ("assets_gen.h", header.as_bytes())] {
        let to = generated.join(name);
        std::fs::write(&to, bytes).map_err(|e| format!("{}: {e}", to.display()))?;
    }
    Ok(format!("{modules} modules, {} bytes", pack.len()))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One instruction: its first word, then its operands.
    fn op(code: u32, operands: &[u32]) -> Vec<u32> {
        let mut w = vec![((u32::try_from(operands.len()).unwrap() + 1) << 16) | code];
        w.extend(operands);
        w
    }

    /// A string as operands: its bytes, a NUL, and zeros to a whole word.
    fn text(s: &str) -> Vec<u32> {
        let mut b = s.as_bytes().to_vec();
        b.push(0);
        b.resize(b.len().next_multiple_of(4), 0);
        b.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect()
    }

    /// `OpName`: the variable `id` is called `s`.
    fn name(id: u32, s: &str) -> Vec<u32> {
        let mut a = vec![id];
        a.extend(text(s));
        op(5, &a)
    }

    /// A module of SPIR-V `version` with these instructions.
    fn module(version: u32, body: &[Vec<u32>]) -> Vec<u8> {
        let mut w = vec![0x0723_0203, version, 0, 100, 0];
        w.extend(body.iter().flatten());
        w.iter().flat_map(|x| x.to_le_bytes()).collect()
    }

    /// The instructions of a compute shader named `entry` that uses four variables: a sampled image at binding 3, a
    /// storage image at 1, a storage buffer at 0 and a uniform buffer at 2; a fifth, a sampler, is declared and not
    /// used. `listed`: whether the entry point lists them (SPIR-V 1.4 and later).
    fn shader(entry: &str, listed: bool, capability: u32) -> Vec<Vec<u32>> {
        let mut point = vec![5, 1];
        point.extend(text(entry));
        if listed {
            point.extend([10, 11, 12, 13]);
        }
        vec![
            op(17, &[1]),
            op(17, &[capability]),
            op(15, &point),
            op(16, &[1, 17, 8, 4, 2]),
            name(10, "r_input_color"),
            name(11, "rw_mlsr_output_color"),
            name(12, "ScratchBuffer"),
            name(13, "CsTensorSizes"),
            name(14, "g_history_sampler"),
            op(71, &[10, 33, 3]),
            op(71, &[10, 34, 0]),
            op(71, &[11, 33, 1]),
            op(71, &[12, 33, 0]),
            op(71, &[13, 33, 2]),
            op(71, &[14, 33, 4]),
            op(25, &[20, 6, 1, 0, 0, 0, 1, 0]), // (an image that is sampled)
            op(25, &[21, 6, 1, 0, 0, 0, 2, 0]), // (a storage image)
            op(30, &[22, 6]),
            op(26, &[23]),
            op(32, &[30, 0, 20]),
            op(32, &[31, 0, 21]),
            op(32, &[32, 12, 22]), // (StorageBuffer)
            op(32, &[33, 2, 22]),  // (Uniform)
            op(32, &[34, 0, 23]),
            op(59, &[30, 10, 0]),
            op(59, &[31, 11, 0]),
            op(59, &[32, 12, 12]),
            op(59, &[33, 13, 2]),
            op(59, &[34, 14, 0]),
        ]
    }

    /// The border pass's constants after [`shader`]'s instructions: tensor 5, B (7, 9), cap (100, 200).
    fn border() -> Vec<Vec<u32>> {
        vec![
            op(43, &[6, 40, 5]),
            op(43, &[6, 41, 7]),
            op(43, &[6, 42, 9]),
            op(43, &[6, 43, 100]),
            op(43, &[6, 44, 200]),
            op(44, &[7, 50, 41, 42]),
            op(44, &[7, 51, 43, 44]),
            op(65, &[8, 60, 13, 45, 40]),
            op(130, &[7, 61, 50, 62]),
            op(12, &[7, 63, 9, 38, 61, 51]),
        ]
    }

    /// `bytes` as a zlib stream at the level whose header is the one the DLL's streams have.
    fn deflated(bytes: &[u8]) -> Vec<u8> {
        use std::io::Write;
        let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::best());
        z.write_all(bytes).unwrap();
        let z = z.finish().unwrap();
        assert_eq!(z[..2], [0x78, 0xda]);
        z
    }

    const USED: [(u32, &str, &str); 4] =
        [(0, "SSBO", "SCRATCH"), (1, "STORAGE", "MLSR_OUT"), (2, "UBO", "UBO_TENSOR"), (3, "SAMPLED", "COLOR")];

    #[test]
    fn a_module_s_variables_are_the_ones_its_entry_point_lists_by_binding() {
        let r = reflect(&module(0x1_0500, &shader("main", true, 39))).unwrap();
        assert_eq!(r, Reflected { entry: "main".into(), local: 64, binds: USED.to_vec(), post: None });
        assert_eq!(capabilities(&module(0x1_0500, &shader("main", true, 39))).unwrap(), BTreeSet::from([1, 39]));
    }

    #[test]
    fn before_spirv_1_4_every_bound_variable_is_one_it_uses() {
        let r = reflect(&module(0x1_0300, &shader("main", false, 39))).unwrap();
        let mut all = USED.to_vec();
        all.push((4, "SAMPLER", "SAMPLER"));
        assert_eq!(r.binds, all);
    }

    #[test]
    fn a_border_pass_gives_its_tensor_and_counts() {
        let mut body = shader("pass3_post", true, 39);
        body.extend(border());
        assert_eq!(reflect(&module(0x1_0500, &body)).unwrap().post, Some([5, 7, 9, 100, 200]));
        // (without them the module is not the one the tables were made for)
        assert!(reflect(&module(0x1_0500, &shader("pass3_post", true, 39))).is_err());
    }

    #[test]
    fn what_is_not_as_the_tables_expect_is_an_error_and_no_panic() {
        let mut odd = shader("main", true, 39);
        odd[4] = name(10, "a_variable_of_a_newer_dll");
        assert_eq!(reflect(&module(0x1_0500, &odd)).unwrap_err(), "unknown shader variable a_variable_of_a_newer_dll");
        let mut other_set = shader("main", true, 39);
        other_set[10] = op(71, &[10, 34, 1]);
        assert!(reflect(&module(0x1_0500, &other_set)).is_err());
        let whole = module(0x1_0500, &shader("main", true, 39));
        for cut in [0, 3, 19, 21, whole.len() - 4, whole.len() - 1] {
            let _ = reflect(&whole[..cut]);
        }
        let mut no_words = whole.clone();
        no_words[20..24].copy_from_slice(&17u32.to_le_bytes()); // (an instruction that says it has no words)
        assert!(reflect(&no_words).is_err());
        assert!(reflect(b"not a module at all.").is_err());
    }

    #[test]
    fn the_modules_are_the_zlib_streams_that_start_as_spirv() {
        let (a, b) = (module(0x1_0500, &shader("main", true, 39)), module(0x1_0500, &shader("other", true, 22)));
        let mut d = b"MZ\x78\xda a stream's first bytes that is none \x78".to_vec();
        d.extend(deflated(b"a zlib stream that is not a module"));
        d.extend(deflated(&a));
        d.extend(b"\xda\x78\xda");
        d.extend(deflated(&b));
        d.extend(deflated(&a)); // (a module the file holds twice)
        d.extend(b"the file's end \x78\xda");
        assert_eq!(streams(&d).unwrap(), [a.clone(), b, a]);
        assert!(streams(b"").unwrap().is_empty());
        assert!(streams(b"\x78").unwrap().is_empty());
    }

    /// A model of one size bucket for a "DLL" that is `inits` (128 bytes each, the eight networks' buffers) and then
    /// the modules: `pass` (every network's one pass) and `post` (its prepass and postpass; FP8's other modules).
    fn model_of(d: &[u8], pass: &str, post: &str) -> String {
        let init = |n: usize| {
            format!(r#"{{"offset": {}, "size": 128, "sha256": "{}"}}"#, n * 128, sha256(&d[n * 128..n * 128 + 128]))
        };
        let preset = format!(
            r#"{{"model": ["{pass}"], "groups": [[0, 64, 2], "post", [1, 16, 8]], "prepass": ["{post}", "{pass}"],
                "postpass": ["{post}"]}}"#
        );
        let int8 = |n: usize, amd: &str| {
            format!(
                r#"{{"amd_name": "{amd}", "tensor_shift": [1, 0], "initializer": {}, "initializer_ultra": {},
                    "buckets": [{{"name": "1080", "max": [1920, 1080], "scratch": 777, "standard": {preset},
                                 "ultra": {preset}}}]}}"#,
                init(n),
                init(n + 1)
            )
        };
        let extra = list(EXTRA.iter().map(|k| format!(r#""{k}": "{post}""#)));
        format!(
            r#"{{"dll_sha256": "{}", "version": "9.9.9.9", "initializer": {}, "initializer_ultra": {},
                "scratch": {{"1080": 555}}, "groups": [[0, 64, 2], "post", [2, 32, 1]], "tensor_shift": [1, 0, 3],
                "extra": {{{extra}}},
                "buckets": [{{"name": "1080", "max": [1920, 1080], "model": ["{pass}"], "prepass": ["{post}"],
                             "postpass": ["{post}", "{pass}"], "scratch": 1}}],
                "int8": {{"i8": {}, "i8_navi2": {}, "lite": {}}}}}"#,
            sha256(d),
            init(0),
            init(1),
            int8(2, "FSR4-i8"),
            int8(4, "FSR4-i8-2"),
            int8(6, "FSR4L-i8")
        )
    }

    #[test]
    fn the_two_files_are_the_blobs_end_to_end_and_the_tables_that_index_them() {
        let pass = module(0x1_0500, &shader("pass1", true, 39));
        let mut body = shader("pass1_post", true, 22);
        body.extend(border());
        let post = module(0x1_0500, &body);
        let (pass_sha, post_sha) = (sha256(&pass)[..16].to_string(), sha256(&post)[..16].to_string());
        // (the "DLL": eight initializer buffers of 128 bytes, each its own bytes, then the modules deflated)
        let mut d: Vec<u8> = (0..8u8).flat_map(|n| [n + 1; 128]).collect();
        d.extend(deflated(&post));
        d.extend(deflated(&pass));
        let model: Model = serde_json::from_str(&model_of(&d, &pass_sha, &post_sha)).unwrap();
        let (pack, header, modules) = generate(&d, &model).unwrap();

        // (FP8's bucket names the pass first: module 0; the border pass is 1)
        assert_eq!(modules, 2);
        let at = |n: usize| n.next_multiple_of(16);
        let post_at = at(pass.len());
        let init_at: Vec<usize> = (0..8).map(|n| at(post_at + post.len()) + n * 128).collect();
        assert_eq!(pack[..pass.len()], pass);
        assert_eq!(pack[post_at..post_at + post.len()], post);
        for (n, &i) in init_at.iter().enumerate() {
            assert_eq!(pack[i..i + 128], d[n * 128..n * 128 + 128], "initializer {n}");
        }
        assert_eq!(pack.len(), init_at[7] + 128);

        let binds = "{0, KIND_SSBO, RES_SCRATCH}, {1, KIND_STORAGE, RES_MLSR_OUT}, {2, KIND_UBO, RES_UBO_TENSOR}, \
                     {3, KIND_SAMPLED, RES_COLOR}";
        let lines: Vec<&str> = header.lines().collect();
        assert!(lines[0].starts_with("// Generated by longshot-builder") && lines[0].contains("9.9.9.9"));
        assert_eq!(lines[1..3], ["#pragma once", ""]);
        assert!(lines[3].starts_with("enum Res : uint8_t { RES_SCRATCH, RES_INIT, "));
        assert!(lines[3].ends_with(", RES_UBO_WATERMARK, RES_COUNT };"));
        assert_eq!(lines[4], "enum Kind : uint8_t { KIND_SAMPLER, KIND_SAMPLED, KIND_STORAGE, KIND_UBO, KIND_SSBO };");
        assert_eq!(
            lines[9],
            format!(
                "    {{0, {}, \"pass1\", 64, 4, {{{binds}}}, -1, {{0, 0}}, {{0, 0}}}},   // 0: {pass_sha}",
                pass.len()
            )
        );
        assert_eq!(
            lines[10],
            format!(
                "    {{{post_at}, {}, \"pass1_post\", 64, 4, {{{binds}}}, 5, {{7, 9}}, {{100, 200}}}},   // 1: {post_sha}",
                post.len()
            )
        );
        assert_eq!(lines[11..13], ["};", ""]);
        assert!(header.contains("\nenum GenCap : uint32_t { CAP_SHADER = 1u << 0, CAP_FLOAT16 = 1u << 1, "));
        assert!(header.contains(", CAP_COOPERATIVE_MATRIX = 1u << 18 };\n"));
        assert!(header.contains("\nenum GenNetId : uint8_t { NET_FP8, NET_I8, NET_I8_NAVI2, NET_LITE, NET_COUNT };\n"));
        // (FP8: the model's groups and scratch size, the same preset twice)
        let fp8 = format!(
            "  {{\"fp8\", \"FSR4\", 1, 3, {{1, 0, 3}}, {{{}, {}}}, 128, CAP_SHADER | CAP_INT16 | CAP_INT8, {{\n    \
             {{1920, 1080, 555ull, {{\n{preset}\n{preset}\n    }}}},\n  }}}},\n",
            init_at[0],
            init_at[1],
            preset = "      {{0},\n       {{0, 64, 2}, {255, 0, 0}, {2, 32, 1}},\n       {1},\n       {1, 0}},"
        );
        assert!(header.contains(&fp8), "{header}");
        let lite = format!(
            "  {{\"lite\", \"FSR4L-i8\", 1, 2, {{1, 0}}, {{{}, {}}}, 128, CAP_SHADER | CAP_INT16 | CAP_INT8, {{\n    \
             {{1920, 1080, 777ull, {{\n{preset}\n{preset}\n    }}}},\n  }}}},\n}};\n",
            init_at[6],
            init_at[7],
            preset = "      {{0},\n       {{0, 64, 2}, {255, 0, 0}, {1, 16, 8}},\n       {1, 0},\n       {1}},"
        );
        assert!(header.contains(&lite), "{header}");
        assert!(header.ends_with("static const uint16_t GEN_DEBUG_B = 1;\nstatic const uint16_t GEN_WATERMARK = 1;\n"));
        assert!(header.contains("\nstatic const uint16_t GEN_SPD = 1;\nstatic const uint16_t GEN_RCAS_219 = 1;\n"));
    }

    #[test]
    fn another_dll_a_moved_buffer_or_a_missing_module_is_said() {
        let pass = module(0x1_0500, &shader("pass1", true, 39));
        let mut body = shader("pass1_post", true, 22);
        body.extend(border());
        let post = module(0x1_0500, &body);
        let (pass_sha, post_sha) = (sha256(&pass)[..16].to_string(), sha256(&post)[..16].to_string());
        let mut d: Vec<u8> = (0..8u8).flat_map(|n| [n + 1; 128]).collect();
        d.extend(deflated(&post));
        d.extend(deflated(&pass));
        let read = |text: &str| serde_json::from_str::<Model>(text).unwrap();
        let text = model_of(&d, &pass_sha, &post_sha);

        let mut other = d.clone();
        other.push(0);
        assert!(generate(&other, &read(&text)).unwrap_err().starts_with("not the DLL this was made for"));

        let moved = text.replacen(r#""offset": 128,"#, r#""offset": 129,"#, 1);
        assert_eq!(generate(&d, &read(&moved)).unwrap_err(), "the initializer_ultra buffer is not where it was");
        let past = text.replacen(r#""offset": 896,"#, r#""offset": 18446744073709551000,"#, 1);
        assert_eq!(generate(&d, &read(&past)).unwrap_err(), "the lite initializer_ultra buffer is not where it was");

        let absent = text.replace(&post_sha, "0123456789abcdef");
        assert_eq!(generate(&d, &read(&absent)).unwrap_err(), "modules not found in the DLL: 0123456789abcdef");

        let uneven = text.replacen(r#""groups": [[0, 64, 2], "post", [2, 32, 1]]"#, r#""groups": [[0, 64, 2]]"#, 1);
        assert_eq!(generate(&d, &read(&uneven)).unwrap_err(), "fp8 1080: the passes do not match");
    }

    #[test]
    fn the_files_are_written_in_the_folder_asked_for() {
        let dir = crate::scratch("fsr4-assets");
        let pass = module(0x1_0500, &shader("pass1", true, 39));
        let mut body = shader("pass1_post", true, 22);
        body.extend(border());
        let post = module(0x1_0500, &body);
        let mut d: Vec<u8> = (0..8u8).flat_map(|n| [n + 1; 128]).collect();
        d.extend(deflated(&pass));
        d.extend(deflated(&post));
        let (dll, model, generated) = (dir.join("amd.dll"), dir.join("model.json"), dir.join("work").join("gen"));
        std::fs::write(&dll, &d).unwrap();
        std::fs::write(&model, model_of(&d, &sha256(&pass)[..16], &sha256(&post)[..16])).unwrap();
        let said = make(&dll, &model, &generated).unwrap();
        let (pack, header) = (std::fs::read(generated.join("assets.bin")).unwrap(), generated.join("assets_gen.h"));
        assert_eq!(said, format!("2 modules, {} bytes", pack.len()));
        assert!(std::fs::read_to_string(header).unwrap().contains("static const GenNet GEN_NETS[NET_COUNT] = {"));
        std::fs::write(&model, "{}").unwrap();
        assert!(make(&dll, &model, &generated).unwrap_err().starts_with("fsr4up-vk's data/model.json does not read"));
        assert!(make(&dir.join("none.dll"), &model, &generated).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
