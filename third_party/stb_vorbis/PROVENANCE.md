stb_vorbis 1.25, from https://github.com/nothings/stb (commit 033efa1bcb750136ac98e997d53833b758e0089b, 2026-11-19,
"update version numbers and release notes": the release of 1.25), unmodified: stb_vorbis.c
(sha256 97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764) and the repository's LICENSE
(eb36e45c704dd0b59730115523e089b051852625b4db0a6fe76c991900af20e7). Public domain, or the MIT license, whichever you
prefer (LICENSE, and the end of stb_vorbis.c). 1.25 rather than an older release for its hardening against malformed
files (1.23 to 1.25: limits on granule positions, more bad files detected, 64-bit handling): the files it decodes are a
mod's, which Longshot does not trust.

The Ogg Vorbis decoder of the mods' own sounds (`longshot/audio`, assets/modding/docs/audio.md): host/modapi/audio_mix.c decodes
a mod's `.ogg` file whole, from memory, on Longshot's audio decoding thread (stb_vorbis_open_memory, then
stb_vorbis_get_samples_short_interleaved, at most two channels). Built with STB_VORBIS_NO_STDIO and
STB_VORBIS_NO_PUSHDATA_API (nx2/build.py STB_VORBIS_FLAGS): no file is opened by it and the push API is left out.
host/modapi/audio_mix.c includes stb_vorbis.c with STB_VORBIS_HEADER_ONLY for its declarations; the implementation is
compiled once, as its own object. Every limit on what a mod's file may be (its size, its decoded size, its rate) is
host/modapi/audio_mix.c's, checked before and after stb_vorbis decodes it.

upstream: https://github.com/nothings/stb/archive/033efa1bcb750136ac98e997d53833b758e0089b.tar.gz
upstream-sha256: bd07d2d5afbcfc0fe07b314ff9db0ae73047f92534937530d83a12aaf362b17f
upstream-root: stb-033efa1bcb750136ac98e997d53833b758e0089b

tree-sha256: 867f1964ee5e5de848c43c1c42d26fdc52142ed9597635a173962eb15d3a80a9
