//! A map's collision made of a mod's own model on the player's PC: a static compound (`.bphsc`) whose ground is the model's
//! triangles, each of a ground of the game's (stone, grass, a ladder), with the water Link swims in.
//!
//! The compound is one of the game's small ones ([`TEMPLATE`], read from the player's game), its ground's shape swapped for
//! the model's and its other shapes made a speck far below: its classes (Havok's, which this does not write) and its tables
//! stay the game's. Nothing of it is in the mod. What is known of the formats: docs/dev/reference/content.md#collision.
//!
//! [`mesh`] makes the shape, [`compound`] swaps it, [`phive`] is the container, [`walk`] says where Link can go on it. The model is a `.glb`
//! ([`crate::assets::gltf`]): its textures are not read, its materials' names say what each part is.

pub mod compound;
pub mod mesh;
pub mod phive;
pub mod walk;

use std::collections::HashSet;

use crate::assets::gltf;
use crate::json::Json;
use mesh::Mesh;

/// The game's compound a mod's is made of: a small room's.
pub const TEMPLATE: &str = "Phive/StaticCompoundBody/SageRoom/SageRoom.Nin_Ounce_NVN2.bphsc.zs";
/// Bytes of a model, at most.
pub const FILE: usize = 64 << 20;
/// Triangles of a model, at most.
pub const TRIANGLES: usize = 500_000;
/// Boxes of water, at most.
pub const WATER: usize = 64;
/// Twice a triangle's area, squared, below which it is none (a tenth of a square millimetre).
const NONE: f32 = 1e-13;

/// A point or a size, in metres.
pub type V3 = [f32; 3];

/// Why a collision cannot be made: what is wrong, in words for the mod's author.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{0}")]
pub struct CollisionError(pub String);

pub(crate) type R<T = ()> = Result<T, CollisionError>;

pub(crate) fn bad<T>(why: impl Into<String>) -> R<T> {
    Err(CollisionError(why.into()))
}

/// A material as a compound holds it: its entry and its filter.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Material {
    /// What it is (its sound and its effects), and what may be done on it.
    pub entry: [u32; 4],
    /// What it is solid to.
    pub filter: [u32; 4],
}

/// Solid to all, as a compound has it.
const ALL: [u32; 4] = [0x003F_FFFF, 0, 0xEEFF_FFFF, 0x07FF_FFFF];
/// The bit of an entry that says it is climbed.
const CLIMB: u32 = 0x1000;

const fn ground(id: u32, flags: u32) -> Material {
    Material { entry: [id, 0, flags, 0], filter: ALL }
}

/// The grounds a mod names, as the game's own compounds have them.
pub const GROUNDS: [(&str, Material); 10] = [
    ("stone", ground(7, 0x200)),
    ("dirt", ground(1, 0)),
    ("grass", ground(2, 0)),
    ("sand", ground(3, 0)),
    ("snow", ground(5, 0)),
    ("metal", ground(10, 0x200)),
    ("wood", ground(14, 0)),
    ("ice", ground(15, 0x200)),
    ("ladder", Material { entry: [14, 0, 2, CLIMB], filter: [0x0039_AFFF, 0, 0xEEFF_FFFF, 0x07FF_FFFF] }),
    ("vines", Material { entry: [2, 0x2B, 0, CLIMB], filter: ALL }),
];
/// A part of the model that is no ground.
pub const NO_GROUND: &str = "none";
/// The waters a mod names.
pub const WATERS: [(&str, u32); 3] = [("water", 28), ("lava", 31), ("bog", 43)];

/// Water Link swims in: a box, its top the surface.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct WaterBox {
    /// Its surface's middle.
    pub top: V3,
    /// Across, deep, across.
    pub size: V3,
    /// The way it is turned about y, in radians.
    pub turn: f32,
    /// What it is of ([`WATERS`]).
    pub material: u32,
}

/// A ground's place in [`GROUNDS`].
#[must_use]
pub fn ground_of(name: &str) -> Option<usize> {
    GROUNDS.iter().position(|(n, _)| *n == name)
}

/// A water's material.
#[must_use]
pub fn water_of(name: &str) -> Option<u32> {
    WATERS.iter().find(|(n, _)| *n == name).map(|(_, m)| *m)
}

