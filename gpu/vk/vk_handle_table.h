// A handle table's elements as a draw binds them: the rules both renderers apply per draw, the C++ renderer's
// stage_handles (vk_shader.cpp) and the shader translator's C interface (vk_lsr.cpp eval_handles), in one place. Not in
// the translator's stamp: none of it changes a translated program.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "shader_recompiler/shader_info.h"

namespace mkwvk {

// (vk_shader.cpp)
uint32_t handle_table_live(uint32_t count, uint32_t off0, uint32_t off1, uint64_t size, uint32_t n, uint32_t cap);
bool handle_table_count_on();

/// A handle program's constant-bank reads, through read(bank, offset): the words are the same for every element of a
/// table, so the first 16 asked are kept and answered again; any further ones are read each time
template <typename Read>
class HandleCbufWords {
public:
    explicit HandleCbufWords(Read read) : read_(read) {}
    uint32_t operator()(uint32_t bank, uint32_t offset) {
        for (size_t w = 0; w < known_; w++)
            if (words_[w].bank == bank && words_[w].offset == offset) return words_[w].value;
        const uint32_t value = read_(bank, offset);
        if (known_ < words_.size()) words_[known_++] = {bank, offset, value};
        return value;
    }

private:
    struct Word { uint32_t bank, offset, value; };
    std::array<Word, 16> words_{};
    size_t known_ = 0;
    Read read_;
};

/// Elements 0 .. count-1 of a handle program's table into out (0: no handle), the elements at and behind the game's own
/// count of its table 0 without being computed (handle_table_live, which says when a table is one). read_cbuf(bank,
/// offset) and read_storage(binding, offset): the words the program reads, a storage binding counted among the stage's
/// storage buffers; base_of(binding): the address that binding's offsets count from (0: none, or no such binding);
/// header(binding, size, words): its storage buffer's size and its first three words, read at once (false: not read).
/// Returns how many elements are the game's; capacity: its table's (0 where it is not one)
template <typename ReadCbuf, typename ReadStorage, typename BaseOf, typename Header>
uint32_t eval_handle_table(std::span<const uint32_t> code, uint32_t count, uint32_t* out, ReadCbuf& read_cbuf,
                           ReadStorage& read_storage, BaseOf& base_of, Header& header, uint32_t& capacity) {
    capacity = 0;
    const uint32_t live = [&]() -> uint32_t {
        if (count < 2 || !handle_table_count_on()) return count;
        // (the layout: the program run with each storage read's offset for its word, so no memory is read. One storage read
        // in each run (the program has no branches: a nested read shows as two); elements 0 and 1 give the record's size,
        // element 2 and the last must lie on the same line, so a masked or clamped index ((k & 7) * 96 + 16, min(k, 39) * 96
        // + 16), which would name live records from elements behind the count, is bound whole)
        uint32_t table = ~0U, reads = 0;
        const auto read_offset = [&](uint32_t binding, uint32_t offset) -> uint32_t {
            table = binding, ++reads;
            return offset;
        };
        const auto offset_of = [&](uint32_t k) -> std::optional<uint32_t> {
            reads = 0;
            const auto off = Shader::EvaluateHandleProgram(code, read_cbuf, read_offset, k);
            return reads == 1 ? off : std::nullopt;
        };
        const auto first = offset_of(0), second = offset_of(1);
        if (!first || !second || *second <= *first) return count;
        const uint32_t off0 = *first, off1 = *second;
        for (const uint32_t k : {2U, count - 1}) {
            if (k < 2 || k >= count) continue;
            const auto off = offset_of(k);
            if (!off || *off != off0 + k * (off1 - off0)) return count;
        }
        // (the layout first, as handle_table_live asks it: for a table of another shape nothing more is read)
        if (off0 < 16 || off0 - 16 >= off1 - off0) return count;
        const uint64_t base = base_of(table);
        if (!base || (base & 15)) return count;   // (the offsets are from the address rounded down to 16)
        // (words 0 to 2 in one read, and only from a read that succeeded: a failed one gives zeros, which would pass for an
        // empty table and leave every element unbound)
        uint64_t size = 0;
        uint32_t words[3]{};
        if (!header(table, size, words)) return count;
        capacity = words[2];
        return handle_table_live(count, off0, off1, size, words[0], capacity);
    }();
    for (uint32_t k = 0; k < live; k++) out[k] = Shader::EvaluateHandleProgram(code, read_cbuf, read_storage, k).value_or(0U);
    for (uint32_t k = live; k < count; k++) out[k] = 0;
    return live;
}

} // namespace mkwvk
