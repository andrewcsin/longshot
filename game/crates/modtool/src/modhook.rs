//! The builder's channel's mod operations: [`serve`] answers what the game asks (#2286's hook), with the same code
//! the CLI's commands run ([`crate::ops`]).

use serde_json::Value;

use crate::cx::BuilderCx;
use crate::ops::{Caller, Event, Op, OpError};

/// Answers one request the game sent over the builder's channel: `op` and `args` as the line carried them, `id` its
/// request id. Events (progress) go to `events` as it runs. The result is the reply's `result`, or its error; an op
/// this layer does not know is `unknown_op`, arguments it does not take `bad_args`.
pub fn serve(id: u64, op: &str, args: Value, cx: &BuilderCx<'_>, events: &dyn Fn(Event)) -> Result<Value, OpError> {
    let request = serde_json::json!({ "op": op, "args": args });
    let op: Op = serde_json::from_value(request).map_err(|e| {
        if e.to_string().starts_with("unknown variant") {
            OpError::new("unknown_op", format!("no op {op}"))
        } else {
            OpError::new("bad_args", format!("{op}: {e}"))
        }
    })?;
    perform(Caller::Game, id, op, cx, events)
}

/// Performs an operation for `caller`: the one path the channel and the CLI share.
pub fn perform(caller: Caller, id: u64, op: Op, cx: &BuilderCx<'_>, events: &dyn Fn(Event)) -> Result<Value, OpError> {
    let _ = (caller, id, cx, events);
    match op {
        Op::SetMods(_)
        | Op::Sources(_)
        | Op::Search(_)
        | Op::Install(_)
        | Op::Update(_)
        | Op::Remove(_)
        | Op::RequestTrust(_) => Err(OpError::new("mod_tooling_missing", "not built yet")),
    }
}
