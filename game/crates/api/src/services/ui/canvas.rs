//! A Canvas's draw list: the `["draw", id, commands]` op (spec 11.2; `ui.c`'s `draw_one`), each command checked and
//! capped, the list made once and never changed (a snapshot holds it as it is).

use std::sync::Arc;

use crate::json::{Kind as J, Node, printf_g};

use super::images::ImageSet;
use super::props::{draw_color, fit_of};
use super::snapshot::{DrawCmd, DrawList, draw};

/// Commands of one canvas, at most.
pub const CANVAS_CMDS: usize = 10_000;
/// Commands of a mod's live canvases together, at most.
pub const DRAW_CMDS: usize = 20_000;
/// Points of one path, at most.
pub const PATH_POINTS: usize = 1024;
/// Points of one canvas's paths together, at most.
pub const CANVAS_POINTS: usize = 40_000;
/// Bytes of one text command, at most.
pub const DRAW_TEXT: usize = 1024;
/// Bytes of one canvas's texts together, at most.
pub const CANVAS_TEXT: usize = 65_536;
/// Clips inside each other, at most.
pub const CLIP_DEPTH: usize = 16;
/// A coordinate's most (and least, negated), virtual px.
pub const DRAW_COORD: f64 = 16384.0;

const NAMES: [&str; 9] = ["", "rect", "line", "circle", "path", "text", "image", "clip", "unclip"];
const PARTS: [usize; 9] = [0, 9, 7, 7, 6, 8, 8, 5, 1];
const FORMS: [&str; 9] = [
    "",
    "[\"rect\", x, y, w, h, fill, stroke, lineWidth, radius]",
    "[\"line\", x1, y1, x2, y2, color, lineWidth]",
    "[\"circle\", x, y, r, fill, stroke, lineWidth]",
    "[\"path\", [x0, y0, x1, y1, ...], fill, stroke, lineWidth, closed]",
    "[\"text\", x, y, text, color, size, align, bold]",
    "[\"image\", src, x, y, w, h, tint, fit]",
    "[\"clip\", x, y, w, h]",
    "[\"unclip\"]",
];

#[allow(clippy::cast_possible_truncation)]
fn num(v: &Node, lo: f64, hi: f64) -> Option<f32> {
    v.as_f64().filter(|x| *x >= lo && *x <= hi).map(|x| x as f32)
}

