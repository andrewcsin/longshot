bc7enc, from https://github.com/richgel999/bc7enc (commit f66c2e489b07138f2673a2fb3d27c1aa1d565c48, 2022-07-04, "Update
README.md"), unmodified: bc7enc.c (sha256 817bfa5d30a2c4702e8c387ebb5a69398034c95905f580a6b8cd4261da901058), bc7enc.h
(6a129cd608eebf9f2796dd1ad4659f8c4fbe2a2ace371b728fc4ece92f449c90) and the repository's LICENSE
(51aad8f8a068b782671f9277631ec721b72c0b34624c38a684ff46df8bc780c9). The MIT license or the Unlicense (public domain),
whichever you prefer (LICENSE, and the end of bc7enc.c): Longshot takes it under the MIT license, which the GPL-3.0 allows.
Only these three files of the repository are kept (not its rgbcx.h, bc7decomp, lodepng or test program).

The BC7 block encoder of the mods' own images (host/bntx_write.c): a mod's PNG skin or model texture is made into a BNTX
of the Switch 2's on the player's PC, at the content step of the start that first sees it (assets/modding/docs/assets.md), and kept
in modcache/. It is compiled once as a part of its own (nx2/build.py), as stb_vorbis is; with no mod that ships an image,
nothing of it runs. host/bntx_write.c fills its parameters itself (bc7enc.h's `inline` helpers are not called: C99 inline
functions have no external definition) and calls bc7enc_compress_block_init once before the first block.

upstream: https://github.com/richgel999/bc7enc/archive/f66c2e489b07138f2673a2fb3d27c1aa1d565c48.tar.gz
upstream-sha256: 5c3632dcf5227c15ef987696c23d34be993f2341278ff8a5a37bd23ea714dce9
upstream-root: bc7enc-f66c2e489b07138f2673a2fb3d27c1aa1d565c48

tree-sha256: b507b05d6fb692f999eeea4743cfe238cc34d308dda9e2791f807f624df2c7cd
