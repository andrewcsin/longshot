// Fuzzer of the renderer's shader translation (gpu/vk/vk_shader.cpp's parse_code, Env, translate and EmitSPIRV): a native NVN2
// (Ampere) program, as a hostile game process could hand it over, is captured, lowered to Maxwell (LowerToMaxwell), translated
// (Flow::CFG, TranslateProgram) and emitted as SPIR-V (EmitSPIRV). A Shader::Exception or std::exception is a refused program,
// as in the renderer; a crash, a sanitizer report, a hang or a memory blowup is a finding.
//
// Input (tests/test_shader_fuzz.py writes the seeds; synthetic only):
//   [0]       stage: % 5 -> vertex (VertexB), fragment, compute, task, mesh
//   [1]       profile and environment switches (bits: warp64, f16, int64 atomics, float atomic add, fragment shuffle fallback,
//             separate denorm modes, handle tables, native matrix multiply)
//   [2..3]    the texture answers' seed
//   [4..7]    shared memory bytes (as the control section gives it: not bounded by the renderer)
//   [8..13]   workgroup size, 3 x u16 (max(1, n), as Env::WorkgroupSize; capped as parse_code caps it unless byte 1 has 0x80)
//   [14..15]  local memory bytes (bounded at 64 KiB, as parse_code)
//   [16..27]  mesh registers, 3 x u32 (task and mesh)
//   [28..107] the 0x50-byte program header (graphics stages; zeros for compute)
//   [108..171] c1, 16 words
//   [172..]   native instructions, 16 bytes each
// Built with -DSHADER_FUZZ_REPLAY (no libFuzzer): shader_fuzz_replay <files or folders...> runs each input once, and
// --random N [--seed S] runs N inputs made from the seeds by random mutations.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#ifdef SHADER_FUZZ_SPIRV_VAL
#include <map>
#include <spirv-tools/libspirv.hpp>
#endif
#include "../../gpu/vk/record_bounds.h"   // (compute_caps, as parse_code applies it)
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/exception.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/program_address_map.h"
#include "shader_recompiler/frontend/ampere/program_capture.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/program_header.h"
#include "shader_recompiler/runtime_info.h"

namespace {

constexpr size_t kHeaderAt = 28, kC1At = kHeaderAt + 0x50, kCodeAt = kC1At + 64;
constexpr size_t kMaxInstructions = 4096;   // (libFuzzer's -max_len bounds it first)
static_assert(sizeof(Shader::ProgramHeader) == 0x50);

struct Reader {
    const uint8_t* data;
    size_t size;
    uint32_t u32(size_t at) const {
        uint32_t v = 0;
        for (size_t i = 0; i < 4; i++) v |= (at + i < size ? uint32_t{data[at + i]} : 0u) << (8 * i);
        return v;
    }
    uint16_t u16(size_t at) const { return static_cast<uint16_t>(u32(at)); }
    uint8_t u8(size_t at) const { return at < size ? data[at] : 0; }
};

/// What the renderer's Env answers, from the input instead of the game's state
class FuzzEnv final : public Shader::Environment {
public:
    FuzzEnv(Shader::Stage st, const std::vector<uint64_t>& c, const Reader& in, uint32_t texture_bound)
        : code{c}, r{in}, bound{texture_bound} {
        stage = st;
        start_address = st == Shader::Stage::Compute ? static_cast<u32>(sizeof(Shader::ProgramHeader)) : 0;
        if (st != Shader::Stage::Compute) {
            std::memcpy(&sph, code.data(), sizeof sph);
            local_memory = static_cast<uint32_t>(sph.LocalMemorySize()) + sph.common3.shader_local_memory_crs_size;
        } else {
            local_memory = std::min<uint32_t>(r.u16(14), 64u << 10);
        }
        shared = r.u32(4);
        for (int i = 0; i < 3; i++) wg[i] = std::max<uint32_t>(1, r.u16(8 + 2 * i));
        // (as vk_shader.cpp's parse_code: the workgroup and shared memory at a device's limits, record_bounds.h compute_caps;
        // here a common desktop GPU's. Byte 1's 0x80 leaves them raw, for TranslateProgram's own refusal)
        if (!(r.u8(1) & 0x80)) {
            const uint32_t wmax[3] = {1024, 1024, 64};
            mkwvk::compute_caps(wg.data(), shared, wmax, 1024, 48u << 10);
        }
        seed = r.u16(2);
        for (int i = 0; i < 16; i++) c1[i] = r.u32(kC1At + 4 * i);
        is_proprietary_driver = true;
    }
    void set_mesh(const std::array<u32, 3>& regs) { mesh_registers = regs; }

