//! Where Link can go on a map's collision, as near as a grid says: what a mod's content in the map is checked against as its
//! collision is made ([`crate::plan::Content::ground_notes`]). An estimate, for a line in the log: the game's own rules (a
//! slope's grip, a jump's length, what he may climb) are its own.
//!
//! The ground is cells of half a metre (more for a large map), each with the floors over its middle. From a floor he goes to
//! one of the eight cells beside it: up a ledge of at most [`CLIMB`], down any fall that ends on a floor, up a ladder's cells
//! to its top, unless a wall is in the way at his chest.

use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};

use super::{GROUNDS, Shape, V3};

/// The smallest cell, in metres, and how many a side there are at most.
const CELL: f32 = 0.5;
const SIDE: f32 = 2048.0;
/// The steepest a floor is: its up part.
const FLOOR: f32 = 0.5;
/// The highest ledge climbed, and the highest step that is none, in metres.
const CLIMB: f32 = 2.2;
const STEP: f32 = 0.6;
/// How high his chest is.
const CHEST: f32 = 0.9;
/// Floors nearer each other than this are one.
const SAME: f32 = 0.05;
/// Cells a ground has, at most: a larger one is not walked.
const CELLS: usize = 6 << 20;

type Cell = (i32, i32);
/// A floor of a cell: the cell, and its place in the cell's list.
pub type At = (Cell, usize);

/// A map's ground in cells.
pub struct Ground {
    cell: f32,
    floors: HashMap<Cell, Vec<f32>>,
    /// The steep triangles over each cell.
    walls: HashMap<Cell, Vec<u32>>,
    /// The top of what is climbed over each cell.
    ladders: HashMap<Cell, f32>,
    steep: Vec<[V3; 3]>,
}

fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

fn sub(a: V3, b: V3) -> V3 {
    core::array::from_fn(|k| a[k] - b[k])
}

fn dot(a: V3, b: V3) -> f32 {
    (0..3).map(|k| a[k] * b[k]).sum()
}

/// A triangle's height over a point of the plan, when it is over it.
fn height(t: &[V3; 3], x: f32, z: f32) -> Option<f32> {
    let side = |a: V3, b: V3| (b[0] - a[0]) * (z - a[2]) - (b[2] - a[2]) * (x - a[0]);
    let s = [side(t[0], t[1]), side(t[1], t[2]), side(t[2], t[0])];
    let area = s[0] + s[1] + s[2];
    if area == 0.0 || !(s.iter().all(|v| *v >= 0.0) || s.iter().all(|v| *v <= 0.0)) {
        return None;
    }
    Some((s[1] * t[0][1] + s[2] * t[1][1] + s[0] * t[2][1]) / area)
}

/// Whether the way from `a` to `b` meets a triangle.
fn meets(t: &[V3; 3], a: V3, b: V3) -> bool {
    let (d, e1, e2) = (sub(b, a), sub(t[1], t[0]), sub(t[2], t[0]));
    let p = cross(d, e2);
    let det = dot(e1, p);
    if det.abs() < 1e-9 {
        return false;
    }
    let s = sub(a, t[0]);
    let u = dot(s, p) / det;
    let q = cross(s, e1);
    let v = dot(d, q) / det;
    let k = dot(e2, q) / det;
    u >= 0.0 && v >= 0.0 && u + v <= 1.0 && (0.0..=1.0).contains(&k)
}

impl Ground {
    /// The ground of a shape; `None` for one too large to walk here.
    #[must_use]
    pub fn new(shape: &Shape) -> Option<Ground> {
        let m = &shape.mesh;
        let (mut lo, mut hi) = ([f32::MAX; 2], [f32::MIN; 2]);
        for v in m.triangles.iter().flatten().map(|&i| m.vertices[i as usize]) {
            for (k, c) in [v[0], v[2]].into_iter().enumerate() {
                lo[k] = lo[k].min(c);
                hi[k] = hi[k].max(c);
            }
        }
        let cell = CELL.max((hi[0] - lo[0]).max(hi[1] - lo[1]) / SIDE);
        let mut g =
            Ground { cell, floors: HashMap::new(), walls: HashMap::new(), ladders: HashMap::new(), steep: Vec::new() };
        let mut cells = 0usize;
        for (t, &mat) in m.triangles.iter().zip(&m.materials) {
            let t = t.map(|i| m.vertices[i as usize]);
            let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
            let up = n[1] / dot(n, n).sqrt().max(1e-12);
            let climbed =
                shape.grounds.get(usize::from(mat)).is_some_and(|&g| matches!(GROUNDS[g].0, "ladder" | "vines"));
            let ((x0, z0), (x1, z1)) = g.span(&t);
            cells = cells.saturating_add((x1 - x0 + 1) as usize * (z1 - z0 + 1) as usize);
            if cells > CELLS {
                return None;
            }
            let top = t[0][1].max(t[1][1]).max(t[2][1]);
            if up < FLOOR && !climbed {
                g.steep.push(t);
            }
            for x in x0..=x1 {
                for z in z0..=z1 {
                    if climbed {
                        let l = g.ladders.entry((x, z)).or_insert(top);
                        *l = l.max(top);
                    } else if up < FLOOR {
                        g.walls.entry((x, z)).or_default().push(g.steep.len() as u32 - 1);
                    } else if let Some(h) = height(&t, g.middle(x), g.middle(z)) {
                        g.floor((x, z), h);
                    }
                }
            }
        }
        // (water is swum on: a floor at its top)
        for w in &shape.water {
            let reach = (w.size[0].hypot(w.size[2]) / 2.0 / cell).min(SIDE) as i32 + 1;
            let (cx, cz) = g.of(w.top[0], w.top[2]);
            let (s, c) = w.turn.sin_cos();
            for x in cx - reach..=cx + reach {
                for z in cz - reach..=cz + reach {
                    let (dx, dz) = (g.middle(x) - w.top[0], g.middle(z) - w.top[2]);
                    let (lx, lz) = (dx * c - dz * s, dx * s + dz * c);
                    if lx.abs() <= w.size[0] / 2.0 && lz.abs() <= w.size[2] / 2.0 {
                        g.floor((x, z), w.top[1]);
                    }
                }
            }
        }
        for list in g.floors.values_mut() {
            list.sort_by(f32::total_cmp);
            list.dedup_by(|a, b| *a - *b < SAME);
        }
        Some(g)
    }

