//! Guest registers passed between lifted functions in machine registers ([`crate::Options::reg_calls`]).
//!
//! Every lifted function is `void f_<entry>(Ctx *)`, its guest state in the context between functions: a call spills
//! what may differ from it and reloads what it reads after. With register calls each function also has a body
//! `f_<entry>.r`, of LLVM's `preserve_none` convention (every machine register free for arguments, none kept across
//! the call, which the guest's own convention already decides), taking [`ARGS`] as arguments besides the context and
//! returning [`RETS`]; `f_<entry>` stays, a thunk that loads [`ARGS`] from the context, calls the body and stores
//! [`RETS`] back, for everything that calls through the context: indirect calls, the host, the sites, the function
//! table. A direct call or tail call of a lifted function calls its body: the arguments are not spilled, the values
//! returned not reloaded. A function whose code is not a body of its own (a wrapper, a split function's trampoline)
//! gets an adapter `f_<entry>.r` that goes the other way.
//!
//! What stays exact: a caller writes to the context before a call what it would today, so a body's arguments come as
//! the context holds them (it loads none); the body writes back at its exits what it changed but [`RETS`], which come
//! back as the call's value, newer than the context. What a body saves: the loads of its arguments, and its caller's
//! reloads of X0 and X1 (and the stores of them before a return).

use mir::Loc;

/// The locations passed as a body's arguments: the argument registers X0 to X8 (X8: the result's address), SP and
/// the link register X30; with the context, twelve: what `preserve_none` passes in registers on x86-64.
pub const ARGS: [Loc; 11] = [
    Loc::X(0),
    Loc::X(1),
    Loc::X(2),
    Loc::X(3),
    Loc::X(4),
    Loc::X(5),
    Loc::X(6),
    Loc::X(7),
    Loc::X(8),
    Loc::Sp,
    Loc::X(30),
];

/// The locations a body returns: X0 and X1, the guest's integer results (two: what x86-64 returns in registers).
pub const RETS: [Loc; 2] = [Loc::X(0), Loc::X(1)];

/// The LLVM type a body returns.
pub const RET_TYPE: &str = "{ i64, i64 }";

/// A body's symbol: `<symbol>.r`.
pub fn body(symbol: &str) -> String {
    format!("{symbol}.r")
}

/// A body's parameter list's types (for a declaration).
pub fn param_types() -> String {
    std::iter::once("ptr nocapture").chain(ARGS.iter().map(|_| "i64")).collect::<Vec<_>>().join(", ")
}

/// A body's declaration.
pub fn declaration(symbol: &str) -> String {
    format!("declare preserve_nonecc {RET_TYPE} @{}({})", body(symbol), param_types())
}