    u64 ReadInstruction(u32 address) override { return address / 8 < code.size() ? code[address / 8] : 0; }
    u32 TranslateProgramAddress(u32 address) const override {
        if (const auto t = Shader::Ampere::NativeProgramAddress(code, address)) return *t;
        throw Shader::RuntimeError("indirect branch to native address {:#x}, not in the program", address);
    }
    u32 ReadCbufValue(u32 index, u32 offset) override {
        if (index == 1) return offset / 4 < 16 ? c1[offset / 4] : 0;
        // (driver banks and bound buffers: a word made from where it is, so tracked handles and pointers vary)
        return mix(index * 0x10001u + offset);
    }
    Shader::TextureType ReadTextureType(u32 handle) override {
        return static_cast<Shader::TextureType>(mix(handle) % Shader::NUM_TEXTURE_TYPES);
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override { return Shader::TexturePixelFormat{}; }
    bool IsTexturePixelFormatInteger(u32 handle) override { return (mix(handle ^ 0x5a5a) & 1) != 0; }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override {
        if (bound != ~0u) return bound;
        return stage == Shader::Stage::Compute ? 0 : 2;
    }
    u32 LocalMemorySize() const override { return local_memory; }
    u32 SharedMemorySize() const override { return shared; }
    std::array<u32, 3> WorkgroupSize() const override { return wg; }
    bool HasHLEMacroState() const override { return stage == Shader::Stage::VertexA || stage == Shader::Stage::VertexB; }
    bool HasNativeInstructions() const override { return true; }
    bool IsNativeProgram() const override { return true; }
    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        return index != 1 && (mix(index * 31 + offset + 7) & 3) != 0;
    }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32 bank, u32 offset) override {
        if (bank != 0 || !HasHLEMacroState()) return std::nullopt;
        switch (offset) {
        case 0x640: return Shader::ReplaceConstant::BaseVertex;
        case 0x644: return Shader::ReplaceConstant::BaseInstance;
        case 0x648: return Shader::ReplaceConstant::DrawID;
        default: return std::nullopt;
        }
    }
    void Dump(u64, u64) override {}

private:
    uint32_t mix(uint32_t x) const {
        x ^= seed * 0x9e3779b9u;
        x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu, x ^= x >> 16;
        return x;
    }
    const std::vector<uint64_t>& code;
    Reader r;
    uint32_t bound, local_memory = 0, shared = 0, seed = 0;
    std::array<u32, 3> wg{};
    std::array<u32, 16> c1{};
};

Shader::Profile make_profile(uint8_t f, Shader::Stage stage) {
    Shader::Profile p{};
    p.supported_spirv = 0x00010600;
    p.unified_descriptor_binding = true;
    p.support_descriptor_aliasing = true;
    p.support_int8 = p.support_int16 = p.support_int64 = true;
    p.support_uniform_and_storage_buffer_8bit = p.support_storage_buffer_8bit = true;
    p.support_uniform_and_storage_buffer_16bit = p.support_storage_buffer_16bit = true;
    p.support_vertex_instance_id = false;
    p.support_float_controls = true;
    p.support_separate_denorm_behavior = p.support_separate_rounding_mode = (f & 0x20) != 0;
    p.support_fp32_denorm_preserve = p.support_fp32_denorm_flush = (f & 0x20) != 0;
    p.support_fp16_signed_zero_nan_preserve = p.support_fp32_signed_zero_nan_preserve = true;
    p.support_vote = true;
    p.supported_subgroup_stages = 0x1ff;
    p.support_viewport_index_layer_non_geometry = true;
    p.support_typeless_image_loads = true;
    p.support_demote_to_helper_invocation = true;
    p.support_int64_atomics = (f & 0x04) != 0;
    p.support_float32_atomic_add = (f & 0x08) != 0;
    p.support_derivative_control = true;
    p.support_native_ndc = false;
    p.support_scaled_attributes = false;
    p.support_multi_viewport = true;
    p.support_sampled_image_array_nonuniform_indexing = true;
    p.support_storage_image_array_nonuniform_indexing = true;
    p.support_uniform_texel_buffer_array_nonuniform_indexing = true;
    p.support_storage_texel_buffer_array_nonuniform_indexing = true;
    // (profile_pinned for compute: 32 lanes; the graphics stages as the flag says)
    p.warp_size_potentially_larger_than_guest = stage != Shader::Stage::Compute && (f & 0x01) != 0;
    p.lower_left_origin_mode = false;
    p.need_declared_frag_colors = false;
    p.max_subgroup_size = p.warp_size_potentially_larger_than_guest ? 64 : 32;
    p.has_broken_spirv_fragment_shuffle = (f & 0x10) != 0;
    p.need_mesh_num_workgroups = false;
    p.need_gather_subpixel_offset = (f & 0x10) != 0;
    p.min_ssbo_alignment = 64;
    return p;
}

