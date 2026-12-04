//! Where discovery starts: the entry candidates of every module (its code start, init and fini, unwind starts, exports,
//! relocated code addresses, BL targets, init array), the code addresses the code takes with ADR or ADRP+ADD outside
//! the unwind-covered functions, the host's functions (the image's hooks), the `.eh_frame_hdr` starts and the symbol
//! names.

use crate::classify::{adr, adrp, bl_target};
use crate::module::{self, ModuleInfo, RelocKind};
use crate::walk::Inputs;
use image::Image;
use std::collections::{BTreeSet, HashMap};
use std::ops::Range;

/// The modules' tables could not be read.
pub type Error = module::Error;

/// Every module's tables, in the image's module order.
pub fn modules(image: &Image) -> Result<Vec<ModuleInfo>, Error> {
    image.modules().iter().map(|m| module::read(image, m)).collect()
}

/// Everything a discovery of `image` starts from, made from the image alone.
pub fn inputs(image: &Image) -> Result<Inputs, Error> {
    let modules = modules(image)?;
    let mut entries = candidates(image, &modules);
    entries.extend(module_address_refs(image, &modules));
    let hooks = image.hooks().iter().map(|h| (h.addr, h.name.clone())).collect::<std::collections::BTreeMap<_, _>>();
    entries.extend(hooks.keys().copied());
    let mut eh_starts: Vec<u64> = modules.iter().flat_map(|m| m.eh_funcs.iter().map(|f| m.base + f)).collect();
    eh_starts.sort_unstable();
    Ok(Inputs { entries, hooks, eh_starts, names: names(&modules) })
}

/// The code addresses taken with ADR or ADRP+ADD, using the modules' unwind spans to exclude interior labels.
pub fn module_address_refs(image: &Image, modules: &[ModuleInfo]) -> BTreeSet<u64> {
    let mut spans: Vec<_> = modules.iter().flat_map(|m| module::fde_spans(image, m)).collect();
    spans.sort_by_key(|r| (r.start, r.end));
    code_address_refs(image, &spans)
}

/// The image builder's entry candidates (each module's code start, DT_INIT and DT_FINI, its unwind starts, its
/// exported functions, every RELATIVE and ABS64 value that lands in code, every BL target, its init array), the ones
/// in code.
pub fn candidates(image: &Image, modules: &[ModuleInfo]) -> BTreeSet<u64> {
    let mut e = BTreeSet::new();
    for m in modules {
        e.insert(m.text.start);
        e.extend(m.init_fini.iter().map(|o| m.base + o));
        e.extend(m.eh_funcs.iter().map(|f| m.base + f));
        e.extend(m.symbols.iter().filter(|s| s.defined && s.kind == 2 && s.value != 0).map(|s| m.base + s.value));
        for r in &m.relocs {
            if matches!(r.kind, RelocKind::Relative | RelocKind::Abs64)
                && let Some(v) = image.u64(m.base + r.offset)
                && image.in_code(v)
            {
                e.insert(v);
            }
        }
        // BL targets (not ADR / ADRP+ADD targets: most are jump-table bases, which would cut functions in two)
        for pc in m.text.clone().step_by(4) {
            if let Some(t) = image.word(pc).and_then(|w| bl_target(w, pc)) {
                e.insert(t);
            }
        }
        for slot in &m.init_array {
            if let Some(v) = image.u64(m.base + slot)
                && image.in_code(v)
            {
                e.insert(v);
            }
        }
    }
    e.retain(|&a| image.in_code(a));
    e
}

/// The defined function symbols by address: the first name of each, in module and table order (nx_image's
/// `symbol_names`).
pub fn names(modules: &[ModuleInfo]) -> HashMap<u64, String> {
    let mut names = HashMap::new();
    for m in modules {
        for s in &m.symbols {
            if s.is_function() && !s.name.is_empty() {
                names.entry(m.base + s.value).or_insert_with(|| s.name.clone());
            }
        }
    }
    names
}

