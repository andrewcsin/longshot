// The abstract GPU effect of one draw or dispatch, as text: what the engine port's differential harness compares (the
// NVN side's and the port's, tests/engine_diff) and what the draw-tuple census hashes (census.cpp). One encoding for
// both, fixed by example in tests/data/effect_golden.txt, which game-gfx's trace backend writes too. No NVN name: the
// state is the replay's NvnState, read here only.
//
// Hex is lowercase with no 0x and no leading zeros ("0" for zero), but a hash's, always 16 digits.
//
// - A bind: "B <k> <stage> <slot> <value> <size>\n", k u s t i m (uniform, storage, texture, image, sampler), slot the
//   decimal position in NvnState's array; value a buffer's address or a handle, size a buffer's (a handle's: 0). One line
//   per non-zero bind (a buffer with an address or a size, a handle not 0), sorted by (k in that order, stage, slot).
// - An op: "D <op> p=<prog> a=<args> b=<binds> ff=<fixed> rt=<targets> vb=<vertex> c=<render_enabled>\n". a= is the op's
//   fields comma-separated (a dispatch: x,y,z,indirect; a draw: count,instances,first,base_vertex,base_instance,
//   primitive,index_type,index_address,indirect). b=, ff=, rt= and vb= are XXH64 (seed 0) of canonical bytes:
//   - binds: the B lines of the stages the op uses (a dispatch: 5; a draw: 0-4, 6 and 7);
//   - fixed function (433 bytes): blend[8] (8 each), color (4), chmask (4), ms (its 10 bytes), poly (4), ds (8),
//     viewport[16][4], depth_near, depth_far, scissor[4], stencil_value_mask[2], stencil_mask[2], stencil_ref[2],
//     poly_offset[3], blend_color[4], restart (1 byte), restart_index, depth_clamp, raster_discard (1 byte each), in
//     NvnState's order, little-endian, nothing between them. A state word of bit fields (blend, color, poly, ds, a
//     view's flags) is its named fields packed from bit 0 in declaration order, its unused bits 0 (never its bytes:
//     the copies leave whatever was there in those bits);
//   - targets (229 bytes): rt's n (4), color[8] (8 each, the texture objects' addresses), cview[8] (16 each: the flags
//     byte, base_level, nlevels, target, min_layer, nlayers, format, swz[4], then 2 bytes 0), has_cview[8] (1 each),
//     depth (8), dview (16), has_dview (1);
//   - vertex: vattr[0..nvattr] (4 each), vstream[16] (stride, divisor: 8 each), vbuf[16] (address, size: 16 each).
//   A dispatch writes ff=0 rt=0 vb=0. c= is 0 or 1.
// - Guest stores: "W <addr> <byte>\n" for each guest byte outside the stack whose value after the case differs from its
//   value before (a byte the case's memory does not give starts as 0), sorted by address; then "X <x0>\n".
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "vk_state.h"

namespace mkwvk::tuple {

/// What a draw or a dispatch was asked to do. op 0: a dispatch (x, y, z groups; indirect: the arguments' address, 0
/// for a direct one); 1: a draw (indirect as a dispatch's; index_type and index_address for an indexed one)
struct Args {
    uint8_t op = 0;
    uint32_t x = 0, y = 0, z = 0;
    uint64_t indirect = 0;
    uint32_t count = 0, instances = 0, first = 0, base_vertex = 0, base_instance = 0, primitive = 0, index_type = 0;
    uint64_t index_address = 0;
};

/// The state's B lines, appended to out
void state_lines(const NvnState& s, std::string& out);
/// The op's D line with s bound, prog its program's identity (the program object's guest address in the harness, the
/// program key in the census), appended to out
void op_line(const NvnState& s, const Args& a, uint64_t prog, std::string& out);
/// XXH64 (seed 0) of op_line's bytes
uint64_t op_hash(const NvnState& s, const Args& a, uint64_t prog);

/// One guest byte
struct Byte {
    uint64_t addr;
    uint8_t value;
};
/// The W lines and X, appended to out: initial is the case's memory before it ran; stores the bytes it stored outside the
/// stack, in order (the last to an address stands)
void store_lines(const std::vector<Byte>& initial, const std::vector<Byte>& stores, uint64_t x0, std::string& out);

} // namespace mkwvk::tuple