/// One command onto `list`: `Err` says why not (`k` its index, `depth` the clips open).
#[allow(clippy::too_many_lines)]
fn draw_one(images: &mut ImageSet, list: &mut DrawList, c: &Node, k: usize, depth: &mut usize) -> Result<(), String> {
    let J::Array(a) = &c.kind else {
        return Err(format!(
            "command {k}: a command is an array that starts with its name (rect, line, circle, path, text, image, clip, unclip)"
        ));
    };
    let Some(name) = a.first().and_then(Node::as_str) else {
        return Err(format!(
            "command {k}: a command is an array that starts with its name (rect, line, circle, path, text, image, clip, unclip)"
        ));
    };
    let Some(op) = NAMES.iter().skip(1).position(|n| *n == name).map(|i| i + 1) else {
        let shown: String = name.chars().take(20).collect();
        return Err(format!(
            "command {k}: \"{shown}\" is no command (rect, line, circle, path, text, image, clip, unclip)"
        ));
    };
    let opn = NAMES[op];
    if a.len() != PARTS[op] {
        return Err(format!("command {k} ({opn}) is {}", FORMS[op]));
    }
    let mut d =
        DrawCmd { op: u8::try_from(op).unwrap_or(0), fill: draw::NONE, stroke: draw::NONE, ..DrawCmd::default() };
    let c_ = DRAW_COORD;
    let n = |i: usize, lo: f64, hi: f64, what: &str| {
        num(&a[i], lo, hi).ok_or_else(|| {
            format!("command {k} ({opn}): {what} is a number from {} to {}", printf_g(lo, 6), printf_g(hi, 6))
        })
    };
    let col = |i: usize, what: &str| {
        draw_color(&a[i]).ok_or_else(|| {
            format!("command {k} ({opn}): {what} is null, \"accent\", \"muted\", \"danger\", \"ink\", \"#rrggbb\" or \"#rrggbbaa\"")
        })
    };
    match u8::try_from(op).unwrap_or(0) {
        draw::RECT => {
            (d.x, d.y, d.w, d.h) = (n(1, -c_, c_, "x")?, n(2, -c_, c_, "y")?, n(3, 0.0, c_, "w")?, n(4, 0.0, c_, "h")?);
            (d.fill, d.fill_rgba) = col(5, "fill")?;
            (d.stroke, d.stroke_rgba) = col(6, "stroke")?;
            d.line = n(7, 0.0, 64.0, "lineWidth")?;
            d.radius = n(8, 0.0, c_ / 2.0, "radius")?;
        }
        draw::LINE => {
            (d.x, d.y, d.w, d.h) =
                (n(1, -c_, c_, "x1")?, n(2, -c_, c_, "y1")?, n(3, -c_, c_, "x2")?, n(4, -c_, c_, "y2")?);
            (d.fill, d.fill_rgba) = col(5, "color")?;
            d.line = n(6, 0.0, 64.0, "lineWidth")?;
        }
        draw::CIRCLE => {
            (d.x, d.y, d.w) = (n(1, -c_, c_, "x")?, n(2, -c_, c_, "y")?, n(3, 0.0, c_ / 2.0, "r")?);
            (d.fill, d.fill_rgba) = col(4, "fill")?;
            (d.stroke, d.stroke_rgba) = col(5, "stroke")?;
            d.line = n(6, 0.0, 64.0, "lineWidth")?;
        }
        draw::PATH => {
            let pts = match &a[1].kind {
                J::Array(p) if p.len() % 2 == 0 && p.len() >= 4 && p.len() <= 2 * PATH_POINTS => p,
                _ => {
                    return Err(format!(
                        "command {k} (path): its points are [x0, y0, x1, y1, ...], 2 to {PATH_POINTS} points"
                    ));
                }
            };
            let have = list.points.len() / 2;
            if have + pts.len() / 2 > CANVAS_POINTS {
                return Err(format!(
                    "command {k} (path): a canvas's paths have at most {CANVAS_POINTS} points together"
                ));
            }
            for v in pts {
                let x = num(v, -c_, c_).ok_or_else(|| {
                    format!(
                        "command {k} (path): a point's x and y are numbers from {} to {}",
                        printf_g(-c_, 6),
                        printf_g(c_, 6)
                    )
                })?;
                list.points.push(x);
            }
            d.first = u32::try_from(have).unwrap_or(0);
            d.count = u32::try_from(pts.len() / 2).unwrap_or(0);
            (d.fill, d.fill_rgba) = col(2, "fill")?;
            (d.stroke, d.stroke_rgba) = col(3, "stroke")?;
            d.line = n(4, 0.0, 64.0, "lineWidth")?;
            let J::Bool(closed) = a[5].kind else { return Err(format!("command {k} (path): closed is true or false")) };
            d.closed = closed;
        }
        draw::TEXT => {
            (d.x, d.y) = (n(1, -c_, c_, "x")?, n(2, -c_, c_, "y")?);
            let Some(t) = a[3].as_str().filter(|t| t.len() <= DRAW_TEXT) else {
                return Err(format!("command {k} (text): its text is a string of at most {DRAW_TEXT} bytes"));
            };
            if list.text.len() + t.len() > CANVAS_TEXT {
                return Err(format!("command {k} (text): a canvas's texts are at most {CANVAS_TEXT} bytes together"));
            }
            d.first = u32::try_from(list.text.len()).unwrap_or(0);
            d.count = u32::try_from(t.len()).unwrap_or(0);
            list.text.push_str(t);
            (d.fill, d.fill_rgba) = col(4, "color")?;
            d.line = n(5, 8.0, 96.0, "size")?;
            d.align = match a[6].as_str() {
                Some("start") => 0,
                Some("center") => 1,
                Some("end") => 2,
                _ => return Err(format!("command {k} (text): align is \"start\", \"center\" or \"end\"")),
            };
            let J::Bool(bold) = a[7].kind else { return Err(format!("command {k} (text): bold is true or false")) };
            d.bold = bold;
        }
        draw::IMAGE => {
            let Some(src) = a[1].as_str() else {
                return Err(format!("command {k} (image): its src is a path of the mod's folder"));
            };
            (d.x, d.y, d.w, d.h) = (n(2, -c_, c_, "x")?, n(3, -c_, c_, "y")?, n(4, 0.0, c_, "w")?, n(5, 0.0, c_, "h")?);
            (d.fill, d.fill_rgba) = col(6, "tint")?;
            d.align = fit_of(&a[7])
                .ok_or_else(|| format!("command {k} (image): fit is \"contain\", \"cover\", \"fill\" or \"none\""))?;
            let id = images.get(src).map_err(|why| format!("command {k} (image): {why}"))?;
            d.image = id;
            if !list.images.contains(&id) {
                list.images.push(id);
            }
        }
        draw::CLIP => {
            (d.x, d.y, d.w, d.h) = (n(1, -c_, c_, "x")?, n(2, -c_, c_, "y")?, n(3, 0.0, c_, "w")?, n(4, 0.0, c_, "h")?);
            *depth += 1;
            if *depth > CLIP_DEPTH {
                return Err(format!("command {k} (clip): clips go {CLIP_DEPTH} deep at most"));
            }
        }
        _ => {
            if *depth == 0 {
                return Err(format!("command {k} (unclip): no clip is open"));
            }
            *depth -= 1;
        }
    }
    list.cmds.push(d);
    Ok(())
}