/// What a map's collision is of: the model's ground, and the water.
#[derive(Debug, Clone, PartialEq)]
pub struct Shape {
    /// The triangles, each one's material a place in `grounds`.
    pub mesh: Mesh,
    /// The grounds they are of, by their places in [`GROUNDS`].
    pub grounds: Vec<usize>,
    /// The boxes of water.
    pub water: Vec<WaterBox>,
}

fn text(j: &Json, key: &str) -> Option<String> {
    j.get(key).and_then(Json::as_str).map(str::to_owned)
}

/// What the mod says of a map's collision (`{ map, ground, materials, water }`, checked as it was declared) and its model.
pub fn shape(spec: &Json, model: &[u8]) -> R<Shape> {
    let limits = gltf::Limits {
        file_bytes: FILE,
        triangles: TRIANGLES,
        vertices: 3 * TRIANGLES,
        side: 0, // (no textures)
        parts: 8192,
        bytes: 256 << 20,
        ..gltf::Limits::default()
    };
    let mut none = |_: &str, _: usize| Err("a collision's model is one .glb file, with its data in it".to_owned());
    let model = gltf::read(model, &mut none, &limits).map_err(|e| CollisionError(e.to_string()))?;
    let usual = text(spec, "ground").unwrap_or_else(|| "stone".to_owned());
    let named = spec.get("materials").and_then(Json::as_object).unwrap_or_default();
    // (a name the model does not have is a mistake worth saying: its part would be the usual ground)
    let have: HashSet<&str> = model.materials.iter().map(String::as_str).collect();
    if let Some((k, _)) = named.iter().find(|(k, _)| !have.contains(k.as_str())) {
        let mut names: Vec<&str> = have.into_iter().collect();
        names.sort_unstable();
        return bad(format!("the model has no material \"{k}\" (its materials: {})", names.join(", ")));
    }
    let (mesh, grounds) = mesh_of(&model, &usual, named)?;
    let water = spec.get("water").and_then(Json::as_array).unwrap_or_default();
    let water = water
        .iter()
        .map(|w| WaterBox {
            top: floats(w.get("top")),
            size: floats(w.get("size")),
            turn: w.get("face").and_then(Json::as_f64).unwrap_or(0.0).to_radians() as f32,
            material: text(w, "kind").and_then(|k| water_of(&k)).unwrap_or(WATERS[0].1),
        })
        .collect();
    Ok(Shape { mesh, grounds, water })
}

/// The collision of a map, from the game's [`TEMPLATE`], what the mod says of it and its model.
pub fn make(template: &[u8], spec: &Json, model: &[u8]) -> R<Vec<u8>> {
    let shape = shape(spec, model)?;
    let materials: Vec<Material> = shape.grounds.iter().map(|g| GROUNDS[*g].1).collect();
    let mut p = compound::open(template)?;
    let speck = Mesh {
        vertices: vec![[0.0; 3], [0.0, 0.0, 0.02], [0.02, 0.0, 0.0]],
        triangles: vec![[0, 1, 2]],
        materials: vec![0],
    };
    for section in compound::SHAPES..compound::SHAPES + compound::shapes(&p) {
        for which in 0..compound::count(&p, section)? {
            if (section, which) == (compound::SHAPES, 0) {
                compound::swap(&mut p, section, which, &shape.mesh, Some(&materials))?;
            } else {
                compound::swap(&mut p, section, which, &speck, None)?;
            }
        }
    }
    compound::set_water(&mut p, &shape.water)?;
    compound::set_name(&mut p, &text(spec, "map").unwrap_or_default())?;
    Ok(p.to_bytes())
}

fn floats(v: Option<&Json>) -> V3 {
    let list = v.and_then(Json::as_array).unwrap_or_default();
    core::array::from_fn(|k| list.get(k).and_then(Json::as_f64).unwrap_or(0.0) as f32)
}

