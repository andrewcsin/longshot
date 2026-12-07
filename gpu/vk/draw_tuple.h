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
// - An op: "D <op> p=<prog> a=<args> b=<binds> pc=<push> ff=<fixed> rt=<targets> vb=<vertex> c=<render_enabled>\n". a=
//   is the op's fields comma-separated (a dispatch: x,y,z,indirect; a draw: count,instances,first,base_vertex,
//   base_instance,primitive,index_type,index_address,indirect). b=, pc=, ff=, rt= and vb= are XXH64 (seed 0) of
//   canonical bytes:
//   - binds: the B lines of the stages the op uses (a dispatch: 5; a draw: 0-4, 6 and 7);
//   - push constants (a dispatch's only): cs_push's first cs_push_n bytes (the extent the pushes reached; empty: XXH64
//     of no bytes);
//   - fixed function (433 bytes): blend[8] (8 each), color (4), chmask (4), ms (its 10 bytes), poly (4), ds (8),
//     viewport[16][4], depth_near, depth_far, scissor[4], stencil_value_mask[2], stencil_mask[2], stencil_ref[2],
//     poly_offset[3], blend_color[4], restart (1 byte), restart_index, depth_clamp, raster_discard (1 byte each), in
//     NvnState's order, little-endian, nothing between them. A state word of bit fields is its named fields packed
//     from bit 0 in this order, its unused bits 0 (never its bytes: the copies leave whatever was there in those bits):
//     blend target 3, src_rgb 7, dst_rgb 7, src_a 7, dst_a 7, eq_rgb 3, eq_a 3; color blend_en 8, logic_op 4,
//     alpha_func 4; poly cull 2, front 1, mode 2, offset_en 3; ds dt 1, dw 1, df 4, st 1, sf_f 4, sf_b 4, fail_f 4,
//     zfail_f 4, zpass_f 4, fail_b 4, zfail_b 4, zpass_b 4; a view's flags byte set_levels, set_layers, set_format,
//     set_target, set_swizzle, 1 each;
//   - targets (337 bytes): rt's n (4), color[8] (20 each), cview[8] (16 each: the flags byte, base_level, nlevels,
//     target, min_layer, nlayers, format, swz[4], then 2 bytes 0), has_cview[8] (1 each), depth (20), dview (16),
//     has_dview (1). A target is its storage's identity, never the texture object's pointer (the state holds the
//     recorder's host copy): its GPU address (8), format, width and height (4 each); none is 20 bytes 0;
//   - vertex: vattr[0..nvattr] (4 each), vstream[16] (stride, divisor: 8 each), vbuf[16] (address, size: 16 each).
//   A dispatch writes ff=0 rt=0 vb=0, a draw pc=0. c= is 0 or 1.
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

/// Queue-order and compute-recording Q lines, appended to out in call order between D lines
void q_barrier_line(uint32_t flags, std::string& out);
void q_signal_line(uint64_t addr, uint32_t value, uint32_t mode, std::string& out);
void q_wait_line(uint64_t addr, uint32_t value, uint32_t mode, std::string& out);
void q_counter_line(uint32_t type, uint64_t addr, std::string& out);
void q_copy_line(uint64_t src, uint64_t dst, const void* regions, uint32_t region_bytes, std::string& out);
void q_submit_line(uint64_t queue, std::string& out);
void q_end_line(std::string& out);

/// One guest byte
struct Byte {
    uint64_t addr;
    uint8_t value;
};
/// The W lines and X, appended to out: initial is the case's memory before it ran; stores the bytes it stored outside the
/// stack, in order (the last to an address stands)
void store_lines(const std::vector<Byte>& initial, const std::vector<Byte>& stores, uint64_t x0, std::string& out);

} // namespace mkwvk::tuple
