use crate::{Site, layout::*, memory::*};
use native_hook::Regs;

/// All prospective destinations, derived from the state at the head. A missed write by
/// the candidate leaves the original bytes in its copy, to be caught at the continuation.
pub fn regions(site: Site, r: &Regs) -> Outcome<Regions> {
    let e = r.x[20];
    Ok(match site {
        Site::Gravity => vec![(plus(r.x[0], FORCE)?, 16)],
        Site::Clocks => {
            let mut v = vec![(plus(e, MASK)?, 8), (plus(e, PRIMARY)?, 4)];
            if word(e, MODE)? == 2 {
                v.push((plus(e, SECONDARY)?, 4))
            }
            v
        }
        Site::LiveList => {
            let mut v = vec![(plus(e, COUNT)?, 4)];
            let first = word(e, FIRST)? as i32;
            let clear = word(e, CLEAR_COUNT)? as i32;
            if clear < 0 {
                return Err("ring");
            }
            let mut n = 16 * clear as u64;
            if r.w(23) & 1 != 0 && first >= 0 {
                let last = word(e, LAST)? as i32;
                let cap = word(e, CAPACITY)? as i32;
                if first >= cap || last < 0 || last >= cap {
                    return Err("ring");
                }
                let table = addr(e, TIME_TABLE)?;
                let bytes = cap as u64 * 8;
                if bytes > 64 * 1024 * 1024 {
                    return Err("check span");
                }
                let mut times = vec![0u8; bytes as usize];
                if !host_sys::mem::copy_out(table, &mut times) {
                    return Err("check range");
                }
                let clock = word(e, PARTICLE_TIME)?;
                // SAFETY: both indices were checked above. The copy holds the whole table.
                let count = unsafe { crate::ffi::vfx_live_count(times.as_ptr(), cap, first, last, clock, r.fz()) };
                if count != 0 {
                    n = n.max(16 * (count as u64 - 1) + 4);
                }
                v.push((plus(e, FIRST)?, 4));
            }
            if n != 0 {
                v.push((addr(e, LIST)?, n))
            }
            v
        }
        Site::Rows1 | Site::Rows2 => vec![(plus(e, ROWS)?, 64), (plus(e, MATRIX_COPY)?, 64)],
        Site::CreateIndex => {
            let n = unique_items(r.x[21])?;
            if n == 0 { vec![] } else { vec![(r.x[22], n * RECORD_BYTES), (addr(e, 0)?, 2 * n)] }
        }
        Site::CreateEntries => {
            let owner = r.x[19];
            let mut v = vec![(plus(owner, ENTRY_READY)?, 2), (plus(owner, ENTRY_BUSY)?, 1)];
            let fresh = unique_items(e)?;
            if fresh != 0 {
                let total = u64::from(word(owner, ENTRY_KEPT)?) + fresh;
                if total > u64::from(word(owner, ENTRY_CAPACITY)?) {
                    return Err("shape");
                }
                v.push((plus(owner, ENTRY_KEPT)?, 4));
                v.push((addr(owner, ENTRY_TABLE)?, total * RECORD_BYTES));
            }
            v
        }
        Site::Velocity => velocity(r)?,
        Site::Pemit => buffers(r)?,
        Site::Count => {
            let m = r.x[8];
            let mut v = vec![(plus(m, CREDIT)?, 4)];
            if byte(m, STARTED)? & 1 == 0 {
                v.push((plus(m, STARTED)?, 1))
            }
            v
        }
        Site::Packet => {
            let p = plus(r.x[31], PACKET)?;
            vec![(p, 44), (plus(p, BASIS)?, 128)]
        }
        Site::Reschedule => vec![(plus(r.x[22], INTERVAL)?, 12)],
        Site::Advance => vec![(plus(r.x[8], TIME)?, 4)],
    })
}
fn unique_items(list: u64) -> Outcome<u64> {
    let count = word(list, ITEMS)? as i32;
    let stride = word(list, STRIDE)?;
    if count == 0 || stride == 0 {
        return Ok(0);
    }
    if !(1..=512).contains(&count) || stride != 8 {
        return Err("shape");
    }
    let slots = addr(list, 0)?;
    let mut keys = std::collections::BTreeSet::new();
    for i in 0..count as u64 {
        let key = addr(addr(slots, 8 * i)?, 0)?;
        if key != 0 {
            keys.insert(key);
        }
    }
    Ok(keys.len() as u64)
}
fn buffers(r: &Regs) -> Outcome<Regions> {
    let mut v = Vec::new();
    let e = r.x[20];
    let slot = i64::from(r.w(22) as i32) as u64;
    let dest =
        |i: usize| -> Outcome<u64> { Ok(addr(e, BUFFER[i])?.wrapping_add(addr(e, SLOT_BYTES[i])?.wrapping_mul(slot))) };
    if byte(e, FLAG[0])? == 1 {
        let a = addr(e, WORD_AT)?;
        if a != 0 {
            v.push((a, 4))
        }
        let first = word(e, DIRTY_START)?;
        let end = word(e, DIRTY_END)?;
        if end > first {
            v.push((dest(0)?.wrapping_add(u64::from(first)), u64::from(end - first)))
        }
    }
    if word(e, MODE)? == 1 && byte(e, FLAG[1])? == 1 {
        let n = word(r.x[21], MARK_COUNT)? as i32;
        if slot > 2 || n > 3 {
            return Err("slot");
        }
        v.push((plus(e, MARKS)?, 24));
        if word(e, COPY_MODE)? as i32 <= 1 {
            let n = addr(e, ARRAY_BYTES)?;
            if n != 0 {
                v.push((dest(1)?, n));
            }
        } else {
            let mut low = word(e, MARKS + 4 * slot)? as i32;
            let mut high = word(e, HIGH_MARKS + 4 * slot)? as i32;
            if (slot as i32) < n {
                low = low.min(word(e, NEW_LOW)? as i32);
                high = high.max(word(e, NEW_HIGH)? as i32)
            }
            if high >= low {
                let size = addr(e, ELEMENT_BYTES)?;
                let off = size.wrapping_mul(i64::from(low) as u64);
                let count = u64::from(high.wrapping_sub(low).wrapping_add(1) as u32);
                v.push((dest(1)?.wrapping_add(off), size.wrapping_mul(count)));
            }
        }
    }
    if byte(e, FLAG[2])? == 1 {
        let k = word(e, COUNT)? as i32;
        if k > 0 {
            v.push((dest(2)?, 16 * k as u64))
        }
    }
    if byte(e, FLAG[3])? == 1 {
        v.push((dest(3)?, DRAW_BYTES as u64))
    }
    Ok(v)
}
fn velocity(r: &Regs) -> Outcome<Regions> {
    let (module, context) = (r.x[0], r.x[1]);
    let generator = addr(r.x[2], VELOCITY_GENERATOR)?;
    let mut regions = vec![(plus(generator, VELOCITY_STATE)?, 16)];
    let ty = word(module, VELOCITY_TYPE)?;
    if (3..=5).contains(&ty) {
        regions.push((plus(addr(context, VELOCITY_RECORD)?, VELOCITY_DIRECT[(ty - 3) as usize])?, 12));
    } else {
        let descriptor = addr(context, VELOCITY_STREAM)?;
        let index = i64::from(word(context, 0)? as i32) as u64;
        let dest = addr(descriptor, 0)?
            .wrapping_add(index.wrapping_mul(addr(descriptor, VELOCITY_STRIDE)?))
            .wrapping_add(addr(module, VELOCITY_DISPLACEMENT)?);
        regions.extend([(dest, 12), (plus(descriptor, VELOCITY_BOUNDS)?, 8)]);
    }
    Ok(regions)
}
