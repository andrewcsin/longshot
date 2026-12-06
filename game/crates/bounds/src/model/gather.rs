//! Read the known inputs at one level of a guest pointer table. Adjacent requests share a
//! copy, including strided fields when every intervening page contains a requested byte.
use crate::{Error, input, palette::grow};

#[derive(Clone, Copy)]
struct Request {
    address: u64,
    size: usize,
    item: usize,
}
#[derive(Default)]
pub struct Gather {
    requests: Vec<Request>,
    buffer: Vec<u8>,
}
impl Gather {
    pub fn push(&mut self, item: usize, address: u64, size: usize) {
        if size != 0 {
            self.requests.push(Request { item, address, size });
        }
    }
    /// Consume the table fields already in this call's page snapshot and batch the rest.
    pub fn read_cached(
        &mut self,
        page: super::tables::View<'_>,
        mut consume: impl FnMut(usize, u64, Option<&[u8]>) -> Result<(), Error>,
    ) -> Result<(), Error> {
        if page.present() {
            let mut remaining = 0;
            for i in 0..self.requests.len() {
                let r = self.requests[i];
                if let Some(data) = page.bytes(r.address, r.size) {
                    consume(r.item, r.address, Some(data))?;
                } else {
                    self.requests[remaining] = r;
                    remaining += 1;
                }
            }
            self.requests.truncate(remaining);
        }
        self.read(consume)
    }
    /// A failed bulk read can be padding or a hole in the stand-in host. Each consumer
    /// then reads precisely its selected fields. Never expose bytes of a failed copy.
    pub fn read(
        &mut self,
        mut consume: impl FnMut(usize, u64, Option<&[u8]>) -> Result<(), Error>,
    ) -> Result<(), Error> {
        // One or two neighbouring pages contain no unrequested intervening page.
        // This common case needs neither a sort nor a second span lookup per field.
        let Some(first) = self.requests.first() else {
            return Ok(());
        };
        let (start, end) =
            self.requests.iter().fold((first.address, first.address + first.size as u64), |(lo, hi), r| {
                (lo.min(r.address), hi.max(r.address + r.size as u64))
            });
        if end - start <= 4096 {
            read_group(&mut self.buffer, &self.requests, start, end, &mut consume)?;
            self.requests.clear();
            return Ok(());
        }
        self.requests.sort_unstable_by_key(|r| r.address);
        let mut pending = self.requests.as_slice();
        while let Some(first) = pending.first() {
            let start = first.address;
            let mut end = start + first.size as u64;
            let mut count = 1;
            for r in &pending[1..] {
                let next_end = end.max(r.address + r.size as u64);
                // Contiguous bytes can be copied at any size. For gaps, avoid large
                // speculative copies, and never introduce a page solely for padding.
                if r.address > end && (r.address / 4096 > (end - 1) / 4096 + 1 || next_end - start > 4096) {
                    break;
                }
                end = next_end;
                count += 1;
            }
            read_group(&mut self.buffer, &pending[..count], start, end, &mut consume)?;
            pending = &pending[count..];
        }
        self.requests.clear();
        Ok(())
    }
    pub fn clear(&mut self) {
        self.requests.clear();
    }
}

#[inline]
fn read_group(
    buffer: &mut Vec<u8>,
    requests: &[Request],
    start: u64,
    end: u64,
    consume: &mut impl FnMut(usize, u64, Option<&[u8]>) -> Result<(), Error>,
) -> Result<(), Error> {
    let size = usize::try_from(end - start).map_err(|_| Error::Range)?;
    grow(buffer, size)?;
    let available = input::copy(start, &mut buffer[..size]).is_ok();
    for r in requests {
        let i = (r.address - start) as usize;
        consume(r.item, r.address, available.then(|| &buffer[i..i + r.size]))?;
    }
    Ok(())
}
#[inline]
pub fn field<const N: usize>(snapshot: Option<&[u8]>, at: u64, offset: usize) -> Result<[u8; N], Error> {
    if let Some(bytes) = snapshot { Ok(bytes[offset..offset + N].try_into().unwrap()) } else { input::read(at, offset) }
}
