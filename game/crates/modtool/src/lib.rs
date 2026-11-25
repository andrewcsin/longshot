//! `Longshot.exe mod <command>`: every mod tool, in the builder, on the game's own crates. Node is never needed to
//! make, test, pack or install a mod.
//!
//! The builder parses its own flags (`--profile`, `--output`, `--cache`) and hands the rest to [`run`] with its
//! context ([`BuilderCx`]). Each command is a module of `cmd`; they share:
//!
//! - [`args`]: a command's own arguments;
//! - [`out`]: what it says, lines or one JSON document (`--output json`, for the launcher);
//! - [`files`] and [`hash`]: a mod's shipped files and their content hash, the one hash the store, a repo's
//!   release and a package agree on.
//!
//! One implementation of each part: the manifest is `api`'s, TypeScript is `script`'s (oxc, as the game compiles
//! it), formatting `mod-format`'s, packages and assets `content`'s.

mod anim;
mod apitypes;
pub mod args;
mod cmd;
pub mod cx;
pub mod error;
pub mod files;
mod gamedata;
mod handle;
pub mod hash;
pub mod import;
mod lint;
pub mod media;
mod moddir;
pub mod modhook;
pub mod net;
pub mod ops;
pub mod out;
pub mod profile;
pub mod repo;
mod report;
mod scan;
pub mod service;
pub mod sources;
pub mod testing_game;
mod zip;

use std::ffi::OsString;
use std::process::ExitCode;

pub use cx::{BuilderCx, Confirmation, OutputMode, PlayRequest};
pub use error::Error;
use out::Out;

/// `mod help`'s text.
pub const USAGE: &str = "usage: Longshot.exe [--profile DIR] [--output text|json] [--cache DIR] mod <command> [options]

  Making a mod:
    init [folder] [--id OWNER.NAME]     a new mod: manifest, src/main.ts, tsconfig.json, the API types
    types [folder]                      the API types (types/longshot.d.ts) refreshed
    check [folder] [--types]            manifest, TypeScript, lint, sites, assets, permissions (--types: tsgo too)
    format [folder] [--check]           the sources formatted with oxc's formatter
    test [folder] [--filter TEXT] [--echo]
                                        the mod's tests, headless, in the game's engine over a fake game
    run [folder] [-- game arguments]    play the profile with this mod linked in (dev mode), reloaded on change
    vendor [folder] [--condition NAME]  the npm packages it imports copied into vendor/
    pack [folder] [--out FILE]          an .lsmod of the mod
    anim <file.gltf> [--out FILE] [--fps 30] [--loop] [--name NAME]
                                        a glTF's animations as an animation file the game reads
    publish [folder] [--git] [--url URL] [--repo DIR --key FILE [--name NAME]]
                                        the release: check, pack (or pin the commit), the repo entry; with --repo
                                        added to a static repo's longshot-repo.json and signed
    publish --new-key FILE              an Ed25519 key pair for your repo (the public key printed)
    data [--out FILE] [--json] [--lists a,b] [--language L]
                                        the game data reference, from your own game (never share it)

  Mod sources and the store:
    source add <url> | list | remove <url> | refresh
    install <id> [--version V] [--source URL]
    update [id]
    remove <id>
    show <id>[@version]                 a version in the store: its files, source, hash and dates
    serve                               the mod operations as JSON lines on stdin and stdout (for a launcher)
    source add <url> [--path DIR] [--follow-branch] [--accept-key KEY] [--yes]
                                        a source: a git repository (a repo, or one mod), a longshot-repo.json or
                                        an .lsmod (https://); what it is is shown, --yes adds it
    source list [--refresh] | remove <url> | refresh | order <url>...
    search [words] [--tag T] [--sort relevance|name|updated] [--page N] [--per-page N] [--source URL]
    details <id> [--source URL]         a mod's releases, readme, licences, vendored packages
    installed                           the profile's mods, with their updates
    install <id> [--version V] [--source URL] [--sha256 HASH]
    update [id] [--refresh]             one mod, or every mod with an update
    remove <id> [--all-profiles]
    add <file.lsmod | folder>           a mod of your own, copied into the profile's mods/
    import <folder>                     emulator mods (romfs, exefs) converted into the profile's mods/
    gc [--dry-run]                      the store's versions no profile uses, removed

  folder: the mod's folder, with mod.json (default: here).";

/// Runs `mod <args>`: the command named first, with the rest. What it says goes to stdout (one JSON document with
/// `--output json`), a failure also to stderr; the exit status is 0, 1 (a failure), 2 (a usage error) or 77 (a tool
/// it needs is not installed).
pub fn run(args: &[OsString], cx: &BuilderCx<'_>) -> ExitCode {
    let mut out = Out::stdout(cx.output);
    let (command, rest) = match args.split_first() {
        Some((c, rest)) => (c.to_string_lossy().into_owned(), rest),
        None => (String::from("help"), &[][..]),
    };
    let outcome = dispatch(&command, rest, cx, &mut out);
    let code = match &outcome {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => e.exit_code(),
    };
    out.finish(&command, &outcome);
    code
}

fn dispatch(command: &str, rest: &[OsString], cx: &BuilderCx<'_>, out: &mut Out) -> error::Result<()> {
    use cmd::install::Op;
    match command {
        "help" | "--help" | "-h" => {
            out.line(USAGE);
            Ok(())
        }
        "init" => cmd::init::run(rest, cx, out),
        "types" => cmd::types::run(rest, cx, out),
        "check" => cmd::check::run(rest, cx, out),
        "format" => cmd::format::run(rest, cx, out),
        "test" => cmd::test::run(rest, cx, out),
        "run" => cmd::run::run(rest, cx, out),
        "vendor" => cmd::vendor::run(rest, cx, out),
        "pack" => cmd::pack::run(rest, cx, out),
        "anim" => cmd::anim::run(rest, cx, out),
        "publish" => cmd::publish::run(rest, cx, out),
        "data" => cmd::data::run(rest, cx, out),
        "serve" => cmd::serve::run(rest, cx, out),
        "source" => cmd::source::run(rest, cx, out),
        "show" => cmd::show::run(rest, cx, out),
        "install" => cmd::install::run(Op::Install, rest, cx, out),
        "update" => cmd::install::run(Op::Update, rest, cx, out),
        "remove" => cmd::install::run(Op::Remove, rest, cx, out),
        "search" => cmd::install::run(Op::Search, rest, cx, out),
        "details" => cmd::install::run(Op::Details, rest, cx, out),
        "installed" => cmd::install::run(Op::Installed, rest, cx, out),
        "add" => cmd::install::run(Op::Add, rest, cx, out),
        "import" => cmd::install::run(Op::Import, rest, cx, out),
        "gc" => cmd::install::run(Op::Gc, rest, cx, out),
        other => Err(Error::Usage(format!("no command {other} (mod help lists them)"))),
    }
}

#[cfg(test)]
pub(crate) mod testing;
