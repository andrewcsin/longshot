// (longshot, Widen8: widen8.h) One thread's work, shared with the CPU test (tests/widen8_test.cpp compiles it as C++): indices 2t and
// 2t + 1 of the pc.n from byte pc.src_byte of src_words, widened into word t of dst_words, the first in the low half (an odd count's
// last word: its high half 0, never read). pc.restart 1: restart's form (0xFF to 0xFFFF, MoltenVK's kernel); 0: zero-extended (NVN's
// 0xFF with restart off), the 0xFF met added to census word pc.census (log-only). C and GLSL alike
uint widen8_index(uint k) {
    uint a = pc.src_byte + k;
    return (src_words[a >> 2u] >> ((a & 3u) * 8u)) & 0xFFu;
}
uint widen8_form(uint b) {
    return pc.restart != 0u && b == 0xFFu ? 0xFFFFu : b;
}
void widen8_pair(uint t) {
    uint k = t * 2u;
    if (k >= pc.n) return;
    uint lo = widen8_index(k);
    uint hi = k + 1u < pc.n ? widen8_index(k + 1u) : 0u;
    uint ff = (lo == 0xFFu ? 1u : 0u) + (hi == 0xFFu ? 1u : 0u);
    if (pc.restart == 0u && ff != 0u) atomicAdd(census_words[pc.census], ff);
    dst_words[t] = widen8_form(lo) | (widen8_form(hi) << 16u);
}
