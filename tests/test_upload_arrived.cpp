// tests/test_upload_arrived.py includes this after the functions it cuts out of gpu/vk/vk_texture.cpp and vk_memory.cpp
// (arrived_parts, arrived_over_part, arrived_taken, arrived_drop_echo, memory_page_gpu_last and the stamps' ring) and its
// stand-ins for what they use. argv[1]: RX_VK_UPLOAD_ARRIVED (1 or 0).
#include <cstdio>

#define CHECK(c)                                                           \
    do {                                                                   \
        if (!(c)) {                                                        \
            std::fprintf(stderr, "%s:%d: not true: %s\n", __FILE__, __LINE__, #c); \
            return 1;                                                      \
        }                                                                  \
    } while (0)

namespace {
const uint64_t MB = 1ull << 20, PAGE = 4096;
uint64_t next_stamp = 100;
// A stamp as memory_stamp gives one (a new number for its pages); gpu: memory_stamp_gpu's, noted in the ring when it is on
void stamp(uint64_t guest, uint64_t size, bool gpu) {
    const uint64_t g = ++next_stamp;
    for (uint64_t p = guest >> kPageShift; p <= (guest + size - 1) >> kPageShift; p++) page_stamps[p] = g;
    if (gpu && gpu_gens_on()) gpu_gens[g % kGpuGens].store(g, std::memory_order_relaxed);
}
uint64_t newest(const Texture& t) {
    return gpu_wrote.newest(t.gpu, t.gpu + t.guest_size, t.gpu_written ? t.id : 0);
}
}  // namespace

int main(int argc, char** argv) {
    arrived_on = argc < 2 || std::atoi(argv[1]) != 0;
    Ranges out;

    // ---- the echo ----
    {
        Texture t{16 * PAGE, 8 * PAGE, 1, false};
        Ranges dirty;
        // the GPU's write stamped pages 2..5 of it; nothing else did
        stamp(t.gpu + 2 * PAGE, 4 * PAGE, true);
        dirty = {{2 * PAGE, 6 * PAGE}};
        if (arrived_on) {
            CHECK(arrived_drop_echo(t, dirty) == 4 * PAGE && dirty.empty());
        } else {   // (the switch off: no page is the GPU's, the check uploads as before)
            CHECK(arrived_drop_echo(t, dirty) == 0 && dirty == (Ranges{{2 * PAGE, 6 * PAGE}}));
            CHECK(!memory_page_gpu_last(t.gpu + 2 * PAGE));
            // and the history notes no parts for a drawn picture: nothing reads them
            Texture off{32 * MB, MB, 3, true};
            gpu_wrote.watch(off.id, off.gpu, off.gpu + off.guest_size);
            gpu_wrote.drew(off.id, off.gpu, off.gpu + off.guest_size, 1);
            gpu_wrote.record(off.gpu, off.gpu + 4096, 2);
            gpu_wrote.complete(2);
            CHECK(newest(off) == 2 && !arrived_parts(off, 0, out));
            return 0;
        }
        // the CPU writes page 4 after it: that page stays, and the range is cut around the GPU's pages
        stamp(t.gpu + 4 * PAGE, PAGE, false);
        dirty = {{2 * PAGE, 6 * PAGE}};
        CHECK(arrived_drop_echo(t, dirty) == 3 * PAGE && dirty == (Ranges{{4 * PAGE, 5 * PAGE}}));
        // a range that starts and ends inside pages: only the GPU's part of it is taken out
        dirty = {{3 * PAGE + 100, 5 * PAGE - 100}};
        CHECK(arrived_drop_echo(t, dirty) == PAGE - 100 && dirty == (Ranges{{4 * PAGE, 5 * PAGE - 100}}));
        // a page never stamped, and one the CPU alone wrote: both stay
        stamp(t.gpu + 7 * PAGE, PAGE, false);
        dirty = {{0, PAGE}, {7 * PAGE, 8 * PAGE}};
        CHECK(arrived_drop_echo(t, dirty) == 0 && dirty == (Ranges{{0, PAGE}, {7 * PAGE, 8 * PAGE}}));
        // the GPU's write over a page the CPU wrote before: the page's newest stamp is the GPU's
        stamp(t.gpu + 7 * PAGE, PAGE, true);
        CHECK(memory_page_gpu_last(t.gpu + 7 * PAGE) && !memory_page_gpu_last(t.gpu + 4 * PAGE) && !memory_page_gpu_last(t.gpu));
    }

    // ---- a drawn picture: an unrelated overlap, and a real buffer refill ----
    const uint64_t A = 64 * MB;
    gpu_wrote.keep_parts(true);   // (texture_gpu_wrote: with the switch on)
    Texture drawn{A, 8 * MB, 7, true};
    gpu_wrote.watch(drawn.id, drawn.gpu, drawn.gpu + drawn.guest_size);
    gpu_wrote.drew(drawn.id, drawn.gpu, drawn.gpu + drawn.guest_size, 10);
    // another object's buffer lies over 4 of its 8 MB and is written after the draw
    gpu_wrote.record(A + 1 * MB, A + 5 * MB, 11);
    CHECK(newest(drawn) == 0);                               // (not done yet)
    gpu_wrote.complete(11);
    CHECK(newest(drawn) == 11);
    CHECK(arrived_parts(drawn, 0, out) && out == (Ranges{{1 * MB, 5 * MB}}));
    CHECK(arrived_over_part(drawn, 0));                      // (the picture is left)
    arrived_taken(drawn, 11);
    CHECK(newest(drawn) == 0);                               // (the same write is not found again)
    CHECK(!arrived_parts(drawn, 11, out));
    // the same buffer written again in a later submission: found again, still over a part
    gpu_wrote.record(A + 1 * MB, A + 5 * MB, 12);
    gpu_wrote.complete(12);
    CHECK(newest(drawn) == 12 && arrived_over_part(drawn, 11));
    arrived_taken(drawn, 12);
    // a write that reaches past its end counts only what lies in it
    gpu_wrote.record(A + 6 * MB, A + 12 * MB, 13);
    gpu_wrote.complete(13);
    CHECK(arrived_parts(drawn, 12, out) && out == (Ranges{{6 * MB, 8 * MB}}) && arrived_over_part(drawn, 12));
    arrived_taken(drawn, 13);
    // the texture filled through a buffer: one write over all of it is not "over a part"
    gpu_wrote.record(A - MB, A + 9 * MB, 14);
    gpu_wrote.complete(14);
    CHECK(newest(drawn) == 14);
    CHECK(arrived_parts(drawn, 13, out) && out == (Ranges{{0, 8 * MB}}));
    CHECK(!arrived_over_part(drawn, 13));
    // drawn again: the writes before the draw are no longer its own
    gpu_wrote.drew(drawn.id, drawn.gpu, drawn.gpu + drawn.guest_size, 15);
    CHECK(newest(drawn) == 0 && !arrived_parts(drawn, 14, out));
    // filled in two halves after that draw: together they cover it
    gpu_wrote.record(A, A + 4 * MB, 16);
    gpu_wrote.record(A + 4 * MB, A + 8 * MB, 16);
    gpu_wrote.complete(16);
    CHECK(arrived_parts(drawn, 14, out) && out == (Ranges{{0, 8 * MB}}) && !arrived_over_part(drawn, 14));
    // a write taken while a later one is already recorded: the later one is still to be found
    gpu_wrote.drew(drawn.id, drawn.gpu, drawn.gpu + drawn.guest_size, 17);
    gpu_wrote.record(A, A + MB, 18);
    gpu_wrote.record(A + 2 * MB, A + 3 * MB, 19);
    gpu_wrote.complete(18);
    CHECK(newest(drawn) == 18);
    arrived_taken(drawn, 18);
    CHECK(newest(drawn) == 0);                               // (19 is not done)
    gpu_wrote.complete(19);
    CHECK(newest(drawn) == 19 && arrived_over_part(drawn, 18));
    // more pieces than the record holds: the nearest become one, never fewer bytes than were written
    gpu_wrote.drew(drawn.id, drawn.gpu, drawn.gpu + drawn.guest_size, 20);
    for (uint64_t i = 0; i < 12; i++) gpu_wrote.record(A + i * 512 * 1024, A + i * 512 * 1024 + 4096, 21);
    gpu_wrote.complete(21);
    CHECK(arrived_parts(drawn, 19, out) && out.size() <= 8);
    for (uint64_t i = 0; i < 12; i++) {
        bool in = false;
        for (const auto& r : out) in = in || (r.first <= i * 512 * 1024 && r.second >= i * 512 * 1024 + 4096);
        CHECK(in);
    }
    // an image that is not known gives nothing: the caller takes the whole texture
    Texture stranger{A + 32 * MB, MB, 99, true};
    CHECK(!arrived_parts(stranger, 0, out) && !arrived_over_part(stranger, 0));

    // ---- a texture that is not a drawn picture: the finished writes newer than the one it took ----
    const uint64_t B = 256 * MB;
    Texture plain{B, 4 * MB, 8, false};
    gpu_wrote.record(B + MB, B + 2 * MB, 30);
    gpu_wrote.record(B + 3 * MB, B + 6 * MB, 31);
    gpu_wrote.complete(30);
    CHECK(arrived_parts(plain, 0, out) && out == (Ranges{{MB, 2 * MB}}));        // (31 is not done)
    gpu_wrote.complete(31);
    CHECK(arrived_parts(plain, 0, out) && out == (Ranges{{MB, 2 * MB}, {3 * MB, 4 * MB}}));
    CHECK(arrived_parts(plain, 30, out) && out == (Ranges{{3 * MB, 4 * MB}}));   // (30 was taken)
    CHECK(!arrived_parts(plain, 31, out));
    std::puts("upload arrived: ok");
    return 0;
}
