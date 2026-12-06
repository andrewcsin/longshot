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

pub struct ResultBox {
    pub result: ffi::BoxResult,
    pub populated: bool,
    pub transformed: bool,
}
pub fn compute(call: &ffi::BoxCall) -> Result<ResultBox, Error> {
    let inputs = Inputs::new(call.out, BOX_SIZE as u64, call.stack, BOX_FRAME as u64)?;
    let model = call.model;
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
            let class = inputs.pointer(model, 0)?;
            inputs.at(class, CLASS_SHAPE as usize, (CLASS_MESH_BOX - CLASS_SHAPE) as usize + 8)?;
            for (offset, target) in [(CLASS_SHAPE, SHAPE_FN), (CLASS_MESH_BOX, MESH_BOX_FN)] {
                if inputs.pointer(class, offset as usize)? != target {
                    return Err(Error::ClassFunction);
                }
                bytes[CLASS + offset as usize..CLASS + offset as usize + 8].copy_from_slice(&target.to_le_bytes());
            }
            let indices = inputs.pointer(model, MODEL_INDICES)?;
            let shapes = inputs.pointer(model, MODEL_SHAPES)?;
            let adjacent = inputs.read::<16>(model, MODEL_HOLDER as usize)?;
            let [holder_bits, entry_bits] = *adjacent.as_chunks::<8>().0 else { unreachable!() };
            holder = u64::from_le_bytes(holder_bits);
            let entries = u64::from_le_bytes(entry_bits);
            let shift = inputs.read::<2>(model, MODEL_SHIFT_FLAG)?;
            bytes[MODEL_SHIFT_FLAG..MODEL_SHIFT_FLAG + 2].copy_from_slice(&shift);
            if u16::from_le_bytes(shift) & 0x100 != 0 {
                bytes[MODEL_SHIFT..MODEL_SHIFT + 12].copy_from_slice(&inputs.read::<12>(model, MODEL_SHIFT)?);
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
            for i in 0..n {
                let pos = indices_at + 2 * i;
                let shape = inputs.pointer(shapes, 8 * index(bytes, pos))?;
                key = u16::from_le_bytes(inputs.read(shape, SHAPE_KEY)?);
                entry = inputs.at(entries, usize::from(key) * MESH_ENTRY_SIZE, 8)?;
                let record = inputs.pointer(entry, 0)?;
                inputs.at(record, 0, MESH_RECORD_BYTES)?;
                let flag = if call.flags & 1 != 0 {
                    let flag = inputs.read::<1>(record, MESH_FLAGS)?[0];
                    if flag & 0x10 == 0 {
                        return Err(Error::PerVertex);
                    }
                    flag
                } else {
                    0
                };
                if i == 0 {
                    inputs.at(holder, 0, HOLDER_BYTES)?;
                }
                let [multi, selected_box] = inputs.read::<2>(record, MESH_MULTI)?;
                let selector = if selected_box != 0 {
                    let object = inputs.pointer(record, MESH_SELECTOR)?;
                    usize::from(u16::from_le_bytes(inputs.read(object, SELECTOR_INDEX)?))
                } else {
                    0
                };
                let boxes = inputs.pointer(record, MESH_LOCAL_BOXES as usize)?;
                local = inputs.at(boxes, selector * BOX_SIZE, BOX_SIZE)?;
                let count =
                    if multi == 0 { 1 } else { u16::from_le_bytes(inputs.read(record, MESH_BONE_COUNT)?) as usize };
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
                bytes[record_at + MESH_FLAGS] = flag;
                bytes[record_at + MESH_SELECTED] = 0;
                bytes[record_at + MESH_MULTI] = multi;
                pointer(bytes, record_at + MESH_LOCAL_BOXES as usize, local_at);
                bytes[record_at + MESH_BONE_COUNT..record_at + MESH_BONE_COUNT + 2]
                    .copy_from_slice(&(count as u16).to_le_bytes());
                if count == 0 {
                    continue;
                }
                input::copy(local, &mut bytes[local_at..bones_at])?;
                if multi != 0 {
                    let list = inputs.pointer(record, MESH_BONES)?;
                    input::copy(inputs.at(list, 0, 2 * count)?, &mut bytes[bones_at..next])?;
                    pointer(bytes, record_at + MESH_BONES, bones_at);
                } else {
                    let bone = inputs.read::<2>(record, MESH_SINGLE)?;
                    bytes[record_at + MESH_SINGLE..record_at + MESH_SINGLE + 2].copy_from_slice(&bone);
                    bytes[bones_at..next].copy_from_slice(&bone);
                }
                for &bone in bytes[bones_at..next].as_chunks::<2>().0 {
                    selected.select(bone);
                }
            }
            if selected.any() {
                let base = inputs.pointer(holder, PALETTE)?;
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
            ..*call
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