/// The commands of a `"draw"` op made into one list (`None` for an empty one: nothing drawn). `Err` says why not.
pub(crate) fn draw_make(images: &mut ImageSet, cmds: &[Node]) -> Result<Option<Arc<DrawList>>, String> {
    if cmds.len() > CANVAS_CMDS {
        return Err(format!("a Canvas draws at most {CANVAS_CMDS} commands (it has {})", cmds.len()));
    }
    if cmds.is_empty() {
        return Ok(None);
    }
    let mut list = DrawList { cmds: Vec::with_capacity(cmds.len()), ..DrawList::default() };
    let mut depth = 0;
    for (k, c) in cmds.iter().enumerate() {
        draw_one(images, &mut list, c, k, &mut depth)?;
    }
    Ok(Some(Arc::new(list)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json::{Rules, parse};

    fn make(json: &str) -> Result<Option<Arc<DrawList>>, String> {
        let n = parse(json, Rules::VALUE).unwrap();
        let J::Array(a) = n.kind else { panic!() };
        draw_make(&mut ImageSet::default(), &a)
    }

    #[test]
    fn commands_are_checked_and_packed() {
        let l = make(r##"[["rect",0,0,10,10,"accent",null,1,2],["path",[0,0,5,5,10,0],"#ff000080",null,1,true],["text",1,2,"hi","ink",20,"center",false]]"##)
            .unwrap()
            .unwrap();
        assert_eq!(l.cmds.len(), 3);
        assert_eq!(l.cmds[1].count, 3);
        assert_eq!(l.points.len(), 6);
        assert_eq!(l.cmds[1].fill_rgba, 0xff00_0080);
        assert_eq!((l.cmds[2].first, l.cmds[2].count, l.cmds[2].align), (0, 2, 1));
        assert_eq!(l.text, "hi");
        assert!(make("[]").unwrap().is_none());
    }

    #[test]
    fn bad_commands_say_where() {
        assert_eq!(
            make(r#"[["rect",0,0,10]]"#).unwrap_err(),
            "command 0 (rect) is [\"rect\", x, y, w, h, fill, stroke, lineWidth, radius]"
        );
        assert_eq!(make(r#"[["unclip"]]"#).unwrap_err(), "command 0 (unclip): no clip is open");
        assert!(make(r#"[["blob"]]"#).unwrap_err().contains("is no command"));
        let clips: Vec<String> = (0..17).map(|_| "[\"clip\",0,0,1,1]".to_owned()).collect();
        assert_eq!(make(&format!("[{}]", clips.join(","))).unwrap_err(), "command 16 (clip): clips go 16 deep at most");
        assert!(make(r#"[["line",0,0,99999,0,null,1]]"#).unwrap_err().contains("x2 is a number from -16384 to 16384"));
    }
}
