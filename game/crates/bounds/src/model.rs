//! Relocate the selected model inputs into private storage for the kernel's flat-window ABI.
//! The palette keeps its original u16 indices and reads fresh matrix ranges on each call.
use crate::{
    Error, ffi,
    input::{self, Inputs, Record},
    layout::*,
    palette::{Palette, grow},
};
use core::cell::RefCell;
use tables::TablePage;
pub(crate) mod gather;
mod tables;
use gather::{Gather, field};
#[derive(Default)]
struct Scratch {
    bytes: Vec<u8>,
    fixed_count: Option<usize>,
    meshes: Vec<Mesh>,
    reads: Gather,
    tables: TablePage,
    selected: Palette,
}
thread_local! { static SCRATCH: RefCell<Scratch> = RefCell::default(); }

const MODEL: usize = 0;
const CLASS: usize = MODEL + BOX_MODEL_BYTES;
const HOLDER: usize = CLASS + CLASS_MESH_BOX as usize + 8;
const OUT: usize = HOLDER + HOLDER_BYTES;
const STACK: usize = OUT + BOX_SIZE + BOX_FRAME;
const TABLES: usize = STACK;

fn pointer(bytes: &mut [u8], at: usize, target: usize) {
    bytes[at..at + 8].copy_from_slice(&(target as u64).to_le_bytes());
}
fn index(bytes: &[u8], at: usize) -> usize {
    u16::from_le_bytes([bytes[at], bytes[at + 1]]) as usize
}

#[derive(Default, Clone, Copy)]
struct Mesh {
    resolved: bool,
    shape: u64,
    key: u16,
    entry: u64,
    record: u64,
    box_table: u64,
    selector: Option<u64>,
    local: u64,
    multi: u8,
    bones: usize,
    list: u64,
    single: [u8; 2],
    bones_at: usize,
}

