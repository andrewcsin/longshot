# mod-manifest

A mod folder's manifest file, found and read: `mod.toml` (the preferred one) or `mod.json` (still taken), exactly one
of them, read as the same JSON value. It owns the two file names, the rule that a folder has one manifest (both files
is an error naming both), the TOML-to-JSON reading and the `#:schema` first line of a `mod.toml`. What the fields mean
is the game's reader's (`api::manifest`), not this crate's (docs/modding/manifest.md).

## Main parts

- `Format` (`Toml`, `Json`), `TOML`, `JSON`, `NAMES`, `is_name`: the two files.
- `choose`, `find`, `has`: which manifest a folder (or an archive's root, through `choose`) has; `FindError::Both`.
- `to_json`, `to_value`, `SyntaxError`: a manifest's text as JSON (a `mod.json`'s as it is).
- `read`, `File`, `ReadError`: a folder's manifest read, at most a size.
- `SCHEMA_URL`, `SCHEMA_LINE`: the JSON Schema a manifest names.

## Used by / uses

Used by `api` (re-exported as `api::manifest::file`: the loader, the broker's readers in `longshot-game`, modtool),
`content` (a package's manifest), `schema` (the system mods' folders) and the builder's `game-files`. Uses no other
crate of ours.

## Tests

```
cargo test -p mod-manifest
```

Its unit tests read a `mod.toml` and its `mod.json` twin into one value, and refuse both files at once, a bad syntax and
what TOML has and JSON has not.
