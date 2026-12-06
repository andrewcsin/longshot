//! Relocate the selected model inputs into private storage for the kernel's flat-window ABI.
//! The palette keeps its original u16 indices. Only selected matrices are copied on each call.
use crate::{
    Error, ffi,
    input::{self, Inputs},
    layout::*,
    palette::{Palette, grow},
};
use core::cell::RefCell;
thread_local! { static BYTES: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) }; }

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

struct MeshTable {
    shapes: u64,
    entries: u64,
    holder: u64,
    flags: u32,
}
struct Mesh {
    key: u16,
    entry: u64,
    local: u64,
    multi: u8,
    bones: usize,
    list: u64,
}
impl MeshTable {
    fn mesh(&self, inputs: &Inputs, shape_index: usize, first: bool) -> Result<Mesh, Error> {
        let shape = inputs.pointer(self.shapes, 8 * shape_index)?;
        let key = u16::from_le_bytes(inputs.read(shape, SHAPE_KEY)?);
        let entry = inputs.at(self.entries, usize::from(key) * MESH_ENTRY_SIZE, 8)?;
        let record = u64::from_le_bytes(input::read(entry, 0)?);
        inputs.at(record, 0, MESH_RECORD_BYTES)?;
        if self.flags & 1 != 0 && input::read::<1>(record, MESH_FLAGS)?[0] & 0x10 == 0 {
            return Err(Error::PerVertex);
        }
        if first {
            inputs.at(self.holder, 0, HOLDER_BYTES)?;
        }
        let [multi, selected] = input::read::<2>(record, MESH_MULTI)?;
        let selector = if selected != 0 {
            let object = input::pointer(record, MESH_SELECTOR)?;
            usize::from(u16::from_le_bytes(inputs.read(object, SELECTOR_INDEX)?))
        } else {
            0
        };
        let boxes = input::pointer(record, MESH_LOCAL_BOXES as usize)?;
        let local = inputs.at(boxes, selector * BOX_SIZE, BOX_SIZE)?;
        let (bones, list) = if multi == 0 {
            (1, record + MESH_SINGLE as u64)
        } else {
            let n = usize::from(u16::from_le_bytes(input::read(record, MESH_BONE_COUNT)?));
            let list = if n == 0 { 0 } else { inputs.at(input::pointer(record, MESH_BONES)?, 0, 2 * n)? };
            (n, list)
        };
        Ok(Mesh { key, entry, local, multi, bones, list })
    }
}

