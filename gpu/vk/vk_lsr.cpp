// The shader translator's C interface (lsr.h) over its C++ face (vk_translate.h): opaque handles, plain facts, and no C++
// exception out of an entry. It holds no translation rule of its own (the translator's body is vk_shader.cpp, in the stamp;
// the descriptor rules are the C++ renderer's, vk_descriptor_facts.h); what it does is versioned by LSR_API_VERSION, what it
// says of a program by LSR_FACTS_FORMAT.
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/shader_info.h"

#include "lsr.h"
#include "vk_descriptor_facts.h"
#include "vk_handle_table.h"
#include "vk_translate.h"

struct LsrStage {
    std::unique_ptr<mkwvk::Code, void (*)(mkwvk::Code*)> code;
};
struct LsrProgram {
    mkwvk::lsr::Translated t;
    // (version 2's facts, made once when the program is: what the entries lend stays valid until program_free)
    std::vector<LsrBinding> bindings;
    std::vector<std::vector<uint8_t>> binds_nothing;   // (one per texture binding, its elements)
    LsrPush push{};
    std::vector<LsrStageInfo> stage_infos;
};

namespace {
using namespace mkwvk;

static_assert(sizeof(LsrStageFacts) == 24 && sizeof(LsrStages) == 48 && sizeof(LsrProgramFacts) == 64 &&
                  sizeof(LsrProgramStage) == 40,
              "lsr.h: no padding, the Rust mirror's sizes");
static_assert(sizeof(LsrBinding) == 96 && sizeof(LsrPush) == 56 && sizeof(LsrStageInfo) == 32 && sizeof(LsrHandleEnv) == 40,
              "lsr.h version 2: no padding, the Rust mirror's sizes");
static_assert(static_cast<uint32_t>(lsr::Outcome::Translated) == LSR_TRANSLATED &&
              static_cast<uint32_t>(lsr::Outcome::LeftOut) == LSR_LEFT_OUT && static_cast<uint32_t>(lsr::Outcome::Failed) == LSR_FAILED);

const char* caps_fault(const LsrCaps* caps) noexcept {
    if (!caps) return "no caps";
    // (no alignment under 16: vk_internal.h storage_binding_align)
    if (caps->storage_align < 16) return "a storage buffer alignment under 16";
    for (const uint8_t b : caps->reserved)
        if (b) return "the caps' reserved bytes not 0";
    // (every boolean 0 or 1: the bytes from denorm_preserve_f32 to depth_minus_w)
    const uint8_t* const flags = &caps->denorm_preserve_f32;
    for (const uint8_t* b = flags; b <= &caps->depth_minus_w; b++)
        if (*b > 1) return "a boolean of the caps not 0 or 1";
    // (2, the C++ renderer's check of the table against the search, records into its miss log, LSR_STORAGE_MISS_LOG,
    // which a caller of the table does not bind; the C++ renderer calls lsr::init itself)
    if (caps->table_loads > 1) return "table_loads other than 0 (search) or 1 (the guest page table alone)";
    if (caps->nan_guard > 1) return "nan_guard not 0 or 1";
    return lsr::mma_fault(*caps);
}

int init(const LsrCaps* caps, void (*log)(void* ctx, const char* line), void* log_ctx) noexcept {
    if (caps_fault(caps)) return -1;
    try {
        return lsr::init(*caps, log, log_ctx) ? 1 : 0;
    } catch (...) {   // (the profiles were not made: memory ran out)
        return -1;
    }
}

uint64_t stamp() noexcept {
    if (!lsr::ready()) return 0;
    try {
        return translator_stamp();
    } catch (...) {
        return 0;
    }
}

LsrStage* parse(const uint8_t* control, size_t control_size, const uint8_t* area, size_t area_size) noexcept {
    try {
        return new LsrStage{lsr::parse(control, control_size, area, area_size)};
    } catch (...) {
        return nullptr;
    }
}

void stage_facts(const LsrStage* stage, LsrStageFacts* out) noexcept {
    if (!out) return;
    *out = {};
    out->nvn_stage = -1;
    out->why = "no stage";
    if (!stage || !stage->code) return;
    const lsr::CodeFacts f = lsr::facts(*stage->code);
    out->key = f.key, out->nvn_stage = f.stage, out->ok = f.ok, out->header_only = f.header_only, out->why = f.why;
}

void stage_free(LsrStage* stage) noexcept { delete stage; }

/// A texel buffer's, texture's or image's handle source, as Eden's TexturePair has it (vk_draw.cpp handle_of): a handle
/// program, or a word ORed with a shifted second one, elements 1 << size_shift bytes apart
template <class D> void handle_source(LsrBinding& b, const D& d) {
    b.step = 1u << d.size_shift;
    if (d.handle_program != ~0U) {
        b.handle_kind = LSR_HANDLE_PROGRAM, b.handle_program = d.handle_program;
        return;
    }
    b.handle_kind = LSR_HANDLE_WORD, b.bank = d.cbuf_index, b.offset = d.cbuf_offset;
    if constexpr (requires { d.has_secondary; }) {
        if (d.has_secondary) {
            b.handle_kind = LSR_HANDLE_PAIR, b.shift = d.shift_left;
            b.bank2 = d.secondary_cbuf_index, b.offset2 = d.secondary_cbuf_offset, b.shift2 = d.secondary_shift_left;
        }
    }
}

/// A storage buffer's role (vk_draw.cpp build_descriptors' cases, in its order)
void storage_role(LsrBinding& b, const Shader::StorageBufferDescriptor& d) {
    b.bank = d.cbuf_index, b.offset = Shader::SimTurfStorageOrig(d);
    if (d.count == 1 && d.cbuf_index == 0 && d.cbuf_offset == 0xff0) {
        b.role = LSR_STORAGE_MISS_LOG;
    } else if (Shader::IsSimTurfStorage(d)) {
        b.role = LSR_STORAGE_SIM_TURF;
        b.role_bits = ((d.cbuf_offset & Shader::kSimTurfStoragePool) ? LSR_SIM_TURF_POOL : 0u) |
                      ((d.cbuf_offset & Shader::kSimTurfStorageCreator) ? LSR_SIM_TURF_CREATOR : 0u);
    } else if (d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3) {
        b.role = LSR_STORAGE_POINTER_TABLE;
    } else {
        b.role = d.count > 1 ? LSR_STORAGE_GLOBAL_TABLE : LSR_STORAGE_NVN_SLOT;
    }
    if (d.is_written) b.flags |= LSR_BINDING_WRITTEN;
}

/// A program's bindings, push block and stages' facts, in Eden's binding order (per stage: uniform, storage, texel, storage
/// texel, sampled, storage image; the SPIR-V's own decorations are the truth this walk is held to, tests/translator.rs)
void describe(LsrProgram& p) {
    uint32_t next = 0;
    const auto add = [&](uint32_t type, uint32_t count, size_t k, const lsr::TranslatedStage& st) -> LsrBinding& {
        LsrBinding& b = p.bindings.emplace_back();
        b.binding = next++, b.descriptor_type = type, b.count = count, b.vk_stage = st.vk_stage;
        b.stage_index = static_cast<uint32_t>(k), b.nvn_stage = st.nvn_stage, b.handle_program = ~0u;
        return b;
    };
    for (size_t k = 0; k < p.t.stages.size(); k++) {
        const lsr::TranslatedStage& st = p.t.stages[k];
        const Shader::Info& info = st.info;
        for (const auto& d : info.constant_buffer_descriptors) {
            LsrBinding& b = add(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, d.count, k, st);
            b.bank = d.index;
            for (uint32_t e = 0; e < d.count; e++) b.bytes_read = std::max(b.bytes_read, descriptor_uniform_bytes(info, d.index + e));
        }
        for (const auto& d : info.storage_buffers_descriptors) storage_role(add(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, d.count, k, st), d);
        for (const auto& d : info.texture_buffer_descriptors) handle_source(add(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, d.count, k, st), d);
        for (const auto& d : info.image_buffer_descriptors) {
            LsrBinding& b = add(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, d.count, k, st);
            handle_source(b, d);
            b.format = descriptor_image_format(d.format);
            b.flags |= (d.is_written ? LSR_BINDING_WRITTEN : 0u) | (d.is_read ? LSR_BINDING_READ : 0u) | (d.is_integer ? LSR_BINDING_INTEGER : 0u);
        }
        for (const auto& d : info.texture_descriptors) {
            LsrBinding& b = add(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, d.count, k, st);
            handle_source(b, d);
            b.texture_type = static_cast<uint32_t>(d.type), b.view_type = descriptor_view_type(d.type);
            b.flags |= (d.is_integer ? LSR_BINDING_INTEGER : 0u) | (d.is_depth ? LSR_BINDING_DEPTH : 0u) |
                       (d.is_multisample ? LSR_BINDING_MULTISAMPLE : 0u) | (d.type_fixed ? LSR_BINDING_TYPE_FIXED : 0u);
            std::vector<uint8_t>& none = p.binds_nothing.emplace_back(d.count);
            for (uint32_t e = 0; e < d.count; e++) none[e] = descriptor_binds_nothing(info, st.vk_stage, d, e) ? 1 : 0;
        }
        for (const auto& d : info.image_descriptors) {
            LsrBinding& b = add(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, d.count, k, st);
            handle_source(b, d);
            b.texture_type = static_cast<uint32_t>(d.type), b.view_type = descriptor_view_type(d.type);
            b.format = descriptor_image_format(d.format);
            b.flags |= (d.is_written ? LSR_BINDING_WRITTEN : 0u) | (d.is_read ? LSR_BINDING_READ : 0u) | (d.is_integer ? LSR_BINDING_INTEGER : 0u);
        }
    }
    // (the texture bindings' element bytes, lent from their own vectors, which no longer move)
    size_t t = 0;
    for (LsrBinding& b : p.bindings)
        if (b.descriptor_type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) b.binds_nothing = p.binds_nothing[t++].data();

    namespace spirv = Shader::Backend::SPIRV;
    LsrPush& push = p.push;
    push.size = spirv::MESH_FALLBACK_PUSH_END;
    push.render_area = spirv::RENDERAREA_LAYOUT_OFFSET;
    push.rescaling_textures = spirv::RESCALING_LAYOUT_WORDS_OFFSET;
    push.rescaling_images = static_cast<uint32_t>(offsetof(spirv::RescalingLayout, rescaling_images));
    push.down_factor = spirv::RESCALING_LAYOUT_DOWN_FACTOR_OFFSET;
    push.guest_pages = spirv::GUEST_PAGES_PUSH_OFFSET;
    push.task_first = spirv::MESH_FIRST_PUSH_OFFSET;
    push.fallback_payload = spirv::MESH_FALLBACK_PAYLOAD_PUSH_OFFSET;
    push.fallback_records = spirv::MESH_FALLBACK_RECORDS_PUSH_OFFSET;
    push.fallback_indirect = spirv::MESH_FALLBACK_INDIRECT_INPUT_PUSH_OFFSET;
    // (who reads the block, as the C++ renderer's ensure_layout decides that it pushes)
    for (const lsr::TranslatedStage& st : p.t.stages) {
        const Shader::Info& info = st.info;
        push.stages |= st.vk_stage;
        push.used |= info.uses_render_area || info.uses_rescaling_uniform || info.uses_global_memory ||
                     (st.vk_stage & VK_SHADER_STAGE_TASK_BIT_EXT) != 0;
        // (a superset, as the C++ renderer's push is, which carries the table whenever it pushes: any stage that uses global
        // memory, where the emitter loads it only in compute stages, graphics stages without the render area and the mesh
        // fallback's)
        if (info.uses_global_memory) push.contracts |= LSR_PUSH_GUEST_PAGES;
        if (st.vk_stage & VK_SHADER_STAGE_TASK_BIT_EXT) push.contracts |= LSR_PUSH_TASK_FIRST;
        LsrStageInfo& si = p.stage_infos.emplace_back();
        for (uint32_t g = 0; g < 32; g++) {
            si.inputs_read |= info.loads.Generic(g) ? 1u << g : 0u;
            si.outputs_stored |= info.stores.Generic(g) ? 1u << g : 0u;
        }
        for (uint32_t c = 0; c < 8; c++) si.color_components[c] = static_cast<uint8_t>(descriptor_color_components(info, c));
        bool written = false;
        for (const auto& d : info.storage_buffers_descriptors) written |= d.is_written;
        si.flags = (info.uses_global_memory ? LSR_STAGE_GLOBAL_MEMORY : 0u) | (info.uses_render_area ? LSR_STAGE_RENDER_AREA : 0u) |
                   (info.uses_rescaling_uniform ? LSR_STAGE_RESCALING : 0u) | (written ? LSR_STAGE_STORAGE_WRITTEN : 0u) |
                   (info.native_global_bounds ? LSR_STAGE_BARE_BOUNDS : 0u);
        si.lanes = (info.uses_subgroup_vote ? LSR_LANES_VOTE : 0u) | (info.uses_subgroup_mask ? LSR_LANES_MASK : 0u) |
                   (info.uses_subgroup_invocation_id ? LSR_LANES_INVOCATION_ID : 0u) |
                   (info.uses_subgroup_shuffles ? LSR_LANES_SHUFFLES : 0u) | (info.uses_quad_shuffles ? LSR_LANES_QUAD_SHUFFLES : 0u) |
                   (info.uses_cooperative_matrix ? LSR_LANES_MATRIX : 0u) | (info.uses_fswzadd ? LSR_LANES_FSWZADD : 0u);
        si.handle_programs = static_cast<uint32_t>(info.handle_programs.size());
    }
    if (p.t.fallback) push.used = 1, push.contracts |= LSR_PUSH_FALLBACK;
}

LsrProgram* translate(const LsrRequest* request, const LsrStages* stages, const LsrEnv* env) noexcept {
    try {
        auto program = std::make_unique<LsrProgram>();
        if (!request || !stages || !env) {
            program->t.why = "no request, stages or env";
            return program.release();
        }
        const auto code = [](const LsrStage* s) -> const Code* { return s ? s->code.get() : nullptr; };
        lsr::Stages in;
        in.vertex = code(stages->vertex), in.fragment = code(stages->fragment), in.compute = code(stages->compute);
        in.task = code(stages->task), in.mesh = code(stages->mesh), in.primitive = code(stages->primitive);
        program->t = lsr::translate(*request, in, *env);
        if (program->t.outcome == lsr::Outcome::Translated) describe(*program);
        return program.release();
    } catch (...) {   // (memory ran out)
        return nullptr;
    }
}

void program_facts(const LsrProgram* program, LsrProgramFacts* out) noexcept {
    if (!out) return;
    *out = {};
    out->outcome = LSR_FAILED;
    out->why = "no program";
    if (!program) return;
    const lsr::Translated& t = program->t;
    out->outcome = static_cast<uint32_t>(t.outcome);
    out->stage_count = static_cast<uint32_t>(t.stages.size());
    for (int i = 0; i < 3; i++) out->workgroup[i] = t.workgroup[i];
    out->shared_memory = t.shared_memory;
    out->texture_questions = static_cast<uint32_t>(t.texture_questions);
    out->fallback = t.fallback, out->fallback_task = t.fallback_task, out->fallback_topology = t.fallback_topology;
    out->fallback_vertices_per_workgroup = t.fallback_vertices_per_workgroup, out->fallback_record_words = t.fallback_record_words;
    out->fallback_payload_words = t.fallback_payload_words, out->fallback_task_threads = t.fallback_task_threads;
    out->why = t.why.c_str();
}

int program_stage(const LsrProgram* program, uint32_t i, LsrProgramStage* out) noexcept {
    if (!program || !out || i >= program->t.stages.size()) return 0;
    const lsr::TranslatedStage& st = program->t.stages[i];
    *out = {st.vk_stage, st.nvn_stage, st.spirv.data(), st.spirv.size(), st.c1.data(), st.c1.size()};
    return 1;
}

void program_free(LsrProgram* program) noexcept { delete program; }

/// A struct of ours into a caller's of `size` bytes: as much of it as fits, the rest of the caller's zero (a caller built
/// against an older lsr.h has a shorter struct, one built against a newer one a longer struct)
template <typename T>
void put(void* to, size_t size, const T& value) {
    std::memcpy(to, &value, std::min(size, sizeof(T)));
    if (size > sizeof(T)) std::memset(static_cast<uint8_t*>(to) + sizeof(T), 0, size - sizeof(T));
}

uint32_t program_bindings(const LsrProgram* program, size_t stride, LsrBinding* out, uint32_t capacity) noexcept {
    if (!program) return 0;
    const auto n = static_cast<uint32_t>(program->bindings.size());
    if (out && stride)
        for (uint32_t i = 0; i < std::min(n, capacity); i++) put(reinterpret_cast<uint8_t*>(out) + i * stride, stride, program->bindings[i]);
    return n;
}

void program_push(const LsrProgram* program, size_t size, LsrPush* out) noexcept {
    if (out && size) put(out, size, program ? program->push : LsrPush{});
}

int program_stage_info(const LsrProgram* program, uint32_t i, size_t size, LsrStageInfo* out) noexcept {
    if (!program || !out || !size || i >= program->stage_infos.size()) return 0;
    put(out, size, program->stage_infos[i]);
    return 1;
}

uint64_t uniform_bind_bytes(uint32_t bank, uint32_t bytes_read, uint64_t c1_size, uint64_t bound_size, uint64_t max_range) noexcept {
    return descriptor_uniform_bind_bytes(bank, bytes_read, c1_size, bound_size, max_range);
}

int program_handle_code(const LsrProgram* program, uint32_t i, uint32_t index, const uint32_t** words, size_t* count) noexcept {
    if (!program || !words || !count || i >= program->t.stages.size()) return 0;
    const auto& programs = program->t.stages[i].info.handle_programs;
    if (index >= programs.size()) return 0;
    *words = programs[index].data(), *count = programs[index].size();
    return 1;
}

int eval_handles(const uint32_t* code, size_t words, uint32_t count, const LsrHandleEnv* env, uint32_t* out) noexcept {
    if (!code || !env || !env->read_cbuf || !env->read_storage || !env->storage_base || !env->storage_header || (count && !out))
        return 0;
    // (stage_handles' rule over the env's answers: vk_handle_table.h)
    HandleCbufWords read_cbuf{[env](uint32_t bank, uint32_t offset) { return env->read_cbuf(env->ctx, bank, offset); }};
    const auto read_storage = [env](uint32_t binding, uint32_t offset) { return env->read_storage(env->ctx, binding, offset); };
    const auto base_of = [env](uint32_t binding) { return env->storage_base(env->ctx, binding); };
    const auto header = [env](uint32_t binding, uint64_t& size, uint32_t (&head)[3]) {
        return env->storage_header(env->ctx, binding, &size, head) != 0;
    };
    uint32_t capacity = 0;
    eval_handle_table({code, words}, count, out, read_cbuf, read_storage, base_of, header, capacity);
    return 1;
}

constexpr LsrApi kApi{LSR_API_VERSION, sizeof(LsrApi), init,          stamp,         parse,           stage_facts,
                      stage_free,      translate,       program_facts, program_stage, program_free,    program_bindings,
                      program_push,    program_stage_info, program_handle_code, eval_handles, uniform_bind_bytes, caps_fault};

} // namespace

// (a table serves every version from LSR_API_OLDEST up to its own: it only grows at its end, and a caller reads no further than
// its version's; a version that changed a struct in place is the oldest it serves)
extern "C" const LsrApi* lsr_api(uint32_t version) {
    return version >= LSR_API_OLDEST && version <= LSR_API_VERSION ? &kApi : nullptr;
}