Shader::HostTranslateInfo host_info(uint8_t f) {
    Shader::HostTranslateInfo h{};
    h.support_handle_table_arrays = (f & 0x40) != 0;
    h.support_float64 = true;
    h.support_float16 = (f & 0x02) != 0;
    h.support_int64 = true;
    h.needs_demote_reorder = false;
    h.support_snorm_render_buffer = true;
    h.support_viewport_index_layer = true;
    h.min_ssbo_alignment = 64;
    h.support_geometry_shader_passthrough = false;
    h.support_conditional_barrier = true;
    return h;
}

struct Pools {
    Shader::ObjectPool<Shader::IR::Inst> insts{8192};
    Shader::ObjectPool<Shader::IR::Block> blocks{32};
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_blocks{32};
};

const bool verbose = std::getenv("SHADER_FUZZ_VERBOSE") != nullptr;   // (each input's outcome on stderr)
#ifdef SHADER_FUZZ_SPIRV_VAL
// (spirv-val on every module emitted: what the driver would be handed. An invalid module is counted by its message's first
// words, the first input of each kept in SHADER_FUZZ_INVALID_DIR; SHADER_FUZZ_STRICT=1 makes it a finding. The counts are
// printed at exit: "spirv-val: N modules, M invalid (K kinds)")
struct ValStats {
    uint64_t modules = 0, invalid = 0;
    std::map<std::string, uint64_t> kinds;
    ~ValStats() {
        std::fprintf(stderr, "spirv-val: %llu modules, %llu invalid (%zu kinds)\n", (unsigned long long)modules,
                     (unsigned long long)invalid, kinds.size());
        for (const auto& [k, n] : kinds) std::fprintf(stderr, "  %6llu  %s\n", (unsigned long long)n, k.c_str());
    }
};
ValStats val_stats;
void validate(const std::vector<uint32_t>& spirv, const uint8_t* data, size_t size) {
    static spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
    static const bool strict = std::getenv("SHADER_FUZZ_STRICT") && std::getenv("SHADER_FUZZ_STRICT")[0] == '1';
    static const char* keep = std::getenv("SHADER_FUZZ_INVALID_DIR");
    std::string message;
    tools.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&, const char* m) {
        if (message.empty() && m) message = m;
    });
    val_stats.modules++;
    spvtools::ValidatorOptions options;
    options.SetScalarBlockLayout(true);   // (the renderer's device has it: its buffers' layouts)
    if (tools.Validate(spirv.data(), spirv.size(), options)) return;
    val_stats.invalid++;
    const std::string kind = message.substr(0, std::min<size_t>(message.find_first_of("0123456789%\n"), 90));
    if (!val_stats.kinds[kind]++ && keep) {
        char name[64];
        std::snprintf(name, sizeof name, "/invalid-%zu.bin", val_stats.kinds.size());
        if (FILE* f = std::fopen((std::string(keep) + name).c_str(), "wb")) std::fwrite(data, 1, size, f), std::fclose(f);
    }
    if (verbose) std::fprintf(stderr, "spirv-val: %s\n", message.c_str());
    if (strict) __builtin_trap();
}
#endif

