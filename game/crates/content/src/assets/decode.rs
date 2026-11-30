//! A texture of the game's read into RGBA8 on the player's PC: its first level, for a skin that tints it or paints over
//! it ([`super::SkinTexture`]). The formats the game's colour textures have: ASTC ([`super::astc`]), BC1, BC3, BC7 and
//! RGBA8. The values are as stored: an sRGB texture's are sRGB.
//!
//! The renderer has a decoder of its own (gpu/vk/texture_decode.cpp), which the game's start cannot wait for: the window's
//! thread loads the renderer after it. BC1, BC3 and BC7 here are that one's, the tables the BPTC specification's.

use super::{astc, bntx};

/// Why a texture is not read.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum DecodeError {
    /// Not a BNTX of one plain 2D texture.
    #[error("it is not a plain 2D texture")]
    NotPlain,
    /// A format this does not read.
    #[error("its format, {format:#x}, is not one this reads (ASTC, BC1, BC3, BC7, RGBA8)")]
    Format {
        /// The format.
        format: u32,
    },
    /// A side over the limit.
    #[error("it is {width}x{height}: over {max} a side")]
    Side {
        /// Pixels across.
        width: u32,
        /// Pixels down.
        height: u32,
        /// The most.
        max: u32,
    },
    /// Its data is past its file's end.
    #[error("its data is past its file's end")]
    PastEnd,
}

impl DecodeError {
    /// A stable code for the kind of error, which never changes meaning.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            DecodeError::NotPlain => "decode.not_plain",
            DecodeError::Format { .. } => "decode.format",
            DecodeError::Side { .. } => "decode.side",
            DecodeError::PastEnd => "decode.past_end",
        }
    }
}

/// The first level of a BNTX's first texture: what the file says of it, and its pixels (RGBA8, rows top first), no side
/// over `max_side`.
pub fn texture(b: &[u8], max_side: u32) -> Result<(bntx::Info, Vec<u8>), DecodeError> {
    let i = bntx::info(b).filter(|i| i.depth <= 1 && i.layers <= 1).ok_or(DecodeError::NotPlain)?;
    if i.width == 0 || i.height == 0 || i.width > max_side || i.height > max_side {
        return Err(DecodeError::Side { width: i.width, height: i.height, max: max_side });
    }
    let channels = i.format >> 8;
    let known = matches!(channels, 0x0B | 0x1A | 0x1C | 0x20 | 0x2D..=0x3A) && matches!(i.format & 0xFF, 1 | 6);
    let block = bntx::format_block(i.format).filter(|_| known);
    let (bw, bh, bytes) = block.ok_or(DecodeError::Format { format: i.format })?;
    // (the level's own block height: the game's layout lowers it as the writer's does)
    let level = bntx::layout(i.format, i.width, i.height, 1, i.bh_log2).ok_or(DecodeError::NotPlain)?.levels[0];
    let end = i.data.checked_add(level.size).filter(|e| *e <= b.len() as u64).ok_or(DecodeError::PastEnd)?;
    let tiled = &b[i.data as usize..end as usize];
    let (cols, rows) = (i.width.div_ceil(bw), i.height.div_ceil(bh));
    let linear = bntx::unswizzle(tiled, cols, rows, bytes, level.bh);
    if channels == 0x0B {
        return Ok((i, linear));
    }
    let mut out = vec![0u8; i.width as usize * i.height as usize * 4];
    let mut px = vec![[0u8; 4]; (bw * bh) as usize];
    let srgb = i.format & 0xFF == 6;
    for (k, raw) in linear.chunks_exact(bytes as usize).enumerate() {
        match channels {
            0x1A => bc1(raw, false, &mut px),
            0x1C => {
                bc1(&raw[8..], true, &mut px);
                bc4_alpha(raw, &mut px);
            }
            0x20 => bc7(raw, &mut px),
            _ => {
                let mut block = [0u8; 16];
                block.copy_from_slice(raw);
                astc::block(&block, bw, bh, srgb, &mut px);
            }
        }
        let (x0, y0) = (k as u32 % cols * bw, k as u32 / cols * bh);
        for (n, p) in px.iter().enumerate() {
            let (x, y) = (x0 + n as u32 % bw, y0 + n as u32 / bw);
            if x < i.width && y < i.height {
                let at = (y as usize * i.width as usize + x as usize) * 4;
                out[at..at + 4].copy_from_slice(p);
            }
        }
    }
    Ok((i, out))
}

fn u16_at(b: &[u8], at: usize) -> u32 {
    u32::from(b[at]) | u32::from(b[at + 1]) << 8
}

