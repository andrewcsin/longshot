# @oxc-project/runtime 0.157.0 (one helper)

oxc's runtime helpers, the module a feature newer than ES2023 imports once oxc lowers it: of npm's
`@oxc-project/runtime` **0.157.0** (the release of `third_party/oxc`'s oxc and of the fake game's oxc-transform),
MIT (`LICENSE`), the one helper the game provides, unmodified: `src/helpers/esm/usingCtx.js`, what `using` and
`await using` declarations compile to (`import _usingCtx from "@oxc-project/runtime/helpers/usingCtx"`).

The game serves it as the module `@oxc-project/runtime/helpers/usingCtx` (host/modapi/ts.c embeds the file, runtime.c
resolves the name), and the fake game the same file from the same npm release (`@longshot/mod-tools`' dependency). A
module that needs any other helper is refused by both compilers, naming it (`host/ts/src/lib.rs` HELPERS,
`assets/modding/packages/mod-tools/lib/compile.js` OXC_HELPERS): add its file here and its name to both lists to provide it.

upstream: https://registry.npmjs.org/@oxc-project/runtime/-/runtime-0.157.0.tgz
upstream-sha256: d7aa21befa1a38318c93c16e069fddb9329d58d79cad58e4771f20b311dad3f7
upstream-root: package

tree-sha256: f347fdb4168396b241e0048e08ea43965a19bf86919bfb34bee0df3dc9b20ac8
