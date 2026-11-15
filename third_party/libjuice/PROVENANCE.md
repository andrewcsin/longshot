libjuice 1.7.4, a UDP Interactive Connectivity Establishment (ICE) library by Paul-Louis Ageneau, kept for co-op's optional
direct connections between players: it finds a UDP path between two games, with the STUN-answering relay and the sealed
PATH messages that carry its candidates as described in the co-op design. The game links it: nx2/build.py builds it into the game and
host/coop_ice_juice.c, the ICE backend of the path layer (host/coop_path.c; hos_main.c hands both to coop_set_direct), is the one
host file that includes its header. It runs only when coop_direct is probe or on; off, the default, creates no agent.

Upstream: https://github.com/paullouisageneau/libjuice, release tag v1.7.4 (commit b89c792e3612faf2f12cf35bcc56857313a06be3,
2026-09-27), https://github.com/paullouisageneau/libjuice/releases/tag/v1.7.4

Unmodified release members: LICENSE, include/juice/juice.h and every file of src/ (the library's C sources and headers).
Not kept: the library's tests, fuzzer, CMake files, CI files and README.

Licence: Mozilla Public License 2.0 (LICENSE). Every .c and .h file but src/picohash.h carries the MPL-2.0 notice without the
"Incompatible With Secondary Licenses" marker (MPL-2.0 exhibit B), so the files can be combined with this GPL-3.0-or-later
program (MPL-2.0 section 3.3) and stay under the MPL: a change to one of them has to be published under the MPL. That is a
second reason, beside the third_party rule, to keep them unmodified. src/picohash.h (MD5, SHA-1 and SHA-2 by Kazuho Oku) is in
the public domain by its own header.

Compiles as plain C11 with GNU extensions (-std=gnu11; strict -std=c11 hides getaddrinfo) with no warnings from clang's
-Wall -Wextra, on Linux and for Windows (-DWIN32_LEAN_AND_MEAN; it needs only ws2_32 and bcrypt there). No patch.

upstream: https://github.com/paullouisageneau/libjuice/archive/refs/tags/v1.7.4.tar.gz
upstream-sha256: 95c088862aa1b88b73d62aa99577135010eb768fcafb252d13aa85a8515ef798
upstream-root: libjuice-1.7.4

tree-sha256: 22f8024b295c0f9bca5cf6184b58db9ff177ef7018723a91bff8248afc0fd567