/// The 4-aligned code addresses ADR or ADRP followed by an ADD on its register (within four instructions) form in the
/// `.text` segments, without the ones strictly inside a function the unwind spans cover: such functions are found from their unwind entries anyway, and a label inside one as an entry
/// would lift the rest of it again.
pub fn code_address_refs(image: &Image, spans: &[Range<u64>]) -> BTreeSet<u64> {
    let texts = image.code();
    let mut found = BTreeSet::new();
    for text in texts {
        let words: Vec<u32> = text.clone().step_by(4).map(|pc| image.word(pc).unwrap_or(0)).collect();
        let pc_of = |i: usize| text.start + 4 * i as u64;
        for (i, &w) in words.iter().enumerate() {
            let pc = pc_of(i);
            if let Some(t) = adr(w, pc) {
                found.insert(t);
            } else if let Some(page) = adrp(w, pc) {
                for y in words.iter().skip(i + 1).take(4) {
                    if y & 0xffc0_0000 == 0x9100_0000 && (y >> 5) & 31 == w & 31 {
                        found.insert(page.wrapping_add(u64::from((y >> 10) & 0xfff)));
                    }
                }
            }
        }
    }
    found.retain(|&t| t % 4 == 0 && texts.iter().any(|r| r.contains(&t)));
    if spans.is_empty() {
        return found;
    }
    // the latest end among the spans starting at or before each address (spans may nest or repeat)
    let starts: Vec<u64> = spans.iter().map(|s| s.start).collect();
    let start_set: std::collections::HashSet<u64> = starts.iter().copied().collect();
    let mut best = Vec::with_capacity(spans.len());
    let mut most = 0u64;
    for s in spans {
        most = most.max(s.end);
        best.push(most);
    }
    found.retain(|&t| {
        let k = starts.partition_point(|&s| s <= t);
        let within = k > 0 && t < best[k - 1] && !start_set.contains(&t);
        !within
    });
    found
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[allow(clippy::single_range_in_vec_init)] // (one span each: a list of ranges, as fde_spans gives)
    fn spans_filter_inner_addresses() {
        // a made-up text of: adr x0, #8 (to 0x1008, inside the span 0x1000..0x1100) and adr x1, #0x200 (outside it)
        let mut mem = vec![0u8; 0x400];
        mem[0..4].copy_from_slice(&0x1000_0040u32.to_le_bytes());
        mem[4..8].copy_from_slice(&0x1000_1001u32.to_le_bytes());
        let module = image::Module {
            name: "m".into(),
            base: 0x1000,
            size: 0x400,
            build_id: String::new(),
            segments: vec![image::Segment { name: ".text".into(), addr: 0x1000, size: 0x400 }],
        };
        let img = Image::new(0x1000, mem, vec![module]).unwrap();
        let all = code_address_refs(&img, &[]);
        assert!(all.contains(&0x1008) && all.contains(&0x1204));
        let outside = code_address_refs(&img, &[0x1000..0x1100]);
        assert!(!outside.contains(&0x1008) && outside.contains(&0x1204));
        // a span's own start is kept
        assert!(code_address_refs(&img, &[0x1008..0x1100]).contains(&0x1008));
    }

    fn movz(reg: u32, value: u32) -> u32 {
        0x5280_0000 | ((value & 0xFFFF) << 5) | reg
    }

    fn movk(reg: u32, value: u32) -> u32 {
        0x72A0_0000 | (((value >> 16) & 0xFFFF) << 5) | reg
    }

    /// `add x16, x16, x<reg>`: the constant added to another register.
    fn add_to(reg: u32) -> u32 {
        0x8B00_0000 | (reg << 16) | (16 << 5) | 16
    }

    /// `blr x16`: the sum called.
    const BLR: u32 = 0xD63F_0200;
    /// `br x16`: the sum jumped to.
    const BR: u32 = 0xD61F_0200;

    #[test]
    fn a_mod_module_s_added_movz_movk_constant_in_main_is_an_entry() {
        // main's code is 0x200 bytes; its unwind table has one function, 0x140..0x160. The mod builds offsets the way
        // the old entries() took them: MOVZ, MOVK lsl 16, then ADD to another register, and calls (BLR) or jumps to
        // (BR) the sum. 0x108 is in main and 4-aligned, 0x140 that function's start, 0x14C a jump into it; the others
        // are not taken.
        let main_base = 0x8000_0000u64;
        let mod_base = 0x8000_0300u64;
        let mut mem = vec![0u8; 0x400];
        let put = |mem: &mut [u8], at: usize, words: &[u32]| {
            for (i, w) in words.iter().enumerate() {
                mem[at + 4 * i..at + 4 * i + 4].copy_from_slice(&w.to_le_bytes());
            }
        };
        // (the same shape in main, of an address only main builds: not an entry)
        put(&mut mem, 0, &[movz(10, 0x11C), movk(10, 0x11C), add_to(10), BLR]);
        // (main's .eh_frame_hdr at 0x200: version 1, a table of one function, 0x140, whose FDE at 0x240 spans 0x20)
        put(&mut mem, 0x200, &[0x3B03_1B01, 0, 1, (0x140u32).wrapping_sub(0x200), 0x40]);
        put(&mut mem, 0x240, &[12, 1, (0x140u32).wrapping_sub(0x248), 0x20]);
        let nop = 0xD503_201Fu32;
        let ldr_x0 = 0xF940_0200u32; // ldr x0, [x16]
        let ldr_x16 = 0xF940_0210u32; // ldr x16, [x16]
        put(
            &mut mem,
            0x300,
            &[
                movz(10, 0x108),
                movk(10, 0x108),
                add_to(10),
                BLR,
                movz(14, 0x104),
                movk(14, 0x104),
                nop,
                movz(12, 0x10A),
                movk(12, 0x10A),
                add_to(12),
                BLR,
                movz(13, 0x5000),
                movk(13, 0x5000),
                add_to(13),
                BLR,
                movz(9, 0x110),
                movk(9, 0x110),
                movz(9, 1),
                add_to(9),
                BLR,
                movz(8, 0x114),
                movk(8, 0x114),
                nop,
                nop,
                nop,
                nop,
                add_to(8),
                BLR,
                movz(7, 0x118),
                movk(7, 0x118),
                add_to(7),
                ldr_x0,
                movz(6, 0x120),
                movk(6, 0x120),
                add_to(6),
                ldr_x16,
                BLR,
                movz(5, 0x124),
                movk(5, 0x124),
                add_to(5),
                nop,
                nop,
                nop,
                nop,
                nop,
                nop,
                nop,
                nop,
                BLR,
                movz(4, 0x148),
                movk(4, 0x148),
                add_to(4),
                BLR,
                movz(3, 0x140),
                movk(3, 0x140),
                add_to(3),
                nop,
                BLR,
                movz(2, 0x14C),
                movk(2, 0x14C),
                add_to(2),
                BR,
            ],
        );
        let module = |name: &str, base: u64, size: u64, text: u64| image::Module {
            name: name.into(),
            base,
            size,
            build_id: String::new(),
            segments: vec![image::Segment { name: ".text".into(), addr: base, size: text }],
        };
        let img = image::Image::new(
            main_base,
            mem,
            vec![module("main", main_base, 0x300, 0x200), module("mod0.subsdk0", mod_base, 0x100, 0x100)],
        )
        .unwrap();
        let info = |name: &str, base: u64, text: std::ops::Range<u64>| ModuleInfo {
            name: name.into(),
            base,
            size: text.end - base,
            text,
            init_fini: Vec::new(),
            symbols: Vec::new(),
            relocs: Vec::new(),
            init_array: Vec::new(),
            eh_frame_hdr: 0..0,
            eh_funcs: Vec::new(),
        };
        let main = ModuleInfo {
            size: 0x300,
            eh_frame_hdr: 0x200..0x214,
            ..info("main", main_base, main_base..main_base + 0x200)
        };
        let found = candidates(&img, &[main, info("mod0.subsdk0", mod_base, mod_base..mod_base + 0x100)]);
        assert!(found.contains(&(main_base + 0x108)), "the offset it adds and calls is not an entry");
        assert!(!found.contains(&(main_base + 0x104)), "a constant it only builds");
        assert!(!found.contains(&(main_base + 0x10A)), "not 4-aligned");
        assert!(!found.contains(&(main_base + 0x5000)), "outside main's code");
        assert!(!found.contains(&(main_base + 0x110)), "the register is set again before the add");
        assert!(!found.contains(&(main_base + 0x114)), "the add is more than four instructions later");
        assert!(!found.contains(&(main_base + 0x11C)), "main's own constant is not scanned");
        assert!(!found.contains(&(main_base + 0x118)), "an offset added to a pointer and read through is no call");
        assert!(!found.contains(&(main_base + 0x120)), "the sum is loaded from before the call: not the address");
        assert!(!found.contains(&(main_base + 0x124)), "the call is more than eight instructions after the add");
        assert!(!found.contains(&(main_base + 0x148)), "a call strictly inside a function main's unwind table has");
        assert!(found.contains(&(main_base + 0x140)), "a call of that function's start");
        assert!(found.contains(&(main_base + 0x14C)), "a jump back into that function (after a patch's stub)");
    }
}
