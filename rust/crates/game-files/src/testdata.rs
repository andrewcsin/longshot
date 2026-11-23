//! The tests' fixtures: synthetic text (words, a run of zeros, noise), and frames the zstd command made of it.

pub(crate) fn text() -> &'static [u8] {
    include_bytes!("../testdata/text.raw")
}

/// `zstd -1` and `zstd --ultra -22 --no-check`.
pub(crate) const FRAMES: [&[u8]; 2] =
    [include_bytes!("../testdata/text.1.zst"), include_bytes!("../testdata/text.22.zst")];