void run_one(const uint8_t* data, size_t size) {
    if (size < kCodeAt + 16) return;
    const Reader r{data, size};
    using Shader::Stage;
    static constexpr Stage stages[] = {Stage::VertexB, Stage::Fragment, Stage::Compute, Stage::Task, Stage::Mesh};
    const Stage stage = stages[r.u8(0) % 5];
    const bool graphics = stage != Stage::Compute;
    const uint8_t f = r.u8(1);

    // parse_code: the capture, then the lowering
    using Shader::Ampere::Instruction;
    std::vector<Instruction> native;
    Shader::Ampere::ProgramCaptureState capture;
    for (uint32_t i = 0; kCodeAt + (i + 1) * sizeof(Instruction) <= size && i < kMaxInstructions; i++) {
        Instruction& insn = native.emplace_back();
        std::memcpy(&insn, data + kCodeAt + i * sizeof(Instruction), sizeof insn);
        const auto res = capture.Observe(insn, i);
        if (res == Shader::Ampere::ProgramCaptureState::Result::InvalidTarget) {
            native.pop_back();
            break;
        }
        if (res == Shader::Ampere::ProgramCaptureState::Result::Complete) break;
    }
    Shader::Ampere::native_matrix_multiply = !graphics && (f & 0x80) != 0;
    const auto lowered = Shader::Ampere::LowerToMaxwell(native);
    if (!lowered) {
        if (verbose) std::fprintf(stderr, "not lowered at +%#x: %s\n", lowered.error_offset, std::string(lowered.error).c_str());
        return;
    }
    std::vector<uint64_t> code(sizeof(Shader::ProgramHeader) / 8, 0);
    if (graphics) std::memcpy(code.data(), data + kHeaderAt, sizeof(Shader::ProgramHeader));
    for (const uint64_t instruction : lowered.instructions) {
        if (code.size() * 8 % 32 == 0) code.push_back(0);
        code.push_back(instruction);
    }
    code.push_back(0);
    Shader::Ampere::AppendNativeAddressMap(code, lowered.source_instruction_offsets);

    // translate()
    FuzzEnv env{stage, code, r, lowered.required_texture_buffer};
    const bool one_exit = stage == Stage::Task || stage == Stage::Mesh;
    if (one_exit) env.set_mesh({r.u32(16), r.u32(20), r.u32(24)});
    Pools pools;
    Shader::Maxwell::Flow::CFG cfg{env, pools.flow_blocks,
                                   env.StartAddress() + (graphics ? static_cast<u32>(sizeof(Shader::ProgramHeader)) : 0u),
                                   one_exit};
    Shader::IR::Program program = Shader::Maxwell::TranslateProgram(pools.insts, pools.blocks, env, cfg, host_info(f));

    // EmitSPIRV, with a runtime info as the renderer's
    Shader::RuntimeInfo rt{};
    if (stage == Stage::VertexB) {
        if (!program.info.stores[Shader::IR::Attribute::PointSize]) rt.fixed_state_point_size = 1.0f;
        rt.previous_stage_stores.mask.set();
        rt.convert_depth_mode = (f & 0x01) != 0;
    } else if (stage == Stage::Fragment || stage == Stage::Task || stage == Stage::Mesh) {
        rt.previous_stage_stores.mask.set();
    }
    Shader::Backend::Bindings bindings{};
    const std::vector<uint32_t> spirv = Shader::Backend::SPIRV::EmitSPIRV(make_profile(f, stage), rt, program, bindings);
    if (verbose) std::fprintf(stderr, "stage %d: %zu SPIR-V words\n", static_cast<int>(stage), spirv.size());
    if (spirv.size() < 5 || spirv[0] != 0x07230203u) __builtin_trap();   // (a module without its header: a finding too)
#ifdef SHADER_FUZZ_SPIRV_VAL
    validate(spirv, data, size);
#endif
}

int run_caught(const uint8_t* data, size_t size) {
    try {
        run_one(data, size);
    } catch (const std::exception& e) {   // (Shader::Exception too: the renderer refuses the program, no finding)
        if (verbose) std::fprintf(stderr, "refused: %s\n", e.what());
    }
    return 0;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    return run_caught(data, size);
}

#ifdef SHADER_FUZZ_REPLAY
namespace {
std::vector<uint8_t> read_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
}   // namespace

int main(int argc, char** argv) {
    std::vector<std::vector<uint8_t>> inputs;
    long random = 0;
    unsigned long seed = 1;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--random" && i + 1 < argc) random = std::strtol(argv[++i], nullptr, 0);
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoul(argv[++i], nullptr, 0);
        else if (std::filesystem::is_directory(a)) {
            std::vector<std::filesystem::path> files;
            for (const auto& e : std::filesystem::directory_iterator(a))
                if (e.is_regular_file()) files.push_back(e.path());
            std::sort(files.begin(), files.end());
            for (const auto& p : files) inputs.push_back(read_file(p));
        } else {
            inputs.push_back(read_file(a));
        }
    }
    for (const auto& in : inputs) run_caught(in.data(), in.size());
    std::mt19937_64 rng(seed);
    for (long n = 0; n < random && !inputs.empty(); n++) {
        std::vector<uint8_t> in = inputs[rng() % inputs.size()];
        const int edits = 1 + static_cast<int>(rng() % 8);
        for (int e = 0; e < edits && !in.empty(); e++) {
            switch (rng() % 4) {
            case 0: in[rng() % in.size()] ^= static_cast<uint8_t>(1u << (rng() % 8)); break;   // a bit
            case 1: in[rng() % in.size()] = static_cast<uint8_t>(rng()); break;                  // a byte
            case 2:   // a whole instruction from another place in the program
                if (in.size() >= kCodeAt + 32) {
                    const size_t count = (in.size() - kCodeAt) / 16;
                    std::memcpy(&in[kCodeAt + 16 * (rng() % count)], &in[kCodeAt + 16 * (rng() % count)], 16);
                }
                break;
            default:   // a random instruction, before the last one
                if (in.size() >= kCodeAt + 16) {
                    uint8_t w[16];
                    for (auto& b : w) b = static_cast<uint8_t>(rng());
                    in.insert(in.end() - 16, w, w + 16);
                }
            }
        }
        run_caught(in.data(), in.size());
    }
    std::printf("shader_fuzz_replay: %zu inputs, %ld random\n", inputs.size(), random);
    return 0;
}
#endif
