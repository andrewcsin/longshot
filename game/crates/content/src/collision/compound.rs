//! A static compound (`.bphsc`): what a map's collision is. One of the game's small ones, its shapes changed.
//!
//! ```text
//! section 0     the info block: two tag tables, counts at 0xC000, 64 placements of 0x28 at 0xC020, the map's name at
//!               0xCA20 (0x80 bytes), then at 0xCAA0 the counts of water boxes, cylinders, quadrants and terrain meshes
//! section 4     the bodies (20 bytes each)
//! sections 5, 6 the bodies' materials: an entry and a filter, 16 bytes each
//! section 11..  a compound shape (a tagfile) for each group: the tag tables' counts of them
//! after them    water boxes, cylinders, quadrants (those there are), then the terrain meshes
//! ```
//!
//! An instance of a compound shape names its body by its shape tag; its child mesh's materials are places in the body's own
//! run of sections 5 and 6. A body is given others by adding them there and pointing its run at them. A water box is counted
//! by its placement too: one that none counts makes the game write out of bounds as it loads the map.

use super::mesh::{self, Bounds, EMPTY, Mesh, put_f32};
use super::phive::{Phive, class, tagfile, tagfile_bytes};
use super::{Material, R, V3, WaterBox, bad};
use crate::bin::{put_u16, put_u32, u16_at, u32_at, u64_at};

const INFO: usize = 0xCAB0;
const COUNTS: usize = 0xC000;
const PLACEMENTS: usize = 0xC020;
const NAME: usize = 0xCA20;
const NAME_SIZE: usize = 0x80;
const EXTRA: usize = 0xCAA0;
const BODIES: usize = 4;
const BODY: usize = 20;
const ENTRIES: usize = 5;
const FILTERS: usize = 6;
/// The first group's shape.
pub const SHAPES: usize = 11;
const WATER_BOX: usize = 0x48;
/// Instances of a compound whose tree is one leaf.
const SLOTS: usize = 4;

fn a16(n: usize) -> usize {
    (n + 15) & !15
}

fn word(b: &[u8], at: usize) -> usize {
    u32_at(b, at).unwrap_or(0) as usize
}

fn float(b: &[u8], at: usize) -> f32 {
    f32::from_bits(u32_at(b, at).unwrap_or(0))
}

/// A relative pointer's target.
fn target(b: &[u8], at: usize) -> Option<usize> {
    let to = (at as i64).checked_add(u64_at(b, at)? as i64)?;
    usize::try_from(to).ok().filter(|t| *t < b.len())
}

/// A compound read.
pub fn open(b: &[u8]) -> R<Phive> {
    let p = Phive::parse(b)?;
    if p.sections.len() <= SHAPES || p.sections[0].len() != INFO {
        return bad("not a static compound this reads");
    }
    Ok(p)
}

/// How many compound shapes it has, from section [`SHAPES`] on.
pub fn shapes(p: &Phive) -> usize {
    let i = &p.sections[0];
    word(i, COUNTS + 8).saturating_add(word(i, COUNTS + 12)).min(p.sections.len() - SHAPES)
}

/// Its map's name set.
pub fn set_name(p: &mut Phive, name: &str) -> R {
    if name.len() >= NAME_SIZE {
        return bad("a map's name is too long");
    }
    let i = &mut p.sections[0][NAME..NAME + NAME_SIZE];
    i.fill(0);
    i[..name.len()].copy_from_slice(name.as_bytes());
    Ok(())
}

/// A body's materials set: added to the list (those it had stay: other bodies may share them), its run pointed at them.
fn set_materials(p: &mut Phive, body: usize, materials: &[Material]) -> R {
    let bodies = word(&p.sections[0], COUNTS + 20);
    let first = word(&p.sections[0], COUNTS + 24);
    let table = &p.sections[BODIES];
    let found = (0..bodies.min(table.len() / BODY)).find(|k| word(table, BODY * k) == body);
    let Some(at) = found.map(|k| BODY * k) else { return bad("an instance of no body") };
    for (section, filter) in [(ENTRIES, false), (FILTERS, true)] {
        let s = &mut p.sections[section];
        if s.len() < 16 * first {
            return bad("a compound whose materials are past its end");
        }
        s.truncate(16 * first);
        for w in materials.iter().flat_map(|m| if filter { m.filter } else { m.entry }) {
            s.extend_from_slice(&w.to_le_bytes());
        }
    }
    let total = (first + materials.len()) as u32;
    put_u32(&mut p.sections[BODIES], at + 12, first as u32);
    put_u32(&mut p.sections[BODIES], at + 16, materials.len() as u32);
    put_u32(&mut p.sections[0], COUNTS + 24, total);
    put_u32(&mut p.sections[0], COUNTS + 28, total);
    Ok(())
}

