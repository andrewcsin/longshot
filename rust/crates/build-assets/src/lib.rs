//! The finish stage's files: what the game folder holds beside the compiled game, made from the player's romfs and
//! the repository's assets.
//!
//! - [`texts`]: the text that names the console, reworded for a PC in every language (`texts/`);
//! - [`pipelines`]: the pipeline state list a release ships (`longshot_pipeline_states_shipped.bin`);
//! - [`census`]: every shader program of the game, for the first start's precompile (`longshot_shaders.bin`).
//!
//! Each output is cached by exactly what it is made from ([`cache`]).

pub mod cache;
pub mod census;
pub mod font;
pub mod icon;
pub mod pipelines;
pub mod prompts;
pub mod raster;
pub mod romfs;
pub mod sarc;
pub mod texts;
pub mod zs;