pub struct ResultBox {
    pub result: ffi::BoxResult,
    pub populated: bool,
    pub transformed: bool,
}
pub fn compute(model: u64, out: u64, flags: u32, stack: u64, fz: i32) -> Result<ResultBox, Error> {
    let inputs = Inputs::new(out, BOX_SIZE as u64, stack, BOX_FRAME as u64)?;
    inputs.at(model, MODEL_MESH_COUNT, 2)?;
    let mut header = Record::<{ MODEL_SHIFT_FLAG + 2 }>::starting_at(model, MODEL_MESH_COUNT, 2);
    let count = header.field::<2>(MODEL_MESH_COUNT)?;
    let n = u16::from_le_bytes(count) as usize;
    SCRATCH.with_borrow_mut(|scratch| {
        let Scratch { bytes, fixed_count, meshes, reads, tables, selected } = scratch;
        reads.clear();
        grow(bytes, STACK)?;
        bytes[MODEL_MESH_COUNT..MODEL_MESH_COUNT + 2].copy_from_slice(&count);
        selected.clear();
        let mut holder = 0;
        let mut entry = 0;
        let mut local = 0;
        let mut key = 0;
        let mut staged_entry = 0;
        let mut staged_local = 0;
        if n != 0 {
            inputs.at(model, 0, BOX_MODEL_BYTES)?;
            header.expand();
            let class = header.pointer(0)?;
            inputs.at(class, CLASS_SHAPE as usize, (CLASS_MESH_BOX - CLASS_SHAPE) as usize + 8)?;
            let table = Record::<{ (CLASS_MESH_BOX - CLASS_SHAPE) as usize + 8 }>::new(class + CLASS_SHAPE);
            for (offset, target) in [(CLASS_SHAPE, SHAPE_FN), (CLASS_MESH_BOX, MESH_BOX_FN)] {
                if table.pointer((offset - CLASS_SHAPE) as usize)? != target {
                    return Err(Error::ClassFunction);
                }
                bytes[CLASS + offset as usize..CLASS + offset as usize + 8].copy_from_slice(&target.to_le_bytes());
            }
            let indices = header.pointer(MODEL_INDICES)?;
            let shapes = header.pointer(MODEL_SHAPES)?;
            let adjacent = header.field::<16>(MODEL_HOLDER as usize)?;
            let [holder_bits, entry_bits] = *adjacent.as_chunks::<8>().0 else { unreachable!() };
            holder = u64::from_le_bytes(holder_bits);
            let entries = u64::from_le_bytes(entry_bits);
            let shift = header.field::<2>(MODEL_SHIFT_FLAG)?;
            bytes[MODEL_SHIFT_FLAG..MODEL_SHIFT_FLAG + 2].copy_from_slice(&shift);
            if u16::from_le_bytes(shift) & 0x100 != 0 {
                bytes[MODEL_SHIFT..MODEL_SHIFT + 12].copy_from_slice(&header.field::<12>(MODEL_SHIFT)?);
            }
            let indices_at = TABLES;
            let shapes_at = indices_at + 2 * n;
            let entries_at = shapes_at + 8 * n;
            let meshes_at = entries_at + n * MESH_ENTRY_SIZE;
            const MESH_BYTES: usize = SHAPE_KEY + 2 + MESH_RECORD_BYTES + BOX_SIZE;
            let shape_at = |i: usize| meshes_at + i * MESH_BYTES;
            let record_at = |i: usize| shape_at(i) + SHAPE_KEY + 2;
            let local_at = |i: usize| record_at(i) + MESH_RECORD_BYTES;
            let mut next = shape_at(n);
            grow(bytes, next)?;
            // Private mesh identities and pointer slots depend only on the count.
            // Rebuild their layout after a size change. All guest pointers, indices,
            // flags, bone lists and numeric inputs are still read afresh.
            if *fixed_count != Some(n) {
                pointer(bytes, MODEL, CLASS);
                pointer(bytes, MODEL_HOLDER as usize, HOLDER);
                pointer(bytes, MODEL_INDICES, indices_at);
                pointer(bytes, MODEL_SHAPES, shapes_at);
                pointer(bytes, MODEL_ENTRIES, entries_at);
                for i in 0..n {
                    let synthetic = (i as u16).to_le_bytes();
                    pointer(bytes, shapes_at + 8 * i, shape_at(i));
                    bytes[shape_at(i) + SHAPE_KEY..record_at(i)].copy_from_slice(&synthetic);
                    pointer(bytes, entries_at + MESH_ENTRY_SIZE * i, record_at(i));
                    bytes[record_at(i) + MESH_FLAGS] = 0x10;
                    bytes[record_at(i) + MESH_SELECTED] = 0;
                    pointer(bytes, record_at(i) + MESH_LOCAL_BOXES as usize, local_at(i));
                }
                *fixed_count = Some(n);
            }
            inputs.at(indices, 0, 2 * n)?;
            let page = tables.load(&inputs, indices, 2 * n, shapes, entries);
            if let Some(list) = page.bytes(indices, 2 * n) {
                bytes[indices_at..shapes_at].copy_from_slice(list);
            } else {
                input::copy(indices, &mut bytes[indices_at..shapes_at])?;
            }
            meshes.resize(n, Mesh::default());

            // Metadata often shares a page. Follow the links inside its fresh snapshot,
            // validating the guest range on each edge. Else gather unresolved links by level.
            let mut remaining = false;
            for (i, m) in meshes.iter_mut().enumerate() {
                let shape_index = index(bytes, indices_at + 2 * i);
                let at = shapes.checked_add((8 * shape_index) as u64).ok_or(Error::Range)?;
                m.resolved = page.resolve(at, entries, m)?;
                if !m.resolved {
                    remaining = true;
                    reads.push(i, inputs.at(at, 0, 8)?, 8);
                }
                bytes[indices_at + 2 * i..indices_at + 2 * i + 2].copy_from_slice(&(i as u16).to_le_bytes());
            }
            if remaining {
                reads.read_cached(page, |i, at, data| {
                    meshes[i].shape = u64::from_le_bytes(field(data, at, 0)?);
                    Ok(())
                })?;
                for (i, m) in meshes.iter().enumerate().filter(|(_, m)| !m.resolved) {
                    reads.push(i, inputs.at(m.shape, SHAPE_KEY, 2)?, 2);
                }
                reads.read_cached(page, |i, at, data| {
                    meshes[i].key = u16::from_le_bytes(field(data, at, 0)?);
                    Ok(())
                })?;
                for (i, m) in meshes.iter_mut().enumerate().filter(|(_, m)| !m.resolved) {
                    m.entry = inputs.at(entries, usize::from(m.key) * MESH_ENTRY_SIZE, 8)?;
                    reads.push(i, m.entry, 8);
                }
                reads.read_cached(page, |i, at, data| {
                    meshes[i].record = u64::from_le_bytes(field(data, at, 0)?);
                    Ok(())
                })?;
            }
            for (i, m) in meshes.iter().enumerate() {
                reads.push(i, inputs.at(m.record, 0, MESH_RECORD_BYTES)?, MESH_RECORD_BYTES);
            }
            reads.read(|i, at, data| {
                let m = &mut meshes[i];
                if flags & 1 != 0 && field::<1>(data, at, MESH_FLAGS)?[0] & 0x10 == 0 {
                    return Err(Error::PerVertex);
                }
                let [multi, selected] = field(data, at, MESH_MULTI)?;
                m.multi = multi;
                m.selector =
                    if selected != 0 { Some(u64::from_le_bytes(field(data, at, MESH_SELECTOR)?)) } else { None };
                m.box_table = u64::from_le_bytes(field(data, at, MESH_LOCAL_BOXES as usize)?);
                m.local = m.box_table;
                if multi == 0 {
                    m.bones = 1;
                    m.single = field(data, at, MESH_SINGLE)?;
                } else {
                    m.bones = usize::from(u16::from_le_bytes(field(data, at, MESH_BONE_COUNT)?));
                    if m.bones != 0 {
                        m.list = inputs.at(u64::from_le_bytes(field(data, at, MESH_BONES)?), 0, 2 * m.bones)?;
                    }
                }
                Ok(())
            })?;
            inputs.at(holder, 0, HOLDER_BYTES)?;
            for (i, m) in meshes.iter().enumerate() {
                if let Some(addr) = m.selector {
                    reads.push(i, inputs.at(addr, SELECTOR_INDEX, 2)?, 2);
                }
            }
            reads.read(|i, at, data| {
                let selector = usize::from(u16::from_le_bytes(field(data, at, 0)?));
                meshes[i].local = inputs.at(meshes[i].box_table, selector * BOX_SIZE, BOX_SIZE)?;
                Ok(())
            })?;
            for (i, m) in meshes.iter_mut().enumerate() {
                inputs.at(m.local, 0, BOX_SIZE)?;
                bytes[record_at(i) + MESH_MULTI] = m.multi;
                bytes[record_at(i) + MESH_BONE_COUNT..record_at(i) + MESH_BONE_COUNT + 2]
                    .copy_from_slice(&(m.bones as u16).to_le_bytes());
                if m.bones != 0 {
                    reads.push(i * 2, m.local, BOX_SIZE);
                    if m.multi != 0 {
                        m.bones_at = next;
                        pointer(bytes, record_at(i) + MESH_BONES, next);
                        next = next.checked_add(m.bones * 2).ok_or(Error::Range)?;
                        reads.push(i * 2 + 1, m.list, m.bones * 2);
                    } else {
                        m.bones_at = record_at(i) + MESH_SINGLE;
                        bytes[m.bones_at..m.bones_at + 2].copy_from_slice(&m.single);
                    }
                }
            }
            grow(bytes, next)?;
            reads.read(|slot, at, data| {
                let i = slot / 2;
                let (dest, size) =
                    if slot % 2 == 0 { (local_at(i), BOX_SIZE) } else { (meshes[i].bones_at, meshes[i].bones * 2) };
                let dest = &mut bytes[dest..dest + size];
                if let Some(data) = data {
                    dest.copy_from_slice(data);
                } else {
                    input::copy(at, dest)?;
                }
                Ok(())
            })?;
            let last = &meshes[n - 1];
            key = last.key;
            entry = last.entry;
            local = last.local;
            staged_entry = entries_at + (n - 1) * MESH_ENTRY_SIZE;
            staged_local = local_at(n - 1);
            for m in meshes.iter() {
                if m.bones != 0 {
                    selected.select(bytes[m.bones_at..m.bones_at + 2 * m.bones].as_chunks::<2>().0);
                }
            }
            if selected.any() {
                let base = input::pointer(holder, PALETTE)?;
                let at = selected.copy(&inputs, base, bytes, next)?;
                pointer(bytes, HOLDER + PALETTE, at);
            }
        }
        let private = ffi::BoxCall {
            mem: bytes.as_mut_ptr(),
            end: bytes.len() as u64,
            model: MODEL as u64,
            out: OUT as u64,
            stack: STACK as u64,
            flags,
            fz,
            shape_fn: SHAPE_FN,
            mesh_box_fn: MESH_BOX_FN,
            fpsr: native_hook::regs::FPSR_FLAGS,
        };
        let mut result = ffi::BoxResult::default();
        #[cfg(test)]
        let kernel = super::tests::BOX_KERNEL.get();
        #[cfg(not(test))]
        let kernel = ffi::bounds_model_box_80ba37a0;
        // At the float control the kernel's proof had (native_hook::fp), the caller's put back after.
        let done = native_hook::fp::at_default(|| {
            // SAFETY: the selected inputs and all pointers the kernel follows refer to the private allocation.
            unsafe { kernel(&private, &mut result) }
        });
        if done == 0 {
            return Err(match result.why {
                1 => Error::Range,
                2 => Error::Alias,
                3 => Error::ClassFunction,
                4 => Error::PerVertex,
                5 => Error::Float,
                7 => Error::Nan,
                _ => Error::Other,
            });
        }
        // Translate the selected synthetic record and shape back to their guest identities for the save area.
        if n != 0 {
            let relocate =
                |value: u64, staged: usize, guest: u64| guest.wrapping_add(value.wrapping_sub(staged as u64));
            result.left.holder = relocate(result.left.holder, HOLDER, holder);
            result.left.entry = relocate(result.left.entry, staged_entry, entry);
            result.left.local_box = relocate(result.left.local_box, staged_local, local);
            result.left.key = result.left.key.wrapping_sub((n - 1) as u32).wrapping_add(u32::from(key));
        }
        Ok(ResultBox { result, populated: n != 0, transformed: selected.any() })
    })
}