/// Its water: these boxes in place of its own, all of the map's own placement (the first).
pub fn set_water(p: &mut Phive, boxes: &[WaterBox]) -> R {
    let at = SHAPES + shapes(p);
    let had = word(&p.sections[0], EXTRA) > 0;
    if at >= p.used {
        return bad("a compound whose shapes are past its end");
    }
    let mut bytes = Vec::with_capacity(a16(boxes.len() * WATER_BOX));
    for b in boxes {
        let mut e = [0u8; WATER_BOX];
        put_f32(&mut e, 8, 1.0);
        for k in 0..3 {
            put_f32(&mut e, 0x0C + 4 * k, b.size[k]);
            put_f32(&mut e, 0x24 + 4 * k, b.top[k]);
        }
        put_f32(&mut e, 0x1C, b.turn);
        put_u32(&mut e, 0x30, b.material);
        bytes.extend_from_slice(&e);
    }
    bytes.resize(a16(bytes.len()), 0);
    match (had, !boxes.is_empty()) {
        (true, true) => p.sections[at] = bytes,
        (true, false) => {
            p.sections.remove(at);
            p.sections.push(Vec::new());
            p.used -= 1;
        }
        (false, true) => {
            if p.used >= p.sections.len() {
                return bad("a compound with no room for water");
            }
            p.sections.pop();
            p.sections.insert(at, bytes);
            p.used += 1;
        }
        (false, false) => {}
    }
    let i = &mut p.sections[0];
    put_u32(i, EXTRA, boxes.len() as u32);
    for slot in 0..64 {
        // (the first is the map's own; the others came with parts this map does not have)
        put_u16(i, PLACEMENTS + 0x28 * slot + 26, if slot == 0 { boxes.len() as u16 } else { 0 });
    }
    Ok(())
}

/// One instance of a compound shape.
struct Instance {
    rotation: [f32; 4],
    translation: V3,
    body: usize,
    shape: usize,
}

fn instances(d: &[u8]) -> R<(usize, Vec<Instance>)> {
    let n = word(d, 0x40);
    let at = target(d, 0x38).filter(|_| d.len() >= 0xC0 && d[0x18] == 9);
    let Some(at) = at.filter(|at| n > 0 && n <= SLOTS && at + 0x40 * n <= d.len()) else {
        return bad("a compound shape this does not read");
    };
    let mut out = Vec::with_capacity(n);
    for o in (0..n).map(|k| at + 0x40 * k) {
        let Some(shape) = target(d, o + 0x30).filter(|s| s + 0xA0 <= d.len()) else {
            return bad("a compound shape whose child is past its end");
        };
        out.push(Instance {
            rotation: core::array::from_fn(|k| float(d, o + 4 * k)),
            translation: core::array::from_fn(|k| float(d, o + 0x10 + 4 * k)),
            body: usize::from(u16_at(d, o + 0x2C).unwrap_or(0)),
            shape,
        });
    }
    Ok((at, out))
}

/// How many instances a shape's section has.
pub fn count(p: &Phive, section: usize) -> R<usize> {
    let tag = tagfile(&p.sections[section])?;
    Ok(instances(tag.parts()?.0)?.1.len())
}