/// A BC1 colour block; `opaque`: BC3's, always of four colours.
fn bc1(b: &[u8], opaque: bool, out: &mut [[u8; 4]]) {
    let (c0, c1) = (u16_at(b, 0), u16_at(b, 2));
    let wide = |c: u32| {
        let (r, g, bl) = ((c >> 11) & 31, (c >> 5) & 63, c & 31);
        [r << 3 | r >> 2, g << 2 | g >> 4, bl << 3 | bl >> 2]
    };
    let (p0, p1) = (wide(c0), wide(c1));
    let four = opaque || c0 > c1;
    let mix = |a: u32, b: u32| -> [u8; 4] {
        let c = |k: usize| ((a * p0[k] + b * p1[k] + (a + b) / 2) / (a + b)) as u8;
        [c(0), c(1), c(2), 255]
    };
    let palette =
        [mix(1, 0), mix(0, 1), if four { mix(2, 1) } else { mix(1, 1) }, if four { mix(1, 2) } else { [0; 4] }];
    let index = u16_at(b, 4) | u16_at(b, 6) << 16;
    for (k, o) in out.iter_mut().take(16).enumerate() {
        *o = palette[((index >> (2 * k)) & 3) as usize];
    }
}

/// A BC4 block's values, into the texels' alpha.
fn bc4_alpha(b: &[u8], out: &mut [[u8; 4]]) {
    let (a0, a1) = (u32::from(b[0]), u32::from(b[1]));
    let palette: [u8; 8] = core::array::from_fn(|k| {
        let k = k as u32;
        (match k {
            0 => a0,
            1 => a1,
            _ if a0 > a1 => (a0 * (8 - k) + a1 * (k - 1) + 3) / 7,
            6 => 0,
            7 => 255,
            _ => (a0 * (6 - k) + a1 * (k - 1) + 2) / 5,
        }) as u8
    });
    let index = (0..6).fold(0u64, |v, k| v | u64::from(b[2 + k]) << (8 * k));
    for (k, o) in out.iter_mut().take(16).enumerate() {
        o[3] = palette[((index >> (3 * k)) & 7) as usize];
    }
}

/// Which subset each texel is in: two subsets, a bit a texel.
#[rustfmt::skip]
const PART2: [u16; 64] = [
    0xcccc, 0x8888, 0xeeee, 0xecc8, 0xc880, 0xfeec, 0xfec8, 0xec80,
    0xc800, 0xffec, 0xfe80, 0xe800, 0xffe8, 0xff00, 0xfff0, 0xf000,
    0xf710, 0x008e, 0x7100, 0x08ce, 0x008c, 0x7310, 0x3100, 0x8cce,
    0x088c, 0x3110, 0x6666, 0x366c, 0x17e8, 0x0ff0, 0x718e, 0x399c,
    0xaaaa, 0xf0f0, 0x5a5a, 0x33cc, 0x3c3c, 0x55aa, 0x9696, 0xa55a,
    0x73ce, 0x13c8, 0x324c, 0x3bdc, 0x6996, 0xc33c, 0x9966, 0x0660,
    0x0272, 0x04e4, 0x4e40, 0x2720, 0xc936, 0x936c, 0x39c6, 0x639c,
    0x9336, 0x9cc6, 0x817e, 0xe718, 0xccf0, 0x0fcc, 0x7744, 0xee22,
];
/// Three subsets, two bits a texel.
#[rustfmt::skip]
const PART3: [u32; 64] = [
    0xaa68_5050, 0x6a5a_5040, 0x5a5a_4200, 0x5450_a0a8, 0xa5a5_0000, 0xa0a0_5050, 0x5555_a0a0, 0x5a5a_5050,
    0xaa55_0000, 0xaa55_5500, 0xaaaa_5500, 0x9090_9090, 0x9494_9494, 0xa4a4_a4a4, 0xa9a5_9450, 0x2a0a_4250,
    0xa594_5040, 0x0a42_5054, 0xa5a5_a500, 0x55a0_a0a0, 0xa8a8_5454, 0x6a6a_4040, 0xa4a4_5000, 0x1a1a_0500,
    0x0050_a4a4, 0xaaa5_9090, 0x1469_6914, 0x6969_1400, 0xa085_85a0, 0xaa82_1414, 0x50a4_a450, 0x6a5a_0200,
    0xa9a5_8000, 0x5090_a0a8, 0xa8a0_9050, 0x2424_2424, 0x00aa_5500, 0x2492_4924, 0x2449_9224, 0x50a5_0a50,
    0x500a_a550, 0xaaaa_4444, 0x6666_0000, 0xa5a0_a5a0, 0x50a0_50a0, 0x6928_6928, 0x44aa_aa44, 0x6666_6600,
    0xaa44_4444, 0x54a8_54a8, 0x9580_9580, 0x9696_9600, 0xa854_54a8, 0x8095_9580, 0xaa14_1414, 0x9696_0000,
    0xaaaa_1414, 0xa050_50a0, 0xa0a5_a5a0, 0x9600_0000, 0x4080_4080, 0xa9a8_a9a8, 0xaaaa_aa44, 0x2a4a_5254,
];
/// The second subset's anchor, of two.
#[rustfmt::skip]
const ANCHOR2: [u8; 64] = [
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6,
    6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
];
/// The second and the third subset's, of three.
#[rustfmt::skip]
const ANCHOR3: [[u8; 64]; 2] = [[
    3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3,
    3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15,
    8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15,
    3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3,
], [
    15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8,
    15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8,
    15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8,
    15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8,
]];
const WEIGHT2: [u32; 4] = [0, 21, 43, 64];
const WEIGHT3: [u32; 8] = [0, 9, 18, 27, 37, 46, 55, 64];
const WEIGHT4: [u32; 16] = [0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64];

