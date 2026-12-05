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
                let distance = if last >= first { last - first } else { cap - first + last };
                n = n.max(16 * distance as u64 + 4);
                v.push((plus(e, FIRST)?, 4));
            }
            if n != 0 {
                v.push((addr(e, LIST)?, n))
            }
            v
        }
        Site::Rows1 | Site::Rows2 => vec![(plus(e, ROWS)?, 64), (plus(e, MATRIX_COPY)?, 64)],
        Site::CreateIndex => {
            if word(r.x[21], ITEMS)? == 0 || word(r.x[21], STRIDE)? == 0 {
                vec![]
            } else {
                let n = u64::from(r.w(27));
                vec![(r.x[22], n * RECORD_BYTES), (addr(e, 0)?, 2 * n)]
            }
        }
        Site::CreateEntries => {
            let owner = r.x[19];
            let mut v =
                vec![(plus(owner, ENTRY_READY)?, 2), (plus(owner, ENTRY_BUSY)?, 1), (plus(owner, ENTRY_KEPT)?, 4)];
            let cap = u64::from(word(owner, ENTRY_CAPACITY)?);
            if cap != 0 {
                v.push((addr(owner, ENTRY_TABLE)?, cap * RECORD_BYTES))
            }
            v
        }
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
            v.push((dest(1)?, addr(e, ARRAY_BYTES)?));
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