/// The child shape of a section's instance replaced by a mesh of these triangles: in the map's metres, for an instance that
/// is not turned (`Some`, with the materials its body has from now on), or a mesh in the instance's own (`None`: of the
/// child's first material). The instance keeps its place, its body and its flags; the others are kept; the compound's tree
/// and box are made again.
pub fn swap(p: &mut Phive, section: usize, which: usize, mesh: &Mesh, materials: Option<&[Material]>) -> R {
    let tag = tagfile(&p.sections[section])?;
    let (d, items) = tag.parts()?;
    let (inst_at, list) = instances(d)?;
    let Some(one) = list.get(which) else { return bad("a compound shape without that instance") };
    let mut m = mesh.clone();
    let count = if let Some(materials) = materials {
        for v in &mut m.vertices {
            *v = core::array::from_fn(|k| v[k] - one.translation[k]);
        }
        materials.len()
    } else {
        // (its first material, as the child's table has it)
        let table = one.shape + 0x60;
        let to = table as i64 + i64::from(word(d, table) as u32 as i32);
        let first = usize::try_from(to).ok().and_then(|to| u16_at(d, to + 4)).unwrap_or(0);
        m.materials.fill(first);
        usize::from(first) + 1
    };
    let built = mesh::build(&m, &tag, count)?;
    // the objects again: the compound, its instances, its tree, then each child with its own items moved with it
    let n = list.len();
    let mut starts: Vec<usize> = list.iter().map(|i| i.shape).collect();
    starts.sort_unstable();
    let end = |s: usize| starts.iter().copied().find(|x| *x > s).unwrap_or(d.len());
    let item = |t: Option<u32>, at: usize| {
        let of = items.iter().find(|i| i[1] as usize == at && t.is_none_or(|t| i[0] & 0xFF_FFFF == t));
        of.map(|i| i[0]).ok_or(super::CollisionError("a compound shape without its items".to_owned()))
    };
    let old_tree = target(d, 0x50);
    let node = class(&tag, "hkcdSimdTreeNamespace::Node")?;
    let (Some(old_tree), Some(shape_item)) = (old_tree, items.get(1)) else {
        return bad("a compound shape without its tree");
    };
    let mut out = d[..0xC0].to_vec();
    let inst_new = out.len();
    out.extend_from_slice(&d[inst_at..inst_at + 0x40 * n]);
    out.resize(a16(out.len()), 0);
    let tree_at = out.len();
    out.resize(tree_at + 2 * 0x80, 0);
    let mut made = vec![
        [0, 0, 0],
        *shape_item,
        [item(None, inst_at)?, inst_new as u32, n as u32],
        [item(Some(node), old_tree)?, tree_at as u32, 2],
    ];
    let (mut objects, mut arrays) = (Vec::new(), Vec::new());
    let (mut boxes, mut keys) = (Vec::with_capacity(n), 0u32);
    for (k, i) in list.iter().enumerate() {
        let at = out.len();
        let field = inst_new + 0x40 * k + 0x30;
        out[field..field + 8].copy_from_slice(&(at as i64 - field as i64).to_le_bytes());
        let (own, bits): (Vec<[u32; 3]>, u8) = if k == which {
            out.extend_from_slice(&built.data);
            boxes.push(bounds(&m, i));
            (built.items[1..].iter().map(|t| [t[0], t[1] + at as u32, t[2]]).collect(), built.key_bits)
        } else {
            let (s, e) = (i.shape, end(i.shape));
            out.extend_from_slice(&d[s..e]);
            let Some(b) = old_box(d, old_tree, k) else { return bad("a compound shape with no box of an instance") };
            boxes.push(b);
            let inside = items.iter().skip(1).filter(|t| (s..e).contains(&(t[1] as usize)));
            (inside.map(|t| [t[0], t[1] - s as u32 + at as u32, t[2]]).collect(), d[s + 0x1C])
        };
        for t in own {
            if t[0] >> 24 == 0x10 { objects.push(t) } else { arrays.push(t) }
        }
        keys = keys.saturating_add(1u32.checked_shl(u32::from(bits)).unwrap_or(0));
        out.resize(a16(out.len()), 0);
    }
    made.extend(objects);
    made.extend(arrays);
    out[0x38..0x40].copy_from_slice(&(inst_new as i64 - 0x38).to_le_bytes());
    out[0x50..0x58].copy_from_slice(&(tree_at as i64 - 0x50).to_le_bytes());
    put_u32(&mut out, 0x58, 2);
    put_u32(&mut out, 0x70, keys);
    write_tree(&mut out, tree_at, &boxes);
    let mut all = Bounds::empty();
    boxes.iter().for_each(|b| all.merge(b));
    for (k, v) in [all.hi[0], all.hi[1], all.hi[2], all.lo[2], all.lo[0], all.lo[1]].into_iter().enumerate() {
        put_f32(&mut out, 0x78 + 4 * k, v);
    }
    let body = one.body;
    p.sections[section] = tagfile_bytes(&tag.with_objects(out, &made));
    materials.map_or(Ok(()), |m| set_materials(p, body, m))
}

