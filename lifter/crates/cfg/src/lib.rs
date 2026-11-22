//! Discovery: the game's functions and their control flow, found from the image (a64-kit's model, as the old lifter
//! finds them, with nx2's fixes): a function is an entry and every instruction reachable from it without crossing
//! another entry; a BR's jump table is recovered from the code before it; PLT stubs are seen through; a setjmp's
//! return addresses are entries of their own.
//!
//! The result is a [`plan::Plan`], so the new lifter's discovery and the old one's compare part by part
//! ([`plan::compare`]).
//!
//! ```no_run
//! # fn main() -> Result<(), Box<dyn std::error::Error>> {
//! let image = image::Image::load("work/sa/image".as_ref())?;
//! let found = cfg::discover(&image, cfg::entries::inputs(&image)?);
//! println!("{} functions", found.functions.len());
//! # Ok(()) }
//! ```

mod classify;
pub mod entries;
pub mod module;
mod table;
mod walk;

pub use classify::Kind;
pub use walk::{Discovery, Inputs, Stats};

/// The plan of a whole discovery of `image` from `inputs` (its image path left empty: the caller knows it).
pub fn discover(image: &image::Image, inputs: Inputs) -> plan::Plan {
    let mut d = Discovery::new(image, inputs);
    d.run();
    d.plan(std::path::Path::new(""))
}
