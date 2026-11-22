miniz 3.1.2, from https://github.com/richgel999/miniz (release 3.1.2, miniz-3.1.2.zip, sha256
f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a), unmodified: the release's amalgamated miniz.c
(sha256 e2c1aeb66eef9191d8c3feb164db2def2335a61d039bf04ed849f6b042433b30) and miniz.h
(b53b62ed122e559b8f679e3cb787a0b0035fe87a58f909da0e44931678f4e85f), and LICENSE
(0115478d567121238cf6cc1c0c361926cf07a49d9e4c9e66da97fac6a01646b3). MIT license (LICENSE).

The zip reader, inflate and deflate, built with MINIZ_NO_ARCHIVE_WRITING_APIS, MINIZ_NO_ZLIB_APIS, MINIZ_NO_STDIO and
MINIZ_NO_TIME (nx2/build.py MINIZ_FLAGS). Used by host/mod_archive.c to read a mod's package (`.lsmod`)
or an emulator mod's plain `.zip` (the Modding API spec, section 5.5) through a read callback of its own. Every check on
what an archive may hold (names, duplicates, overlapping entries, methods, sizes, ratios, nested archives) is
host/mod_archive.c's, not miniz's: miniz only finds the entries and inflates them. host/png_decode.c inflates a texture
pack's PNG images with its tinfl (texture packs, assets/modding/docs/textures.md): the chunks, their CRCs and every size are that
file's checks. host/texture_packs.c writes an upscale recipe's input pictures (the player's own textures, decoded, for the
launcher's runner: assets/modding/docs/textures.md#upscale-recipes) with its tdefl_write_image_to_png_file_in_memory_ex.

`.gitattributes` is ours, not upstream's: the release's LICENSE has CRLF line endings, and the repository's
`* text=auto eol=lf` would otherwise check it out with LF on some systems and change its bytes.

upstream: https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip
upstream-sha256: f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a
local: .gitattributes

tree-sha256: 358455fdee4c0e78d7c6d5e39d7f79677883d6a69837354c702b104b9f0d604b