/// A BC7 mode: its subsets, and the bits of each of its parts.
struct Mode {
    subsets: usize,
    partition: u32,
    rotation: u32,
    selection: u32,
    colour: u32,
    alpha: u32,
    /// A low bit each endpoint.
    each: bool,
    /// A low bit each subset.
    shared: bool,
    index: u32,
    index2: u32,
}

const fn mode(n: [u32; 10]) -> Mode {
    Mode {
        subsets: n[0] as usize,
        partition: n[1],
        rotation: n[2],
        selection: n[3],
        colour: n[4],
        alpha: n[5],
        each: n[6] == 1,
        shared: n[7] == 1,
        index: n[8],
        index2: n[9],
    }
}

const MODES: [Mode; 8] = [
    mode([3, 4, 0, 0, 4, 0, 1, 0, 3, 0]),
    mode([2, 6, 0, 0, 6, 0, 0, 1, 3, 0]),
    mode([3, 6, 0, 0, 5, 0, 0, 0, 2, 0]),
    mode([2, 6, 0, 0, 7, 0, 1, 0, 2, 0]),
    mode([1, 0, 2, 1, 5, 6, 0, 0, 2, 3]),
    mode([1, 0, 2, 0, 7, 8, 0, 0, 2, 2]),
    mode([1, 0, 0, 0, 7, 7, 1, 0, 4, 0]),
    mode([2, 6, 0, 0, 5, 5, 1, 0, 2, 0]),
];

fn weight(bits: u32, k: u32) -> u32 {
    match bits {
        2 => WEIGHT2[(k & 3) as usize],
        3 => WEIGHT3[(k & 7) as usize],
        _ => WEIGHT4[(k & 15) as usize],
    }
}