/// The model's triangles, those with no area left out, and the grounds they are of, each once.
fn mesh_of(model: &gltf::Model, usual: &str, named: &[(String, Json)]) -> R<(Mesh, Vec<usize>)> {
    let mut mesh = Mesh { vertices: model.vertices.iter().map(|v| v.position).collect(), ..Mesh::default() };
    let mut used: Vec<usize> = Vec::new();
    for part in &model.parts {
        let name = part.material.and_then(|m| model.materials.get(m as usize));
        let given = name.and_then(|n| named.iter().find(|(k, _)| k == n)).and_then(|(_, g)| g.as_str());
        let ground = given.unwrap_or(usual);
        if ground == NO_GROUND {
            continue;
        }
        let Some(of) = ground_of(ground) else { return bad(format!("\"{ground}\" is no ground")) };
        let tag = used.iter().position(|u| *u == of).unwrap_or_else(|| {
            used.push(of);
            used.len() - 1
        });
        let (from, to) = (part.first as usize, part.first as usize + part.count as usize);
        for t in model.indices[from..to].as_chunks::<3>().0 {
            let [a, b, c] = t.map(|i| model.vertices[i as usize].position);
            let (u, v): (V3, V3) = (core::array::from_fn(|k| b[k] - a[k]), core::array::from_fn(|k| c[k] - a[k]));
            let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
            if n.iter().map(|c| c * c).sum::<f32>() > NONE {
                mesh.triangles.push(*t);
                mesh.materials.push(tag as u16);
            }
        }
    }
    if mesh.triangles.is_empty() {
        return bad("the model has no ground");
    }
    Ok((mesh, used))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json;

    /// A model of two triangles, a floor and a wall, each of a material of its own.
    pub(crate) fn glb() -> Vec<u8> {
        let mut bin = Vec::new();
        for p in [[0.0f32, 0.0, 0.0], [0.0, 0.0, 10.0], [10.0, 0.0, 0.0], [0.0, 5.0, 0.0], [10.0, 5.0, 0.0]] {
            p.iter().for_each(|c| bin.extend_from_slice(&c.to_le_bytes()));
        }
        for i in [0u16, 1, 2, 0, 2, 4] {
            bin.extend_from_slice(&i.to_le_bytes());
        }
        let mut doc = r#"{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
            "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0},
                                     {"attributes":{"POSITION":0},"indices":2,"material":1}]}],
            "materials":[{"name":"Floor"},{"name":"Wall"}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":5,"type":"VEC3"},
                         {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},
                         {"bufferView":1,"byteOffset":6,"componentType":5123,"count":3,"type":"SCALAR"}],
            "bufferViews":[{"buffer":0,"byteLength":60},{"buffer":0,"byteOffset":60,"byteLength":12}],
            "buffers":[{"byteLength":72}]}"#
            .as_bytes()
            .to_vec();
        while !doc.len().is_multiple_of(4) {
            doc.push(b' ');
        }
        let total = 12 + 8 + doc.len() + 8 + bin.len();
        let mut out = b"glTF".to_vec();
        for v in [2u32, total as u32, doc.len() as u32, 0x4E4F_534A] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&doc);
        for v in [bin.len() as u32, 0x004E_4942] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&bin);
        out
    }

    #[test]
    fn a_model_is_made_a_maps_collision() {
        let template = compound::tests::small().to_bytes();
        let spec = br#"{"map": "M1_Cave", "ground": "stone", "materials": {"Wall": "vines"},
            "water": [{"top": [1, 2, 3], "size": [4, 5, 6], "kind": "lava"}]}"#;
        let made = make(&template, &json::parse(spec).unwrap(), &glb()).unwrap();
        let p = compound::open(&made).unwrap();
        // (the template's materials, then the model's two)
        assert_eq!(p.sections[5].len(), 5 * 16);
        assert_eq!(&p.sections[5][48..52], &7u32.to_le_bytes());
        assert_eq!(&p.sections[5][64..68], &2u32.to_le_bytes());
        assert_eq!(&p.sections[5][76..80], &CLIMB.to_le_bytes());
        assert_eq!(&p.sections[0][0xCA20..0xCA28], b"M1_Cave\0");
        assert_eq!(&p.sections[13][0x30..0x34], &31u32.to_le_bytes());
        let none = br#"{"map": "M", "materials": {"Floor": "none", "Wall": "none"}}"#;
        let said = make(&template, &json::parse(none).unwrap(), &glb()).unwrap_err();
        assert_eq!(said.0, "the model has no ground");
        let typo = br#"{"map": "M", "materials": {"Wal": "stone"}}"#;
        let said = make(&template, &json::parse(typo).unwrap(), &glb()).unwrap_err();
        assert_eq!(said.0, "the model has no material \"Wal\" (its materials: Floor, Wall)");
        assert!(make(b"nope", &json::parse(b"{}").unwrap(), &glb()).is_err());
        assert!(make(&template, &json::parse(b"{}").unwrap(), b"nope").is_err());
    }
}
