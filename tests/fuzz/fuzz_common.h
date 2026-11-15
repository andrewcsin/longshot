// What every co-op fuzz harness shares (tests/fuzz/, built and run by tests/test_coop_fuzz.py).
//
// A harness is LLVMFuzzerTestOneInput(data, size): libFuzzer calls it with mutated bytes, and tests/fuzz/fuzz_driver.c, the
// fallback for a compiler without libFuzzer, calls it with a deterministic mutation loop. Each harness reads its input as
// a stream of fields (FzIn) and drives the real code (host/coop*.c) with them. Reading past the end gives zeros, so every
// byte string is a valid input and a short one is a short run.
//
// An invariant a harness checks (a parser's result packs again to the bytes it was made from, a reliable event arrives once
// and in order) fails with FZ_REQUIRE, which aborts: libFuzzer keeps the input as a crash like an AddressSanitizer report.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *p; size_t n, at; } FzIn;

static inline FzIn fz_in(const uint8_t *p, size_t n) { FzIn f = {p, n, 0}; return f; }
static inline size_t fz_left(const FzIn *f) { return f->n - f->at; }
static inline uint8_t fz_u8(FzIn *f) { return f->at < f->n ? f->p[f->at++] : 0; }
static inline uint16_t fz_u16(FzIn *f) { uint16_t a = fz_u8(f); return (uint16_t)(a | (uint16_t)fz_u8(f) << 8); }
static inline uint32_t fz_u32(FzIn *f) { uint32_t a = fz_u16(f); return a | (uint32_t)fz_u16(f) << 16; }
static inline uint64_t fz_u64(FzIn *f) { uint64_t a = fz_u32(f); return a | (uint64_t)fz_u32(f) << 32; }
// Up to want of the bytes that are left, copied to out; how many.
static inline size_t fz_bytes(FzIn *f, void *out, size_t want) {
    size_t n = fz_left(f) < want ? fz_left(f) : want;
    if (n) memcpy(out, f->p + f->at, n);
    f->at += n;
    return n;
}
// A u16 length (reduced to 0..cap) and that many bytes, as many as there are left; how many.
static inline size_t fz_blob(FzIn *f, void *out, size_t cap) {
    size_t want = (size_t)fz_u16(f) % (cap + 1);
    return fz_bytes(f, out, want);
}

#define FZ_REQUIRE(cond, ...) do { \
        if (!(cond)) { \
            fprintf(stderr, "FUZZ INVARIANT FAILED %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__); \
            fputc('\n', stderr); \
            abort(); \
        } \
    } while (0)

// The fixed room every harness uses: the secret of tests/coop_vectors.txt, and what it makes.
#define FZ_ROOM_SECRET "H7K3WMBCDFGH234567"

// ---- the signature hook
// The engine (coop_state.c) and the save layer (coop_save.c) are compiled with -Dcoop_sign_check=fz_sign_check. EdDSA is
// not something a fuzzer can pass by mutating bytes, so a harness chooses what a check says: fz_sig_mode 0 asks the real
// check, 1 accepts every signature, 2 accepts the ones whose first byte is even.
extern int fz_sig_mode;
int fz_sign_check(const uint8_t sig[64], const uint8_t pk[32], const void *msg, size_t n);

// ---- the fake operating system (tests/fuzz/fuzz_net.c): single threaded, a clock the harness moves, random bytes from a fixed
// generator, and a UDP socket that keeps what is sent to it. coop.c, coop_relay.c and coop_portmap.c link against it.
extern uint64_t fz_now_ns;
static inline void fz_advance_ms(uint64_t ms) { fz_now_ns += ms * 1000000u; }
void fz_random_seed(uint64_t seed);
// Every datagram a session or relay sends goes to fz_udp_hook(from socket, to address, bytes, n) when it is set.
struct CoopUdp;
typedef void (*FzUdpHook)(void *user, const struct CoopUdp *from, const uint8_t to_ip[16], uint16_t to_port, const uint8_t *bytes, size_t n);
void fz_udp_hook(FzUdpHook fn, void *user);
// A datagram a session's next coop_udp_recv gives out, as if it came from from_ip:from_port; 0 when the queue (32) is full.
int fz_udp_push(struct CoopUdp *u, const uint8_t from_ip[16], uint16_t from_port, const uint8_t *bytes, size_t n);

// A line on stderr when the environment has FZ_LOG: what a harness did, for looking at one input (a crash, a seed).
int fz_logging(void);
#define FZ_NOTE(...) do { if (fz_logging()) { fprintf(stderr, "fz: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
