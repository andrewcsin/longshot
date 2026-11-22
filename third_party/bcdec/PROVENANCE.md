bcdec 0.985, from https://github.com/iOrange/bcdec (commit 80859ed3b7afb1c527a2a99d70c61457bea72d0c, 2026-09-02, "fixed
potential unaligned reads"), unmodified: bcdec.h (sha256 134520764d96f70a27db814173616c89ad85db95fbd3328417c7a8c77e7ca189)
and the repository's LICENSE (2414c782587f6e96661cb0d19d752432ddecfcc1a221b4cb12bc2253a54dc5ac). The MIT license or the
Unlicense (public domain), whichever you prefer (LICENSE, and the end of bcdec.h).

The BC1 to BC5 and BC7 block decoder of the upscale runner's input pictures: gpu/vk/texture_decode.cpp's
mkwvk_texture_decode includes it (BCDEC_IMPLEMENTATION, BCDEC_STATIC: its functions are that file's alone) to decode a
texture of the player's own game, on the player's PC, for an upscale recipe's job (assets/modding/docs/textures.md#upscale-recipes).
BC4 and BC5 are decoded without BCDEC_BC4BC5_PRECISE (unsigned, 8 bits a channel); BC6H is not used. It reads only the
blocks it is given; the sizes are that file's checks.

upstream: https://github.com/iOrange/bcdec/archive/80859ed3b7afb1c527a2a99d70c61457bea72d0c.tar.gz
upstream-sha256: c54b589fd1db768994c8bb4bbe9dbd658fb9401ce56cb7a1c544cb1ca2c0a033
upstream-root: bcdec-80859ed3b7afb1c527a2a99d70c61457bea72d0c

tree-sha256: fc88a869a15adfd69e97d6e5629810c0695e6014afffc2347b84bcb5381f9e95
