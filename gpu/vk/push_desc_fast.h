#pragma once
// Fast descriptor-binding structures for gpu/vk/vk_draw.cpp (RX_VK_PUSH_DESC_FAST):
// PushedFast: flat shadow buffer + inline WriteMeta (up to 64 writes) replacing Pushed::words/at + words_same_store.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace mkwvk::push_desc_fast {

inline constexpr uint32_t kInlineWrites = 64;

inline uint8_t desc_write_kind(const VkWriteDescriptorSet& w) {
    if (w.pBufferInfo) return 1;
    if (w.pImageInfo) return 2;
    if (w.pTexelBufferView) return 3;
    return 0;
}

inline uint32_t desc_write_per(uint8_t kind) {
    return kind == 1 ? 3u : kind == 2 ? 2u : kind == 3 ? 1u : 0u;
}

struct WriteMeta {
    uint32_t word_off = 0;
    uint32_t word_count = 0;   // descriptorCount * per
    uint64_t header = 0;       // ((uint64_t)(uint32_t)descriptorType << 32) | dstBinding
    uint32_t count = 0;
    uint8_t kind = 0;          // 1=buf(3), 2=img(2), 3=view(1), 0=none(0)
};

struct PushedFast {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    size_t n_writes = 0;
    WriteMeta meta_inline[kInlineWrites]{};
    std::vector<WriteMeta> meta_heap;
    std::vector<uint64_t> words;

    WriteMeta* meta_ptr() { return n_writes <= kInlineWrites ? meta_inline : meta_heap.data(); }
    const WriteMeta* meta_ptr() const { return n_writes <= kInlineWrites ? meta_inline : meta_heap.data(); }

    void invalidate() { cmd = VK_NULL_HANDLE; }

    static void copy_payload(const VkWriteDescriptorSet& w, uint8_t kind, uint64_t* dst) {
        const uint32_t count = w.descriptorCount;
        if (kind == 1) {
            const VkDescriptorBufferInfo* b = w.pBufferInfo;
            for (uint32_t k = 0; k < count; k++) {
                dst[0] = (uint64_t)b[k].buffer;
                dst[1] = b[k].offset;
                dst[2] = b[k].range;
                dst += 3;
            }
        } else if (kind == 2) {
            const VkDescriptorImageInfo* im = w.pImageInfo;
            for (uint32_t k = 0; k < count; k++) {
                dst[0] = (uint64_t)im[k].sampler;
                dst[1] = (uint64_t)im[k].imageView;
                dst += 2;
            }
        } else if (kind == 3) {
            const VkBufferView* bv = w.pTexelBufferView;
            for (uint32_t k = 0; k < count; k++) {
                dst[k] = (uint64_t)bv[k];
            }
        }
    }

    void store_full(VkCommandBuffer c, VkPipelineLayout l, const VkWriteDescriptorSet* writes, size_t n) {
        cmd = c;
        layout = l;
        n_writes = n;
        if (n > kInlineWrites) meta_heap.resize(n);
        WriteMeta* m = meta_ptr();
        size_t total_words = 0;
        for (size_t i = 0; i < n; i++) {
            const VkWriteDescriptorSet& w = writes[i];
            const uint8_t kind = desc_write_kind(w);
            const uint32_t wcount = w.descriptorCount * desc_write_per(kind);
            m[i].word_off = (uint32_t)total_words;
            m[i].word_count = wcount;
            m[i].header = ((uint64_t)(uint32_t)w.descriptorType << 32) | w.dstBinding;
            m[i].count = w.descriptorCount;
            m[i].kind = kind;
            total_words += wcount;
        }
        words.resize(total_words);
        uint64_t* base = words.data();
        for (size_t i = 0; i < n; i++) {
            copy_payload(writes[i], m[i].kind, base + m[i].word_off);
        }
    }

    // Matches draw_key.h words_same_store() 1:1:
    // Returns 1 if identical, 0 if changed (and updates stored state), -1 if word count differs (nothing touched).
    int compare_and_store_write(size_t i, const VkWriteDescriptorSet& w) {
        WriteMeta& m = meta_ptr()[i];
        const uint8_t kind = desc_write_kind(w);
        const uint32_t per = desc_write_per(kind);
        const uint32_t wcount = w.descriptorCount * per;
        if (wcount != m.word_count) return -1;
        const uint64_t hdr = ((uint64_t)(uint32_t)w.descriptorType << 32) | w.dstBinding;
        uint64_t diff = m.header ^ hdr;
        m.header = hdr;
        m.count = w.descriptorCount;
        m.kind = kind;
        uint64_t* dst = words.data() + m.word_off;
        const uint32_t count = w.descriptorCount;
        if (kind == 1) {
            const VkDescriptorBufferInfo* b = w.pBufferInfo;
            for (uint32_t k = 0; k < count; k++) {
                const uint64_t v0 = (uint64_t)b[k].buffer;
                const uint64_t v1 = b[k].offset;
                const uint64_t v2 = b[k].range;
                diff |= (dst[0] ^ v0) | (dst[1] ^ v1) | (dst[2] ^ v2);
                dst[0] = v0;
                dst[1] = v1;
                dst[2] = v2;
                dst += 3;
            }
        } else if (kind == 2) {
            const VkDescriptorImageInfo* im = w.pImageInfo;
            for (uint32_t k = 0; k < count; k++) {
                const uint64_t v0 = (uint64_t)im[k].sampler;
                const uint64_t v1 = (uint64_t)im[k].imageView;
                diff |= (dst[0] ^ v0) | (dst[1] ^ v1);
                dst[0] = v0;
                dst[1] = v1;
                dst += 2;
            }
        } else if (kind == 3) {
            const VkBufferView* bv = w.pTexelBufferView;
            for (uint32_t k = 0; k < count; k++) {
                const uint64_t v0 = (uint64_t)bv[k];
                diff |= dst[k] ^ v0;
                dst[k] = v0;
            }
        }
        return diff == 0 ? 1 : 0;
    }

    bool words_match_legacy(const std::vector<uint64_t>& leg_words, const std::vector<uint32_t>& leg_at, size_t leg_n) const {
        if (n_writes != leg_n || n_writes != leg_at.size()) return false;
        const WriteMeta* m = meta_ptr();
        for (size_t i = 0; i < n_writes; i++) {
            const size_t lo = leg_at[i];
            const size_t hi = (i + 1 < leg_at.size()) ? leg_at[i + 1] : leg_words.size();
            if (hi <= lo || (hi - lo) != (size_t)1 + m[i].word_count) return false;
            if (leg_words[lo] != m[i].header) return false;
            const uint64_t* p = words.data() + m[i].word_off;
            for (uint32_t k = 0; k < m[i].word_count; k++) {
                if (leg_words[lo + 1 + k] != p[k]) return false;
            }
        }
        return true;
    }
};

} // namespace mkwvk::push_desc_fast
