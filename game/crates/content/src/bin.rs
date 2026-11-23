//! Little-endian reads and writes over byte slices, checked: what every file format of this crate is read with.
//!
//! A read past the end gives `None` rather than panicking, so a reader of untrusted bytes turns it into its own error.
//! The writes expect the caller to have sized the buffer already (they write into a file being laid out), and panic
//! when it has not: that is a bug of the writer, never something a file can cause.

/// The byte at `at`.
pub(crate) fn u8_at(b: &[u8], at: usize) -> Option<u8> {
    b.get(at).copied()
}

/// The `N` bytes at `at`.
pub(crate) fn array_at<const N: usize>(b: &[u8], at: usize) -> Option<[u8; N]> {
    b.get(at..at.checked_add(N)?)?.try_into().ok()
}

/// The little-endian u16 at `at`.
pub(crate) fn u16_at(b: &[u8], at: usize) -> Option<u16> {
    array_at(b, at).map(u16::from_le_bytes)
}

/// The little-endian u32 at `at`.
pub(crate) fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    array_at(b, at).map(u32::from_le_bytes)
}

/// The little-endian u64 at `at`.
pub(crate) fn u64_at(b: &[u8], at: usize) -> Option<u64> {
    array_at(b, at).map(u64::from_le_bytes)
}

/// The `len` bytes at `at`.
pub(crate) fn slice_at(b: &[u8], at: usize, len: usize) -> Option<&[u8]> {
    b.get(at..at.checked_add(len)?)
}

/// The NUL-terminated string starting at `at` (without its NUL), `None` when it has no NUL before the end.
pub(crate) fn cstr_at(b: &[u8], at: usize) -> Option<&[u8]> {
    let rest = b.get(at..)?;
    let end = rest.iter().position(|&c| c == 0)?;
    Some(&rest[..end])
}

/// Writes a little-endian u16 at `at`.
pub(crate) fn put_u16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

/// Writes a little-endian u32 at `at`.
pub(crate) fn put_u32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

/// Writes a little-endian u64 at `at`.
pub(crate) fn put_u64(b: &mut [u8], at: usize, v: u64) {
    b[at..at + 8].copy_from_slice(&v.to_le_bytes());
}

/// `n` rounded up to a multiple of `align` (a power of two).
pub(crate) const fn align_up(n: usize, align: usize) -> usize {
    (n + align - 1) & !(align - 1)
}

/// The length of the UTF-8 sequence at the start of `b` with its code point, `None` when it is not one: no overlong
/// form, no surrogate, nothing past U+10FFFF. The rule every text of this crate is checked by (the C's `utf8_at`).
pub(crate) fn utf8_at(b: &[u8]) -> Option<(usize, u32)> {
    let c = *b.first()?;
    if c < 0x80 {
        return Some((1, u32::from(c)));
    }
    let (k, mut cp, min) = match c {
        _ if c & 0xE0 == 0xC0 => (2, u32::from(c & 0x1F), 0x80),
        _ if c & 0xF0 == 0xE0 => (3, u32::from(c & 0x0F), 0x800),
        _ if c & 0xF8 == 0xF0 => (4, u32::from(c & 0x07), 0x1_0000),
        _ => return None,
    };
    let rest = b.get(1..k)?;
    for &x in rest {
        if x & 0xC0 != 0x80 {
            return None;
        }
        cp = cp << 6 | u32::from(x & 0x3F);
    }
    if cp < min || cp > 0x10_FFFF || (0xD800..=0xDFFF).contains(&cp) {
        return None;
    }
    Some((k, cp))
}

/// `b` as text, each byte that does not start a UTF-8 sequence made U+FFFD (one for each such byte, as the C did).
pub(crate) fn lossy(b: &[u8]) -> String {
    let mut out = String::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        if let Some((k, cp)) = utf8_at(&b[i..]) {
            out.push(char::from_u32(cp).unwrap_or('\u{FFFD}'));
            i += k;
        } else {
            out.push('\u{FFFD}');
            i += 1;
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_are_checked() {
        let b = [1u8, 2, 3, 4, 5];
        assert_eq!(u16_at(&b, 0), Some(0x0201));
        assert_eq!(u32_at(&b, 1), Some(0x0504_0302));
        assert_eq!(u32_at(&b, 2), None);
        assert_eq!(u64_at(&b, 0), None);
        assert_eq!(slice_at(&b, 4, 1), Some(&b[4..]));
        assert_eq!(slice_at(&b, 4, 2), None);
        assert_eq!(slice_at(&b, usize::MAX, 2), None, "an offset that wraps");
        assert_eq!(cstr_at(b"ab\0c", 0), Some(&b"ab"[..]));
        assert_eq!(cstr_at(b"ab", 0), None);
    }

    #[test]
    fn utf8_refuses_what_is_not() {
        assert_eq!(utf8_at("é".as_bytes()), Some((2, 0xE9)));
        assert_eq!(utf8_at(&[0xC0, 0x80]), None, "overlong");
        assert_eq!(utf8_at(&[0xED, 0xA0, 0x80]), None, "a surrogate");
        assert_eq!(utf8_at(&[0xF4, 0x90, 0x80, 0x80]), None, "past U+10FFFF");
        assert_eq!(utf8_at(&[0xE2, 0x82]), None, "cut short");
        assert_eq!(lossy(b"a\xFFb"), "a\u{FFFD}b");
    }
}