pub struct ResultBox {
    pub result: ffi::BoxResult,
    pub populated: bool,
    pub transformed: bool,
}
pub fn compute(model: u64, out: u64, flags: u32, stack: u64, fz: i32) -> Result<ResultBox, Error> {
    let inputs = Inputs::new(out, BOX_SIZE as u64, stack, BOX_FRAME as u64)?;
    let count = inputs.read::<2>(model, MODEL_MESH_COUNT)?;
    let n = u16::from_le_bytes(count) as usize;
    BYTES.with_borrow_mut(|bytes| {
        grow(bytes, STACK)?;
        bytes[MODEL_MESH_COUNT..MODEL_MESH_COUNT + 2].copy_from_slice(&count);
        let mut selected = Palette::new();
        let mut holder = 0;
        let mut entry = 0;
        let mut local = 0;
        let mut key = 0;
        let mut staged_entry = 0;
        let mut staged_local = 0;
        if n != 0 {
            inputs.at(model, 0, BOX_MODEL_BYTES)?;
            let class = input::pointer(model, 0)?;
            inputs.at(class, CLASS_SHAPE as usize, (CLASS_MESH_BOX - CLASS_SHAPE) as usize + 8)?;
            for (offset, target) in [(CLASS_SHAPE, SHAPE_FN), (CLASS_MESH_BOX, MESH_BOX_FN)] {
                if input::pointer(class, offset as usize)? != target {
                    return Err(Error::ClassFunction);
                }
                bytes[CLASS + offset as usize..CLASS + offset as usize + 8].copy_from_slice(&target.to_le_bytes());
            }
            let indices = input::pointer(model, MODEL_INDICES)?;
            let shapes = input::pointer(model, MODEL_SHAPES)?;
            let adjacent = input::read::<16>(model, MODEL_HOLDER as usize)?;
            let [holder_bits, entry_bits] = *adjacent.as_chunks::<8>().0 else { unreachable!() };
            holder = u64::from_le_bytes(holder_bits);
            let entries = u64::from_le_bytes(entry_bits);
            let shift = input::read::<2>(model, MODEL_SHIFT_FLAG)?;
            bytes[MODEL_SHIFT_FLAG..MODEL_SHIFT_FLAG + 2].copy_from_slice(&shift);
            if u16::from_le_bytes(shift) & 0x100 != 0 {
                bytes[MODEL_SHIFT..MODEL_SHIFT + 12].copy_from_slice(&input::read::<12>(model, MODEL_SHIFT)?);
            }
            let indices_at = TABLES;
            let shapes_at = indices_at + 2 * n;
            let entries_at = shapes_at + 8 * n;
            let mut next = entries_at + n * MESH_ENTRY_SIZE;
            grow(bytes, next)?;
            pointer(bytes, MODEL, CLASS);
            pointer(bytes, MODEL_HOLDER as usize, HOLDER);
            pointer(bytes, MODEL_INDICES, indices_at);
            pointer(bytes, MODEL_SHAPES, shapes_at);
            pointer(bytes, MODEL_ENTRIES, entries_at);
            input::copy(inputs.at(indices, 0, 2 * n)?, &mut bytes[indices_at..shapes_at])?;
            let source = MeshTable { shapes, entries, holder, flags };
            for i in 0..n {
                let pos = indices_at + 2 * i;
                let mesh = source.mesh(&inputs, index(bytes, pos), i == 0)?;
                key = mesh.key;
                entry = mesh.entry;
                local = mesh.local;
                let count = mesh.bones;
                let shape_at = next;
                let record_at = shape_at + SHAPE_KEY + 2;
                let local_at = record_at + MESH_RECORD_BYTES;
                let bones_at = local_at + BOX_SIZE;
                next = bones_at + 2 * count;
                grow(bytes, next)?;
                let synthetic = (i as u16).to_le_bytes();
                bytes[pos..pos + 2].copy_from_slice(&synthetic);
                pointer(bytes, shapes_at + 8 * i, shape_at);
                bytes[shape_at + SHAPE_KEY..shape_at + SHAPE_KEY + 2].copy_from_slice(&synthetic);
                staged_entry = entries_at + MESH_ENTRY_SIZE * i;
                staged_local = local_at;
                pointer(bytes, staged_entry, record_at);
                bytes[record_at + MESH_FLAGS] = 0x10; // Per-vertex calls already declined.
                bytes[record_at + MESH_SELECTED] = 0;
                bytes[record_at + MESH_MULTI] = mesh.multi;
                pointer(bytes, record_at + MESH_LOCAL_BOXES as usize, local_at);
                bytes[record_at + MESH_BONE_COUNT..record_at + MESH_BONE_COUNT + 2]
                    .copy_from_slice(&(count as u16).to_le_bytes());
                if count == 0 {
                    continue;
                }
                input::copy(local, &mut bytes[local_at..bones_at])?;
                input::copy(mesh.list, &mut bytes[bones_at..next])?;
                if mesh.multi != 0 {
                    pointer(bytes, record_at + MESH_BONES, bones_at);
                } else {
                    bytes.copy_within(bones_at..next, record_at + MESH_SINGLE);
                }
                for &bone in bytes[bones_at..next].as_chunks::<2>().0 {
                    selected.select(bone);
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
        // SAFETY: the selected inputs and all pointers the kernel follows refer to the private allocation.
        if unsafe { kernel(&private, &mut result) } == 0 {
            return Err(match result.why {
                1 => Error::Range,
                2 => Error::Alias,
                3 => Error::ClassFunction,
                4 => Error::PerVertex,
                5 => Error::Float,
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
