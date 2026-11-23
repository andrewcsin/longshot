//! The layout of camera: nothing of the game's is read here.
//!
//! The camera service ([`crate::camera`]) is handed what it records by the sites that already sit on the game's
//! camera: the free camera's view site (camera zero's view, after the game's own camera update) gives its eye, target
//! and view matrix, and the field of view's lens site gives the projection's vertical angle. It reads no address and
//! no field itself.
