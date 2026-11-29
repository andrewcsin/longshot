// The C++ renderer's descriptor rules (vk_draw.cpp), for the shader translator's C interface (vk_lsr.cpp): a binding's
// view type and image format, which texture elements bind nothing, the bytes of a constant bank a stage reads and the
// bytes a uniform binding binds, and the components of a colour target a fragment stage writes, by the same functions
// the draws use, so the Rust renderer is told the C++ renderer's rules instead of keeping a copy. Not in the translator's
// stamp: none of it changes a translated program. What lsr.h reports of a program from these is in LSR_FACTS_FORMAT:
// a change to what one of them answers for a program changes that number, so a store of translations made with the old
// rules is not read as the new ones.
#pragma once

#include <cstdint>

#include "shader_recompiler/shader_info.h"

namespace mkwvk {

uint32_t descriptor_view_type(Shader::TextureType t);       // (VkImageViewType)
uint32_t descriptor_image_format(Shader::ImageFormat f);    // (VkFormat; VK_FORMAT_UNDEFINED: formatless)
/// Element k of a texture binds nothing (its handle word is a storage buffer's address; fragment stages only)
bool descriptor_binds_nothing(const Shader::Info& info, uint32_t vk_stage, const Shader::TextureDescriptor& d, uint32_t k);
/// The bytes of constant bank `index` a stage reads
uint32_t descriptor_uniform_bytes(const Shader::Info& info, uint32_t index);
/// The bytes a uniform binding of `bank` binds (uniform_range's rule; bound_size: a game buffer's, max_range: the
/// device's maxUniformBufferRange)
uint64_t descriptor_uniform_bind_bytes(uint32_t bank, uint32_t bytes_read, uint64_t c1_size, uint64_t bound_size, uint64_t max_range);
/// The components of colour target `target` a fragment stage writes (0: none; target_write_mask cuts the mask to them)
uint32_t descriptor_color_components(const Shader::Info& info, uint32_t target);

} // namespace mkwvk
