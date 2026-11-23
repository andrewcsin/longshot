//! The services: one module per namespace of the schema, each implementing its generated `<Namespace>Api` trait,
//! and the set of them, [`Services`], which implements `bindings::ApiServices`.

/// Every service, with its per-mod state. Owned by the runtime, on the main thread.
#[derive(Default)]
pub struct Services {}

/// The API as one mod sees it: the services, the mod's grants and its journal. A native mod's `ModCx` lends it.
pub struct ModApi {}
