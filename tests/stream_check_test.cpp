// gpu/vk/stream_check.h's stream_check_recording on recordings laid out as host/nvn_native.c's flatten makes them (a
// copy_prefix, then BEGIN, the records, END), good and broken; run by tests/test_stream_bounds.py.
#include "gpu/vk/stream_check.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk;

struct Rec {   // (a copy as flatten makes it: the prefix, then the ops)
    std::vector<uint64_t> words;   // (8-aligned storage)
    size_t used = sizeof(RecCopyPrefix);
    Rec() : words(4096, 0) { prefix()->magic = kRecCopyMagic; }
    uint8_t* base() { return reinterpret_cast<uint8_t*>(words.data()); }
    RecCopyPrefix* prefix() { return reinterpret_cast<RecCopyPrefix*>(base()); }
    const uint8_t* rec() { return base() + sizeof(RecCopyPrefix); }
    Rec& op(uint32_t op, uint32_t size, uint32_t room = 0) {
        nvn_op_hdr h{op, size};
        std::memcpy(base() + used, &h, sizeof h);
        used += room ? room : (size < 8 ? 8 : size);
        prefix()->bytes = used;
        return *this;
    }
};

int main() {
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_SCISSOR, 24).op(NOP_END, 8); CHECK(stream_check_recording(r.rec()) == kStreamOk); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_SCISSOR, 0).op(NOP_END, 8);   // (a size of 0: the walk never moved)
      CHECK(stream_check_recording(r.rec()) == kStreamSize); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_SCISSOR, 4).op(NOP_END, 8);   // (under a header)
      CHECK(stream_check_recording(r.rec()) == kStreamSize); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_SCISSOR, 4096, 16);   // (past the copy)
      CHECK(stream_check_recording(r.rec()) == kStreamSize); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_SCISSOR, 24); CHECK(stream_check_recording(r.rec()) == kStreamNoEnd); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_END, 8); r.prefix()->bytes -= 4;   // (a header cut by the copy's end)
      CHECK(stream_check_recording(r.rec()) == kStreamShort); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_END, 8); r.prefix()->magic = 0; CHECK(stream_check_recording(r.rec()) == kStreamNoCopy); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_END, 8); r.prefix()->bytes = 1ull << 40; CHECK(stream_check_recording(r.rec()) == kStreamLength); }
    { Rec r; r.op(NOP_BEGIN, 8).op(NOP_END, 8); r.prefix()->bytes = 4; CHECK(stream_check_recording(r.rec()) == kStreamLength); }
    std::printf("ok stream check\n");
    return 0;
}
