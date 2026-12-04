/* A fuzzer over the renderer split's decoders (the plan's section 9, the transport): every op the renderer's process
   serves and every callback the game's serves, generated from gpu/vk/rp_calls.def (gpu/proc/rp_calls_gen.c) or written by
   hand (gpu/proc/rp_custom.c), fed hostile payloads and arguments: first the op's check (run = 0, on a scratch copy), and
   when it accepts, the decoder itself (run = 1, pointers made in place, the blobs unpacked) up to the call, with no
   renderer and a host of null members behind it (each decoder stops at RP_E_OP there). The guest window is a buffer of
   this process, so a shared pointer in a payload can be inside it.

   libFuzzer: clang -fsanitize=fuzzer,address,undefined; else tests/fuzz/standalone.c's loop. tests/test_fuzz_checks.py
   builds and runs it for seconds; longer: see its docstring. Input: byte 0 picks the side and the op, bytes 1..64 the
   message's 8 arguments, the rest its payload. */
#define _GNU_SOURCE
#define RP_GEN_GAME
#define RP_GEN_RENDER
#include "rp_transport.c"
#include "rp_marshal.c"
#include "rp_calls_gen.c"
#include "rp_custom.c"

static uint8_t guest[1 << 16] __attribute__((aligned(64)));
static MkwVkHost null_host;
static void quiet(const char *line) { (void)line; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static int ready;
    if (!ready) {
        ready = 1;
        rp_shared_mem.guest_lo = (uint64_t)(uintptr_t)guest;
        rp_shared_mem.guest_hi = (uint64_t)(uintptr_t)guest + sizeof guest;
        rp_shared_mem.arena = 0;
        rp_g_host = &null_host;
        rp_r_vk = NULL;
        rpx_log_fn = quiet;
    }
    if (size < 1 + 64) return 0;
    const unsigned pick = data[0];
    const int game = pick & 1;
    const unsigned n = game ? RP_CBS : RP_OPS;
    const unsigned op = (pick >> 1) % n;
    const rp_op *o = game ? &rp_gen_game_ops[op] : &rp_gen_render_ops[op];
    /* (the start and the init set up the process's state: not a payload's to fuzz) */
    if (!o->fn || (!game && (op == RP_OP_INIT || op == RP_OP_START || op == RP_OP_PUT || op == RP_OP_GET))) return 0;
    rp_msg in;
    memset(&in, 0, sizeof in);
    in.op = op;
    memcpy(in.arg, data + 1, sizeof in.arg < 64 ? sizeof in.arg : 64);
    in.arg[0] = RP_REQ_INLINE;   /* (a staged request needs a put before it: the transport's own fuzzer covers that) */
    const size_t len = size - 65;
    uint8_t *payload = (uint8_t *)malloc(len ? len : 1);   /* (exactly its size: ASan sees a read past it) */
    memcpy(payload, data + 65, len);
    /* (a word 0x5A5A5A5A5A5A00xx in the payload becomes an address in the guest window, xx * 64 bytes in) */
    for (size_t i = 0; i + 8 <= len; i += 8) {
        uint64_t w;
        memcpy(&w, payload + i, 8);
        if ((w >> 8) == 0x5A5A5A5A5A5A00ull) {
            w = (uint64_t)(uintptr_t)guest + (w & 0xFF) * 64;
            memcpy(payload + i, &w, 8);
        }
    }
    in.data = payload, in.len = (uint32_t)len;
    if (len <= o->max_len && (!o->check || !o->check(&in))) {
        static uint8_t answer[RP_SLOT_PAYLOAD];
        rp_msg out;
        memset(&out, 0, sizeof out);
        out.data = answer, out.cap = sizeof answer;
        o->fn(NULL, &in, &out);
    }
    free(payload);
    return 0;
}