    fn floor(&mut self, cell: Cell, h: f32) {
        self.floors.entry(cell).or_default().push(h);
    }

    fn of(&self, x: f32, z: f32) -> Cell {
        ((x / self.cell).floor() as i32, (z / self.cell).floor() as i32)
    }

    fn middle(&self, k: i32) -> f32 {
        (k as f32 + 0.5) * self.cell
    }

    /// The cells a triangle's box is over.
    fn span(&self, t: &[V3; 3]) -> (Cell, Cell) {
        let least = |k: usize| t[0][k].min(t[1][k]).min(t[2][k]);
        let most = |k: usize| t[0][k].max(t[1][k]).max(t[2][k]);
        (self.of(least(0), least(2)), self.of(most(0), most(2)))
    }

    /// Where a floor is.
    #[must_use]
    pub fn place(&self, (cell, k): At) -> V3 {
        let h = self.floors.get(&cell).and_then(|f| f.get(k)).copied().unwrap_or(0.0);
        [self.middle(cell.0), h, self.middle(cell.1)]
    }

    /// The floor under a point (one a little over it counts), and how far down it is.
    #[must_use]
    pub fn under(&self, p: V3) -> Option<(At, f32)> {
        let at = self.of(p[0], p[2]);
        let near = (-1..=1).flat_map(|x| (-1..=1).map(move |z| (at.0 + x, at.1 + z)));
        // (its own cell first: one at an edge has its neighbours')
        let cells = std::iter::once(at).chain(near);
        cells.into_iter().find_map(|c| {
            let floors = self.floors.get(&c)?;
            let k = floors.iter().rposition(|h| *h <= p[1] + STEP)?;
            Some(((c, k), (p[1] - floors[k]).max(0.0)))
        })
    }

    /// Whether a wall is between two places at a height over the first.
    fn wall(&self, a: Cell, b: Cell, h: f32) -> bool {
        let from = [self.middle(a.0), h, self.middle(a.1)];
        let to = [self.middle(b.0), h, self.middle(b.1)];
        [a, b].iter().filter_map(|c| self.walls.get(c)).flatten().any(|&w| meets(&self.steep[w as usize], from, to))
    }

    /// Where he can go from these floors: every floor reached, and the places he walks off with no floor below.
    #[must_use]
    pub fn walked(&self, from: &[At]) -> (HashSet<At>, Vec<V3>) {
        let mut seen: HashSet<At> = from.iter().copied().collect();
        let mut todo: VecDeque<At> = from.iter().copied().collect();
        let mut off = BTreeMap::new();
        while let Some(at) = todo.pop_front() {
            let (cell, _) = at;
            let h = self.place(at)[1];
            for (dx, dz) in [(1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1)] {
                let to = (cell.0 + dx, cell.1 + dz);
                let floors = self.floors.get(&to).map_or(&[][..], Vec::as_slice);
                let wall = self.wall(cell, to, h + CHEST);
                // (a ladder or ivy of either cell is climbed to its top)
                let ladder = [cell, to].iter().filter_map(|c| self.ladders.get(c)).copied().fold(f32::MIN, f32::max);
                let reach = (h + CLIMB).max(ladder + STEP);
                let below = floors.iter().rposition(|g| *g <= h + STEP);
                for (k, g) in floors.iter().enumerate() {
                    let climbed = *g > h + STEP && *g <= reach;
                    let walked = Some(k) == below && !wall;
                    if (climbed || walked) && seen.insert((to, k)) {
                        todo.push_back((to, k));
                    }
                }
                let side = dx == 0 || dz == 0;
                if side && below.is_none() && !wall && !floors.iter().any(|g| *g <= reach) {
                    // (one for each 4 m: an edge is many)
                    let p = self.place(at);
                    off.entry(((p[0] / 4.0).floor() as i32, (p[2] / 4.0).floor() as i32)).or_insert(p);
                }
            }
        }
        (seen, off.into_values().collect())
    }
}