/// A child's box in the compound: its corners turned by the instance's rotation and moved by its translation.
fn bounds(m: &Mesh, i: &Instance) -> Bounds {
    let mut b = Bounds::empty();
    let (q, w) = ([i.rotation[0], i.rotation[1], i.rotation[2]], i.rotation[3]);
    let cross = |a: V3, b: V3| [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    for &v in &m.vertices {
        let (c1, t) = (cross(q, v), i.translation);
        let c2 = cross(q, c1);
        b.add(core::array::from_fn(|k| v[k] + 2.0 * w * c1[k] + 2.0 * c2[k] + t[k]));
    }
    b
}

/// An instance's box in a compound's tree.
fn old_box(d: &[u8], tree: usize, k: usize) -> Option<Bounds> {
    let nodes = word(d, 0x58);
    for o in (0..nodes).map(|i| tree + 0x80 * i).take_while(|o| o + 0x80 <= d.len()) {
        if d[o + 0x74] != 1 {
            continue;
        }
        if let Some(slot) = (0..4).find(|s| word(d, o + 0x60 + 4 * s) == k) {
            let side = |add: usize| core::array::from_fn(|a| float(d, o + 0x20 * a + add + 4 * slot));
            return Some(Bounds { lo: side(0), hi: side(0x10) });
        }
    }
    None
}

/// A compound's tree: node 0 empty, node 1 its root and its only leaf, a slot an instance.
fn write_tree(out: &mut [u8], at: usize, boxes: &[Bounds]) {
    for (o, leaf) in [(at, false), (at + 0x80, true)] {
        for slot in 0..SLOTS {
            let b = boxes.get(slot).filter(|_| leaf);
            for a in 0..3 {
                let side = b.map_or(EMPTY, |b| (b.lo[a].to_bits(), b.hi[a].to_bits()));
                put_u32(out, o + 0x20 * a + 4 * slot, side.0);
                put_u32(out, o + 0x20 * a + 0x10 + 4 * slot, side.1);
            }
            let data = match (leaf, b) {
                (false, _) => 0,
                (true, Some(_)) => slot as u32,
                (true, None) => u32::MAX,
            };
            put_u32(out, o + 0x60 + 4 * slot, data);
        }
        if leaf {
            out[o + 0x74] = 1;
            out[o + 0x75] = 1;
            put_u32(out, o + 0x7C, boxes.len() as u32);
        }
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::super::mesh::tests::{CLASSES, read};
    use super::super::phive::tests::tag0;
    use super::*;

    /// A small compound as the game's are: a group of two instances (the second below the first) and one of one, three bodies
    /// of a material each.
    pub(crate) fn small() -> Phive {
        let one = Mesh {
            vertices: vec![[0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [1.0, 0.0, 0.0]],
            triangles: vec![[0, 1, 2]],
            materials: vec![0],
        };
        let classes = tag0(&CLASSES, Vec::new(), &[]);
        let child = mesh::build(&one, &classes, 1).unwrap();
        let shape = |places: &[(V3, u16)]| {
            let n = places.len();
            let (inst, tree) = (0xC0, 0xC0 + 0x40 * n);
            let mut d = vec![0u8; tree + 0x100];
            d[0x18] = 9;
            d[0x38..0x40].copy_from_slice(&(inst as i64 - 0x38).to_le_bytes());
            put_u32(&mut d, 0x40, n as u32);
            d[0x50..0x58].copy_from_slice(&(tree as i64 - 0x50).to_le_bytes());
            put_u32(&mut d, 0x58, 2);
            let mut items = vec![
                [0, 0, 0],
                [1 | 0x10 << 24, 0, 1],
                [8 | 0x20 << 24, inst as u32, n as u32],
                [4 | 0x20 << 24, tree as u32, 2],
            ];
            let mut boxes = Vec::new();
            for (k, (t, body)) in places.iter().enumerate() {
                let (o, at) = (inst + 0x40 * k, d.len());
                put_f32(&mut d, o + 0xC, 1.0);
                for (a, v) in t.iter().enumerate() {
                    put_f32(&mut d, o + 0x10 + 4 * a, *v);
                }
                put_u16(&mut d, o + 0x2C, *body);
                d[o + 0x30..o + 0x38].copy_from_slice(&(at as i64 - (o as i64 + 0x30)).to_le_bytes());
                d.extend_from_slice(&child.data);
                items.extend(child.items[1..].iter().map(|t| [t[0], t[1] + at as u32, t[2]]));
                boxes.push(Bounds { lo: *t, hi: [t[0] + 1.0, t[1], t[2] + 1.0] });
            }
            write_tree(&mut d, tree, &boxes);
            tagfile_bytes(&classes.with_objects(d, &items))
        };
        let mut info = vec![0u8; INFO];
        put_u32(&mut info, COUNTS + 8, 2);
        put_u32(&mut info, COUNTS + 20, 3);
        put_u32(&mut info, COUNTS + 24, 3);
        put_u32(&mut info, COUNTS + 28, 3);
        let mut bodies = vec![0u8; a16(3 * BODY)];
        for k in 0..3 {
            put_u32(&mut bodies, BODY * k, k as u32);
            put_u32(&mut bodies, BODY * k + 12, k as u32);
            put_u32(&mut bodies, BODY * k + 16, 1);
        }
        let mut sections = vec![Vec::new(); 160];
        (sections[0], sections[BODIES]) = (info, bodies);
        (sections[ENTRIES], sections[FILTERS]) = (vec![7; 48], vec![9; 48]);
        sections[SHAPES] = shape(&[([0.0, 100.0, 0.0], 0), ([120.0, -250.0, 0.0], 1)]);
        sections[SHAPES + 1] = shape(&[([120.0, -250.0, 0.0], 2)]);
        Phive { version: 0x202, file_type: 2, sections, used: SHAPES + 3 }
    }

    fn child(p: &Phive, section: usize, k: usize) -> (Vec<([V3; 3], u16)>, V3) {
        let tag = tagfile(&p.sections[section]).unwrap();
        let (d, _) = tag.parts().unwrap();
        let (_, list) = instances(d).unwrap();
        (read(&d[list[k].shape..]), list[k].translation)
    }

    #[test]
    fn a_child_is_swapped_and_the_rest_kept() {
        let mut p = open(&small().to_bytes()).unwrap();
        assert_eq!((shapes(&p), count(&p, SHAPES).unwrap()), (2, 2));
        let m = Mesh {
            vertices: vec![[0.0, 10.0, 0.0], [0.0, 10.0, 8.0], [8.0, 10.0, 0.0], [8.0, 10.0, 8.0]],
            triangles: vec![[0, 1, 2], [2, 1, 3]],
            materials: vec![0, 1],
        };
        let mats = [Material { entry: [1, 2, 3, 4], filter: [5, 6, 7, 8] }; 2];
        swap(&mut p, SHAPES, 0, &m, Some(&mats)).unwrap();
        swap(&mut p, SHAPES + 1, 0, &m, None).unwrap();
        set_name(&mut p, "MyMap").unwrap();
        let p = open(&p.to_bytes()).unwrap();
        let (tris, at) = child(&p, SHAPES, 0);
        assert_eq!(at, [0.0, 100.0, 0.0], "the instance keeps its place");
        assert_eq!(tris.len(), 2);
        assert!(tris.iter().flat_map(|(t, _)| t).all(|v| v[1] == -90.0), "in its own metres");
        assert_eq!(tris.iter().map(|(_, m)| *m).collect::<Vec<_>>(), [0, 1]);
        assert_eq!(child(&p, SHAPES, 1).0.len(), 1, "the other instance's shape is kept");
        assert_eq!(child(&p, SHAPES + 1, 0).0[0].0[0][1], 10.0, "one in its own frame");
        assert_eq!(&p.sections[0][NAME..NAME + 6], b"MyMap\0");
        // its body's materials: added, its run pointed at them
        assert_eq!((word(&p.sections[BODIES], 12), word(&p.sections[BODIES], 16)), (3, 2));
        assert_eq!((word(&p.sections[0], COUNTS + 24), p.sections[ENTRIES].len()), (5, 80));
        assert_eq!(word(&p.sections[FILTERS], 48), 5);
        // its tree's box
        let tag = tagfile(&p.sections[SHAPES]).unwrap();
        let (d, _) = tag.parts().unwrap();
        let b = old_box(d, target(d, 0x50).unwrap(), 0).unwrap();
        assert_eq!((b.lo, b.hi), ([0.0, 10.0, 0.0], [8.0, 10.0, 8.0]));
    }

    #[test]
    fn water_is_counted_by_its_placement() {
        let mut p = small();
        let b = WaterBox { top: [1.0, 2.0, 3.0], size: [10.0, 4.0, 20.0], turn: 0.5, material: 28 };
        set_water(&mut p, &[b, b]).unwrap();
        let mut p = open(&p.to_bytes()).unwrap();
        assert_eq!((word(&p.sections[0], EXTRA), u16_at(&p.sections[0], PLACEMENTS + 26)), (2, Some(2)));
        let w = &p.sections[SHAPES + 2];
        assert_eq!((w.len(), float(w, 0x0C), float(w, 0x28), float(w, 0x1C)), (a16(0x90), 10.0, 2.0, 0.5));
        assert_eq!(word(w, 0x30), 28);
        set_water(&mut p, &[]).unwrap();
        assert_eq!((word(&p.sections[0], EXTRA), p.sections.len(), p.used), (0, 160, SHAPES + 3));
        assert!(p.sections[SHAPES + 2].is_empty());
    }

    #[test]
    fn what_is_no_compound() {
        assert!(open(b"nope").is_err());
        let mut p = small();
        assert!(swap(&mut p, SHAPES, 5, &Mesh::default(), None).is_err());
        assert!(set_name(&mut p, &"a".repeat(200)).is_err());
    }
}
