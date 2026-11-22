# oxc 0.157.0 and its crates

The crates the game's TypeScript compiler is built from (`host/ts`, `scripts/longshot_ts.py`): oxc's parser, semantic
analysis, transformer and code generator, **oxc 0.157.0** (<https://github.com/oxc-project/oxc>, the `crates_v0.157.0`
tag, released 2026-11-02), and every crate they need, as `cargo vendor --versioned-dirs` wrote them from `host/ts/Cargo.lock`
(Rust 1.99.1's cargo): `vendor/<name>-<version>/`, each the files of crates.io's `<name>-<version>.crate`, unmodified, with
the `.cargo-checksum.json` cargo vendor adds (the `.crate`'s SHA-256 as `package`, each file's). The build reads them
alone, offline (`--locked --offline`): nothing is downloaded but the pinned Rust.

The crate set is what oxc needs with default features off (`host/ts/Cargo.toml`): TypeScript and JSX, the source map,
and the regular expressions' parser oxc-transform's parser has too. One pin moved within its range: textwrap 0.16.2, not
0.16.4, which oxc_diagnostics' `^0.16.2` allows: 0.16.4 breaks lines with ICU4X, 23 more crates and 36 MB of data the
compiler never uses (an error message is never wrapped here). Crates for other systems (wasm-bindgen, js-sys) are in the
lock because cargo vendors every system's; they are not compiled for Windows or Linux.

upstream-crates: host/ts/Cargo.lock
upstream-crates-dir: vendor

**Licences.** All permissive and compatible with Longshot's GPL-3.0-or-later: MIT, Apache-2.0 (or either), and a few
others, each a crate's own `license` field below, with its licence files in its folder where the crate ships them. Not
MIT or Apache-2.0: hmac-sha1-compact (ISC), oxc_sourcemap (BSD-3-Clause), unicode-ident and unicode-id-start (their tables
also Unicode-3.0), self_cell (Apache-2.0 OR GPL-2.0-only: taken as Apache-2.0), unicode-linebreak (Apache-2.0 alone). The
oxc crates and oxc-browserslist, base64-simd and vsimd ship no licence file: their repositories' MIT licences are in
`licenses/` (local files: oxc's `LICENSE` at the `crates_v0.157.0` tag, oxc-browserslist's at `oxc-browserslist-v5.0.1`,
Nugine/simd's at `v0.8.0`). The AppImage and the Builder carry this note and those files with the library.

local: licenses/oxc.LICENSE
local: licenses/oxc-browserslist.LICENSE
local: licenses/nugine-simd.LICENSE
local: .gitignore
local: .gitattributes

**A newer oxc.** Change the seven `=0.157.0` pins in `host/ts/Cargo.toml` (and `VERSION` in `host/ts/src/lib.rs`, and
oxc-transform's pin in `assets/modding/packages/mod-tools/package.json` to the same release), then in `host/ts`:
`cargo update -p oxc_transformer` (keeping textwrap at 0.16.2 while oxc_diagnostics allows it), `rm -rf
../../third_party/oxc/vendor && cargo vendor --versioned-dirs --locked ../../third_party/oxc/vendor`, write this table
again, run `python -I scripts/check_third_party.py --update oxc` and `--upstream oxc`, and `python -I
tests/test_modapi_ts.py`, which checks the game's compiler and oxc-transform give the same bytes.

| crate | version | licence | .crate sha256 |
|---|---|---|---|
| adler2 | 2.0.1 | 0BSD OR MIT OR Apache-2.0 | `320119579fcad9c21884f5c4861d16174d0e06250625266f50fe6898340abefa` |
| allocator-api2 | 0.2.21 | MIT OR Apache-2.0 | `683d7910e743518b0e34f1186f92494becacb047c7b6bf616c96772180fef923` |
| autocfg | 1.5.1 | Apache-2.0 OR MIT | `f2032f911046de80f0a198e0901378627c33f59ea0ac00e363d481118bd70a53` |
| base64 | 0.23.1 | MIT OR Apache-2.0 | `ac07cdecf99051d9a5238b80f35af32cdeba5b336e55d957b318b50137e18da5` |
| base64-simd | 0.8.0 | MIT | `339abbe78e73178762e23bea9dfd08e697eb3f3301cd4be981c0f78ba5859195` |
| bitflags | 2.13.2 | MIT OR Apache-2.0 | `3ded4057c258ba199e2d26386d3af3780957ecaee6c4ef4041c6b4b8b97c0b06` |
| bumpalo | 3.20.4 | MIT OR Apache-2.0 | `87a0cf66fd1eb2fb7b822cb78370d82303750809bc6ba855f3f58e517d3238db` |
| bytecount | 0.6.9 | Apache-2.0/MIT | `175812e0be2bccb6abe50bb8d566126198344f707e304f45c648fd8f2cc0365e` |
| castaway | 0.2.4 | MIT | `dec551ab6e7578819132c713a93c022a05d60159dc86e7a7050223577484c55a` |
| cfg-if | 1.0.5 | MIT OR Apache-2.0 | `4e7648175b45a9a48536d676f68d918270699102aa8dab5496df06904c914600` |
| cobs | 0.3.0 | MIT OR Apache-2.0 | `0fa961b519f0b462e3a3b4a34b64d119eeaca1d59af726fe450bbba07a9fc0a1` |
| compact_str | 0.10.0 | MIT | `79fcda08c33bb58b97008b2cdada6622500e949e060f5913361763121abd2416` |
| cow-utils | 0.1.3 | MIT | `417bef24afe1460300965a25ff4a24b8b45ad011948302ec221e8a0a81eb2c79` |
| either | 1.19.0 | MIT OR Apache-2.0 | `0e9c71c2167ca323c882b99918929403426e2373ea17242ff5653e0d5e1058be` |
| embedded-io | 0.4.0 | MIT OR Apache-2.0 | `ef1a6892d9eef45c8fa6b9e0086428a2cca8491aca8f787c534a3d6d0bcb3ced` |
| embedded-io | 0.6.1 | MIT OR Apache-2.0 | `edd0f118536f44f5ccd48bcb8b111bdc3de888b58c74639dfb034a357d0f206d` |
| equivalent | 1.0.3 | Apache-2.0 OR MIT | `00d174d5400e5e8fd687ad1049e2f578285fa914201b1af7e8b112a4546bd826` |
| escape-simd | 0.1.1 | MIT AND Apache-2.0 | `f0440157235aa4badd45ea073af8de2ba44ffead74bf8a7833b215533c36f08e` |
| fastrand | 2.5.0 | Apache-2.0 OR MIT | `da7c62ceae207dd37ea5b845da6a0696c799f85e97da1ab5b7910be3c1c80223` |
| futures-core | 0.3.34 | MIT OR Apache-2.0 | `92d699e522242e69e3003b94ecc1f960f3a5e015aa7c5d7486e65ad01dd94f5e` |
| futures-task | 0.3.34 | MIT OR Apache-2.0 | `cd417de3d1d015fc3bfd2b1ea46dfc7bab72ef86f1cc7cc9c78e728b34a6d1fd` |
| futures-util | 0.3.34 | MIT OR Apache-2.0 | `0d50a92467f8ba5dd6e3ee5d4bd04d73ab2e4e1c44474a0674821dfce14b79bc` |
| hashbrown | 0.17.1 | MIT OR Apache-2.0 | `ed5909b6e89a2db4456e54cd5f673791d7eca6732202bbf2a9cc504fe2f9b84a` |
| hmac-sha1-compact | 1.1.9 | ISC | `5286b48a73829e3541cd9f533359c01150f7879e2716796eda0631ad5fe7e668` |
| indexmap | 2.14.2 | Apache-2.0 OR MIT | `cc4e190f5d26ca7051642629da2c52fc03bde85a03197c99408dcd291734c855` |
| itertools | 0.15.0 | MIT OR Apache-2.0 | `8b4baf93f58d4425749ca49a51c50ebab072c5df6994d08fed93541c331481dc` |
| itoa | 1.0.19 | MIT OR Apache-2.0 | `3bd1574e617a9a6c1f8f8181bd7e841e1f20e4277607ef28945765188d6284d4` |
| js-sys | 0.3.107 | MIT OR Apache-2.0 | `8dc09d2154098bbf4ef54eab6b117a3c24cbbffe94046b16ee6d6d4510584d3a` |
| json-escape-simd | 3.1.3 | MIT | `d302fe9761f19c4123edfe82b66be55a08e54012403cd7e27f8a176538737954` |
| libc | 0.2.191 | MIT OR Apache-2.0 | `65cd87c9a6d60536580b316ad985726104730a5151c99845f2490428ef91240a` |
| memchr | 2.8.3 | Unlicense OR MIT | `cf8baf1c55e62ffcace7a9f06f4bd9cd3f0c4beb022d3b367256b91b87513d98` |
| miniz_oxide | 0.9.1 | MIT OR Zlib OR Apache-2.0 | `b63fbc4a50860e98e7b2aa7804ded1db5cbc3aff9193adaff57a6931bf7c4b4c` |
| nonmax | 0.5.5 | MIT OR Apache-2.0 | `610a5acd306ec67f907abe5567859a3c693fb9886eb1f012ab8f2a47bef3db51` |
| num-bigint | 0.5.1 | MIT OR Apache-2.0 | `93e7820bc0a80a0238e650327316f929ba18d5be054b647490a3a6a339f3e7c0` |
| num-integer | 0.1.47 | MIT OR Apache-2.0 | `7ce2d95d4b3734dc35aa2f45e1aa22cd416814592a4f9d9205e11affd5b8e10b` |
| num-traits | 0.2.19 | MIT OR Apache-2.0 | `071dfc062690e90b734c0b2273ce72ad0ffa95f0c74596bc250dcfd960262841` |
| outref | 0.5.2 | MIT | `1a80800c0488c3a21695ea981a54918fbb37abf04f4d0720c453632255e2ff0e` |
| oxc-browserslist | 5.0.1 | MIT | `456720daa870e4f69f8d29fded1c8deea82da4780a6b8553baa160eb0cd8d864` |
| oxc_allocator | 0.157.0 | MIT | `10ec74ff7b9107ea8cfee79737b7eff78cc38aa8ba9866ba68ccec5fa1aff703` |
| oxc_ast | 0.157.0 | MIT | `62cf69f854ebef3d2f8130e0882bd0970405a584cdf2f0325a936dbdad476106` |
| oxc_ast_macros | 0.157.0 | MIT | `ddbddb57f889d6da3d4efb70e67249b2fd9e6767484d7b4d888adad0d48dfc04` |
| oxc_ast_visit | 0.157.0 | MIT | `71da5e2d92800077740b83de1fe6e8b8971bc0b491a025a0f0bf1d673b9ae1d8` |
| oxc_codegen | 0.157.0 | MIT | `47f2236e4b389b63f13ed3e79dea8ed4a4dac06e7903ac5f38298467d7465c25` |
| oxc_compat | 0.157.0 | MIT | `650e2e8a535fec040888a15c6e0e3bb293f30aba7a84bbb8bffa6605b67445cf` |
| oxc_data_structures | 0.157.0 | MIT | `7f5a93745ef56da781d571d2f1b73204b6cf798f43576371e025983eeb9a671c` |
| oxc_diagnostics | 0.157.0 | MIT | `58c6b5b618484b442fc5de6dc678f4897b3d7e72b38cb07525f7c9981d17e418` |
| oxc_ecmascript | 0.157.0 | MIT | `5db30ae962dfe1bf909976e4eecdc6912e95d033ee2f4a23d130277935d81cb8` |
| oxc_estree | 0.157.0 | MIT | `c00eabcc7d5192186f18430cf9b715d308bd677d2c759555f340f54da63cab4d` |
| oxc_index | 5.0.1 | MIT | `c448ca664753487e107221c172cb54ac55b500d6a8d7d126507a837f626c1f26` |
| oxc_parser | 0.157.0 | MIT | `d575332e9df032cc25e781b2aa2d1c10fed2b592f46c8f159e4ae8798f5451b5` |
| oxc_regular_expression | 0.157.0 | MIT | `f27d21be07f700bbcb2a5ed58ae19bf04e4ffe0a165e883eb87190756c7e4652` |
| oxc_semantic | 0.157.0 | MIT | `e55c7f343ed4104a0a894192f7971e38acbfcd9aea0bc9977433f7b3c6c89a1e` |
| oxc_sourcemap | 9.0.0 | BSD-3-Clause | `1133371a5fadc14b9f66a8fec14be3564a77647c7ab21b1ef0ec973bd82613ce` |
| oxc_span | 0.157.0 | MIT | `f95c05b5dffdef9921037eee90b4b79762cf5dab1fb2daa380253cbf3f053a49` |
| oxc_str | 0.157.0 | MIT | `b840f3ac441b53e08f49c8f63349fa24ae4b943886a54f28a885ba36cf125af4` |
| oxc_syntax | 0.157.0 | MIT | `6f5c900d06effaaca788faba9558bc5520d9de9c6b2bcdc708875751b04db59c` |
| oxc_transformer | 0.157.0 | MIT | `198d0e192f6c48462d08b020ed7f50401431d882722c7cae9f8f6eb500bc101a` |
| oxc_traverse | 0.157.0 | MIT | `3ca019346a167873009f7ca4999ad0403b868f8f9615f8c720f6a946f887cfb2` |
| percent-encoding | 2.3.2 | MIT OR Apache-2.0 | `9b4f627cb1b25917193a259e49bdad08f671f8d9708acfd5fe0a8c1455d87220` |
| phf | 0.14.0 | MIT | `010378780309880b08997fae13be7834dba947d36393bd372f2b1556deb2a2f6` |
| phf_generator | 0.14.0 | MIT | `aeb62e0959d5a1bebc965f4d15d9e2b7cea002b6b0f5ba8cde6cc26738467100` |
| phf_macros | 0.14.0 | MIT | `5fa8d0ca26d424d27630da600c6624696e7dec8bf7b3b492b383c5dc49e5e085` |
| phf_shared | 0.14.0 | MIT | `c6fd9027e2d9319be6349febd1db4e8d02aa544921200c9b777720ac34a3aa89` |
| pin-project-lite | 0.2.18 | Apache-2.0 OR MIT | `c938015719552d665fd0553b90d96cd7ff58e83e4c061ca99e6bb78865a72752` |
| postcard | 1.1.3 | MIT OR Apache-2.0 | `6764c3b5dd454e283a30e6dfe78e9b31096d9e32036b5d1eaac7a6119ccb9a24` |
| proc-macro2 | 1.0.107 | MIT OR Apache-2.0 | `985e7ec9bb745e6ce6535b544d84d6cd6f7ad8bd711c398938ae983b91a766d9` |
| quote | 1.0.47 | MIT OR Apache-2.0 | `1fbf4db142a473a8d80c26bbf18454ed458bf8d26c8219c331daecfdbd079001` |
| ropey | 1.6.1 | MIT | `93411e420bcd1a75ddd1dc3caf18c23155eda2c090631a85af21ba19e97093b5` |
| rustc-hash | 2.1.3 | Apache-2.0 OR MIT | `6b1e7f9a428571be2dc5bc0505c13fb6bf936822b894ec87abf8a08a4e51742d` |
| rustversion | 1.0.23 | MIT OR Apache-2.0 | `cf54715a573b99ac80df0bc206da022bcd442c974952c7b9720069370852e21f` |
| self_cell | 1.3.0 | Apache-2.0 OR GPL-2.0-only | `2ab42ca02749e120097e328d91d415325bdf43b1c72c4c8badf37375fe40a813` |
| seq-macro | 0.3.6 | MIT OR Apache-2.0 | `1bc711410fbe7399f390ca1c3b60ad0f53f80e95c5eb935e52268a0e2cd49acc` |
| serde | 1.0.229 | MIT OR Apache-2.0 | `4148590afebada386688f18773da617792bf2ef03ffc1e4cbd2b1d45b023e0ba` |
| serde_core | 1.0.229 | MIT OR Apache-2.0 | `67dca2c9c51e58a4791a4b1ed58308b39c64224d349a935ab5039aa360942a48` |
| serde_derive | 1.0.229 | MIT OR Apache-2.0 | `e7a5d71263a5a7d47b41f6b3f06ba276f10cc18b0931f1799f710578e2309348` |
| serde_json | 1.0.154 | MIT OR Apache-2.0 | `e7e9cc8b1b85264074fbcc02a88680c4096b1e47df8f739dceb03bf482f04bd6` |
| siphasher | 1.0.4 | MIT OR Apache-2.0 | `33f4fe9184a62d842c9ef383018f3306d8ba224fd9d836f56d7288308847c256` |
| slab | 0.4.12 | MIT | `0c790de23124f9ab44544d7ac05d60440adc586479ce501c1d6d7da3cd8c9cf5` |
| smallvec | 1.16.6 | MIT OR Apache-2.0 | `3244542535d5de959d90ec55d1b5ff0fd2bb7b1310223907d5f11932847f7b59` |
| smawk | 0.3.3 | MIT | `e8e2fb0f499abb4d162f2bedad68f5ef91a1682b5a03596ddb67efd37768d100` |
| static_assertions | 1.1.0 | MIT OR Apache-2.0 | `a2eb9349b6444b326872e140eb1cf5e7c522154d69e7a0ffb0fb81c06b37543f` |
| str_indices | 0.4.4 | MIT OR Apache-2.0 | `d08889ec5408683408db66ad89e0e1f93dff55c73a4ccc71c427d5b277ee47e6` |
| syn | 2.0.119 | MIT OR Apache-2.0 | `872831b642d1a07999a962a351ed35b955ea2cfc8f3862091e2a240a84f17297` |
| syn | 3.0.10 | MIT OR Apache-2.0 | `4ae9ccbea3a7b0b09443036490c8f34a8b1b760fd345e5c0dae0aac718faea79` |
| textwrap | 0.16.2 | MIT | `c13547615a44dc9c452a8a534638acdf07120d4b6847c8178705da06306a3057` |
| thiserror | 2.0.21 | MIT OR Apache-2.0 | `09e52cb86a36cede5cb101bf8908837b3e4c6e5e59fe7fd85c23fb56200d189e` |
| thiserror-impl | 2.0.21 | MIT OR Apache-2.0 | `fe5197923287db20a58125f0bc85c062f7f2c892de97b18c356f9efb14b28524` |
| unicode-id-start | 1.5.0 | (MIT OR Apache-2.0) AND Unicode-3.0 | `0825d2e09dcae814a4273c1e1435979d414ede25b2ee235b1545da6682483765` |
| unicode-ident | 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 | `a2c754d6c33795a1c324727428e5a7dedb5b06195f9890bdbcba760d3e246563` |
| unicode-linebreak | 0.1.5 | Apache-2.0 | `3b09c83c3c29d37506a3e260c08c03743a6bb66a9cd432c6934ab501a190571f` |
| unicode-segmentation | 1.13.3 | MIT OR Apache-2.0 | `c6f5d3c3b1bf09027a88a6bc961fc00497d651009560b5463668dc81b0fa87a8` |
| unicode-width | 0.2.3 | MIT OR Apache-2.0 | `ca718471876992059f251e33aafc334346ada08042b7661dd1fe313a9bced557` |
| vsimd | 0.8.0 | MIT | `5c3082ca00d5a5ef149bb8b555a72ae84c9c59f7250f013ac822ac2e49b19c64` |
| wasm-bindgen | 0.2.130 | MIT OR Apache-2.0 | `a0181c14ddd6c7b8b0b0132a5f1ea2f32be0d893cd3ea97b6e3b28886b8a3d1c` |
| wasm-bindgen-macro | 0.2.130 | MIT OR Apache-2.0 | `6e931a02a39abdbf66966fc35902b5ed58344750a70885bed4ebb3d8eaf28ed9` |
| wasm-bindgen-macro-support | 0.2.130 | MIT OR Apache-2.0 | `2ca4b54280e455bd831e33a6b8e734baf432fe63fbc35c42ac14ce67a043a53a` |
| wasm-bindgen-shared | 0.2.130 | MIT OR Apache-2.0 | `3b1f9c3798725016c6ee5f2f57869ec0831e8bbc0ab0310a86e787e97f41389e` |
| zmij | 1.0.23 | MIT | `29666d0abbfad1e3dc4dcf6144730dd3a3ab225bbbdac83319345b1b44ccfc1b` |
| zmij_ecma | 1.0.23 | MIT | `458b3e7a977f14499066b6bdb63d69da30ce337d6c160f077e6c575c82a44db9` |

tree-sha256: a47f1a42331f3bfc5cb023e8da3bef9c9de3dd86a0f5b9fef3024b7394db8ac6