/// A BC7 block; one of no mode is transparent black.
fn bc7(raw: &[u8], out: &mut [[u8; 4]]) {
    let mut block = [0u8; 16];
    block.copy_from_slice(&raw[..16]);
    let v = u128::from_le_bytes(block);
    let kind = v.trailing_zeros();
    let Some(m) = MODES.get(kind as usize) else {
        out.fill([0; 4]);
        return;
    };
    let mut at = kind + 1;
    let mut take = |n: u32| {
        let r = if n == 0 { 0 } else { ((v >> at) & ((1u128 << n) - 1)) as u32 };
        at += n;
        r
    };
    let (partition, rotation, selection) =
        (take(m.partition) as usize, take(m.rotation) as usize, take(m.selection) == 1);
    let ends = 2 * m.subsets;
    let mut e = [[0u32; 4]; 6];
    for c in 0..3 {
        for end in &mut e[..ends] {
            end[c] = take(m.colour);
        }
    }
    if m.alpha > 0 {
        for end in &mut e[..ends] {
            end[3] = take(m.alpha);
        }
    }
    let (mut colour, mut alpha) = (m.colour, m.alpha);
    if m.each || m.shared {
        let mut low = [0u32; 6];
        for l in &mut low[..if m.each { ends } else { m.subsets }] {
            *l = take(1);
        }
        for (k, end) in e[..ends].iter_mut().enumerate() {
            let p = low[if m.each { k } else { k / 2 }];
            for c in end.iter_mut() {
                *c = *c << 1 | p;
            }
        }
        colour += 1;
        alpha += u32::from(alpha > 0);
    }
    let wide = |x: u32, n: u32| (x << (8 - n) | x >> (2 * n - 8)) & 255;
    for end in &mut e[..ends] {
        for c in &mut end[..3] {
            *c = wide(*c, colour);
        }
        end[3] = if alpha > 0 { wide(end[3], alpha) } else { 255 };
    }
    let subset = |k: usize| match m.subsets {
        2 => usize::from((PART2[partition] >> k) & 1),
        3 => ((PART3[partition] >> (2 * k)) & 3) as usize,
        _ => 0,
    };
    let anchor = |k: usize| {
        k == 0
            || (m.subsets == 2 && k == usize::from(ANCHOR2[partition]))
            || (m.subsets == 3 && ANCHOR3.iter().any(|a| k == usize::from(a[partition])))
    };
    let first: [u32; 16] = core::array::from_fn(|k| take(m.index - u32::from(anchor(k))));
    let second: [u32; 16] =
        if m.index2 > 0 { core::array::from_fn(|k| take(m.index2 - u32::from(k == 0))) } else { first };
    for (k, o) in out.iter_mut().take(16).enumerate() {
        let (e0, e1) = (e[2 * subset(k)], e[2 * subset(k) + 1]);
        let one = weight(m.index, first[k]);
        let two = if m.index2 > 0 { weight(m.index2, second[k]) } else { one };
        let (wc, wa) = if selection { (two, one) } else { (one, two) };
        *o = core::array::from_fn(|c| {
            let w = if c == 3 { wa } else { wc };
            (((64 - w) * e0[c] + w * e1[c] + 32) >> 6) as u8
        });
        if rotation > 0 {
            o.swap(3, rotation - 1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::assets::bc7 as encoder;

    #[test]
    fn a_texture_written_reads_back() {
        let px: Vec<u8> = (0..24 * 20 * 4).map(|i| (i * 7 % 251) as u8).collect();
        let file = bntx::from_rgba("T", bntx::format::RGBA8_SRGB, [2, 3, 4, 5], &px, 24, 20).unwrap();
        let (i, back) = texture(&file, 64).unwrap();
        assert_eq!((i.width, i.height), (24, 20));
        assert_eq!(back, px);
        assert_eq!(texture(&file, 16).unwrap_err().code(), "decode.side");
        assert_eq!(texture(b"nope", 16).unwrap_err().code(), "decode.not_plain");
    }

    #[test]
    fn bc7_reads_what_the_encoder_wrote() {
        let at = |k: u32| [(k % 32 * 8) as u8, (k / 32 * 8) as u8, 90, if k % 64 < 32 { 255 } else { 200 }];
        let smooth: Vec<u8> = (0..32 * 32).flat_map(at).collect();
        let file = bntx::from_rgba("T", bntx::format::BC7_UNORM, [2, 3, 4, 5], &smooth, 32, 32).unwrap();
        let (_, back) = texture(&file, 64).unwrap();
        let worst = smooth.iter().zip(&back).map(|(a, b)| a.abs_diff(*b)).max().unwrap();
        assert!(worst <= 24, "{worst}");
        let one: [u8; 64] = core::array::from_fn(|k| [200, 100, 50, 255][k % 4]);
        let mut px = [[0u8; 4]; 16];
        bc7(&encoder::block(&one, false), &mut px);
        // (an opaque block in mode 6 keeps 7 bits of alpha and a low bit the colour chose: 254 or 255, as the GPU reads it)
        assert!(px.iter().all(|p| p[0].abs_diff(200) < 3 && p[1].abs_diff(100) < 3 && p[3] >= 254), "{px:?}");
    }

    #[test]
    fn bc1_and_bc3_by_hand() {
        // red and blue, four colours, the first row one of each
        let block = [0x00, 0xF8, 0x1F, 0x00, 0b1110_0100, 0, 0, 0];
        let mut px = [[0u8; 4]; 16];
        bc1(&block, false, &mut px);
        let row = [[255, 0, 0, 255], [0, 0, 255, 255], [170, 0, 85, 255], [85, 0, 170, 255], [255, 0, 0, 255]];
        assert_eq!(px[..5], row);
        // the other way about: three colours and none
        let block = [0x1F, 0x00, 0x00, 0xF8, 0b1110_0100, 0, 0, 0];
        bc1(&block, false, &mut px);
        assert_eq!(px[2..4], [[128, 0, 128, 255], [0, 0, 0, 0]]);
        bc4_alpha(&[255, 0, 0b0001_0000, 0, 0, 0, 0, 0], &mut px);
        assert_eq!((px[0][3], px[1][3]), (255, 219), "the second's index is 2: six sevenths");
    }
}