#[cfg(test)]
mod tests {
    use super::super::WaterBox;
    use super::super::mesh::Mesh;
    use super::*;

    /// A floor from a corner to another at a height.
    fn floor(m: &mut Mesh, a: [f32; 2], b: [f32; 2], h: f32) {
        let k = m.vertices.len() as u32;
        m.vertices.extend([[a[0], h, a[1]], [a[0], h, b[1]], [b[0], h, b[1]], [b[0], h, a[1]]]);
        m.triangles.extend([[k, k + 1, k + 2], [k, k + 2, k + 3]]);
        m.materials.extend([0, 0]);
    }

    /// A wall along z at an x, of a material.
    fn wall(m: &mut Mesh, x: f32, z: [f32; 2], h: [f32; 2], mat: u16) {
        let k = m.vertices.len() as u32;
        m.vertices.extend([[x, h[0], z[0]], [x, h[0], z[1]], [x, h[1], z[1]], [x, h[1], z[0]]]);
        m.triangles.extend([[k, k + 1, k + 2], [k, k + 2, k + 3]]);
        m.materials.extend([mat, mat]);
    }

    fn shape(mesh: Mesh) -> Shape {
        Shape { mesh, grounds: vec![0, super::super::ground_of("ladder").unwrap()], water: Vec::new() }
    }

    fn reaches(g: &Ground, from: V3, to: V3) -> bool {
        let start = g.under(from).unwrap().0;
        g.walked(&[start]).0.contains(&g.under(to).unwrap().0)
    }

    #[test]
    fn floors_ledges_and_walls() {
        let mut m = Mesh::default();
        floor(&mut m, [0.0, 0.0], [10.0, 10.0], 0.0);
        floor(&mut m, [10.0, 0.0], [20.0, 10.0], 2.0);
        wall(&mut m, 10.0, [0.0, 10.0], [0.0, 2.0], 0);
        floor(&mut m, [20.0, 0.0], [30.0, 10.0], 6.0);
        wall(&mut m, 20.0, [0.0, 10.0], [2.0, 6.0], 0);
        let g = Ground::new(&shape(m.clone())).unwrap();
        let (low, mid, high) = ([5.0, 0.0, 5.0], [15.0, 2.0, 5.0], [25.0, 6.0, 5.0]);
        assert!(reaches(&g, low, mid), "a ledge of two metres is climbed");
        assert!(!reaches(&g, mid, high), "one of four is not");
        assert!(reaches(&g, high, low), "and down is a fall");
        // a ladder on it
        wall(&mut m, 19.9, [4.0, 6.0], [2.0, 6.0], 1);
        let g = Ground::new(&shape(m)).unwrap();
        assert!(reaches(&g, low, high));
    }

    #[test]
    fn a_wall_is_in_the_way_until_there_is_a_gap_in_it() {
        let mut m = Mesh::default();
        floor(&mut m, [0.0, 0.0], [20.0, 10.0], 0.0);
        wall(&mut m, 10.1, [-1.0, 11.0], [0.0, 5.0], 0);
        let g = Ground::new(&shape(m)).unwrap();
        assert!(!reaches(&g, [5.0, 0.0, 5.0], [15.0, 0.0, 5.0]));
        let mut m = Mesh::default();
        floor(&mut m, [0.0, 0.0], [20.0, 10.0], 0.0);
        wall(&mut m, 10.1, [-1.0, 7.0], [0.0, 5.0], 0);
        let g = Ground::new(&shape(m)).unwrap();
        assert!(reaches(&g, [5.0, 0.0, 5.0], [15.0, 0.0, 5.0]));
    }

    #[test]
    fn what_is_under_and_what_is_walked_off() {
        let mut m = Mesh::default();
        floor(&mut m, [0.0, 0.0], [10.0, 10.0], 1.0);
        let mut s = shape(m);
        let g = Ground::new(&s).unwrap();
        assert!((g.under([5.0, 3.0, 5.0]).unwrap().1 - 2.0).abs() < 1e-3);
        assert!(g.under([5.0, 0.0, 5.0]).is_none(), "the floor is over it");
        assert!(g.under([40.0, 3.0, 5.0]).is_none());
        let off = g.walked(&[g.under([5.0, 1.0, 5.0]).unwrap().0]).1;
        assert!(off.len() >= 8 && off.len() <= 16, "its four edges: {}", off.len());
        // water about it
        s.water.push(WaterBox { top: [5.0, 0.0, 5.0], size: [200.0, 5.0, 200.0], turn: 0.0, material: 28 });
        let g = Ground::new(&s).unwrap();
        let (seen, off) = g.walked(&[g.under([5.0, 1.0, 5.0]).unwrap().0]);
        assert!(seen.len() > 100_000, "it is swum in");
        assert!(off.iter().all(|p| p[0].abs() > 90.0 || p[2].abs() > 90.0), "only its own edges are walked off");
    }
}
