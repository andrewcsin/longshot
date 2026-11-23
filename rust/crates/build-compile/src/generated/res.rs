//! The Windows game's resources, as `.res` files its link takes (`nx2/win_manifest.py`, `nx2/make_icon.py`): the
//! manifest, Longshot's icon, and the game's name when the builder read it.

use build_core::{Error, Result};

/// The game's manifest: UTF-8 as the process's code page, and the segment heap.
///
/// host/ and gpu/vk keep paths as UTF-8 and call Windows' A functions: without it a folder name the system code page
/// cannot spell came back as "?", and the game found nothing. The segment heap: the shader preparation's workers
/// allocate in the driver from all threads at once, and on the NT heap they queued on its one lock
/// (gpu/vk/prepare_workers.h has the measurements).
pub const MANIFEST: &str = r#"<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity type="win32" name="Longshot.Game" version="1.0.0.0"/>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
      <heapType xmlns="http://schemas.microsoft.com/SMI/2020/WindowsSettings">SegmentHeap</heapType>
    </windowsSettings>
  </application>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security>
  </trustInfo>
</assembly>
"#;

/// One resource of a `.res` file: sizes, numeric type and name, flags, language (US English), the data 4-aligned.
pub fn entry(kind: u16, name: u16, data: &[u8], flags: u16, language: u16) -> Vec<u8> {
    let mut out = Vec::with_capacity(32 + data.len() + 3);
    out.extend((data.len() as u32).to_le_bytes());
    out.extend(32u32.to_le_bytes());
    for v in [0xFFFF, kind, 0xFFFF, name] {
        out.extend(v.to_le_bytes());
    }
    out.extend(0u32.to_le_bytes());
    out.extend(flags.to_le_bytes());
    out.extend(language.to_le_bytes());
    out.extend(0u32.to_le_bytes());
    out.extend(0u32.to_le_bytes());
    out.extend(data);
    out.resize(out.len() + (data.len().wrapping_neg() & 3), 0);
    out
}

/// The manifest's `.res`: the empty entry a `.res` starts with, then RT_MANIFEST 1 (what an exe's loader reads).
pub fn manifest_res() -> Vec<u8> {
    [entry(0, 0, b"", 0, 0), entry(24, 1, MANIFEST.as_bytes(), 0x1030, 0x0409)].concat()
}

/// The images of an `.ico` whose images are PNGs (`builder/setup/longshot.ico`), as (size, PNG bytes).
pub fn ico_images(data: &[u8]) -> Result<Vec<(u32, Vec<u8>)>> {
    let bad = |d: &str| Error::format("icon", d.to_string());
    let u16_at = |i: usize| data.get(i..i + 2).map(|b| u16::from_le_bytes([b[0], b[1]]));
    let u32_at = |i: usize| data.get(i..i + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    let (Some(0), Some(1), Some(n)) = (u16_at(0), u16_at(2), u16_at(4)) else { return Err(bad("not an icon file")) };
    if n == 0 {
        return Err(bad("not an icon file"));
    }
    (0..n as usize)
        .map(|i| {
            let e = 6 + 16 * i;
            let w = *data.get(e).ok_or_else(|| bad("cut short"))? as u32;
            let (size, at) =
                (u32_at(e + 8).ok_or_else(|| bad("cut short"))?, u32_at(e + 12).ok_or_else(|| bad("cut short"))?);
            let png = data.get(at as usize..(at + size) as usize).ok_or_else(|| bad("cut short"))?;
            let w = if w == 0 { 256 } else { w };
            if !png.starts_with(b"\x89PNG\r\n\x1a\n") {
                return Err(bad(&format!("an icon image that is not a PNG ({w} pixels)")));
            }
            Ok((w, png.to_vec()))
        })
        .collect()
}

/// A `.res` of an icon (group 1, which the window class loads: host/display.c).
pub fn icon_res(images: &[(u32, Vec<u8>)]) -> Vec<u8> {
    let mut res = entry(0, 0, b"", 0, 0x0409);
    let mut group = Vec::new();
    for v in [0u16, 1, images.len() as u16] {
        group.extend(v.to_le_bytes());
    }
    for (i, (s, data)) in images.iter().enumerate() {
        let b = (*s & 255) as u8;
        group.extend([b, b, 0, 0]);
        group.extend(1u16.to_le_bytes());
        group.extend(32u16.to_le_bytes());
        group.extend((data.len() as u32).to_le_bytes());
        group.extend((i as u16 + 1).to_le_bytes());
        res.extend(entry(3, i as u16 + 1, data, 0x1010, 0x0409)); // (RT_ICON)
    }
    res.extend(entry(14, 1, &group, 0x1030, 0x0409)); // (RT_GROUP_ICON)
    res
}

/// A `.res` without its icon records (RT_ICON, RT_GROUP_ICON), the others byte for byte: the game's name, kept
/// beside Longshot's icon.
pub fn without_icons(data: &[u8]) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < data.len() {
        let rec = data.get(at..at + 12).ok_or_else(|| Error::format("resource", "a header cut short"))?;
        let size = u32::from_le_bytes([rec[0], rec[1], rec[2], rec[3]]) as usize;
        let header = u32::from_le_bytes([rec[4], rec[5], rec[6], rec[7]]) as usize;
        let marker = u16::from_le_bytes([rec[8], rec[9]]);
        let kind = u16::from_le_bytes([rec[10], rec[11]]);
        let end = at + header + size + (size.wrapping_neg() & 3);
        if header < 12 || header & 3 != 0 || end > data.len() {
            return Err(Error::format("resource", "a size that is not one"));
        }
        if marker != 0xFFFF || !matches!(kind, 3 | 14) {
            out.extend_from_slice(&data[at..end]);
        }
        at = end;
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_icon_s_records_come_out_and_the_rest_stay() {
        let png = b"\x89PNG\r\n\x1a\nxyz".to_vec();
        let icon = icon_res(&[(16, png.clone()), (256, png)]);
        let empty = entry(0, 0, b"", 0, 0x0409);
        assert_eq!(without_icons(&icon).unwrap(), empty);
        let named = [icon.clone(), entry(16, 1, b"ver", 0x0030, 0x0409)].concat();
        assert_eq!(without_icons(&named).unwrap(), [empty, entry(16, 1, b"ver", 0x0030, 0x0409)].concat());
        assert_eq!(manifest_res().len() % 4, 0);
    }
}
