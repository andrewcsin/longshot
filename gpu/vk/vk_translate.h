// The shader translator's C++ face: NVN2 stages to SPIR-V with Eden's recompiler, told of the GPU once (LsrCaps) and asking
// the draw through LsrEnv, making no Vulkan object and keeping nothing (its body: vk_shader.cpp). The C++ renderer calls it
// directly; lsr.h (vk_lsr.cpp) is the C interface over it for the Rust renderer. In the translator's stamp
// (builder/crates/build-compile/src/generated/shader_stamp.rs): what a translation gives back is declared here.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "shader_recompiler/shader_info.h"
#include "lsr_types.h"

namespace mkwvk {

struct Code;   // (a stage's package, read and lowered: vk_shader.cpp)

namespace lsr {

static_assert(sizeof(LsrMma) == 40 && sizeof(LsrCaps) == 120 && sizeof(LsrRequest) == 56,
              "lsr_types.h: no padding, the Rust mirror's sizes");

/// Why caps.mma (with native_mma and float16) is no device's, or null: a path or form not known, a setting of another
/// path, staging or 16x16x16 tiles without full subgroups and a shared-memory size, an f16 path without f16, an order that
/// is no permutation (16x8x16) or not the identity (elsewhere), a flag not 0 or 1, reserved bytes not 0
const char* mma_fault(const LsrCaps& caps);
/// The device facts every later translation is made for, and where log lines go while no renderer of this library runs
/// (sink null: the host's log, or nowhere). Once a process: the profiles are built from the first caps and kept, and
/// Eden's matrix settings (mma_layout.h, process-wide too) are set from caps.mma, which must be one mma_fault takes; the
/// first sink stays. False: given before, with other caps (nothing changed)
bool init(const LsrCaps& caps, void (*sink)(void* ctx, const char* line) = nullptr, void* sink_ctx = nullptr);
/// Whether init took caps
bool ready();
/// The caps init was given (zero before it)
const LsrCaps& caps();

/// What a stage parsed into, for a caller that holds Codes by handle (vk_lsr.cpp)
struct CodeFacts {
    uint64_t key = 0;
    int stage = -1;          // NVN stage: 0 vertex, 1 fragment, 5 compute, 6 task, 7 mesh
    bool ok = false, header_only = false;
    const char* why = "";    // (not ok: why; the Code's own text)
};
/// A control section (kControlSize bytes) and its code area read and lowered. Always a Code: one that is no NVN2 stage, or
/// whose area is shorter than it says, or that does not lower, is not ok and says why
std::unique_ptr<Code, void (*)(Code*)> parse(const uint8_t* control, size_t control_size, const uint8_t* area, size_t area_size);
CodeFacts facts(const Code& c);

/// The stages of a program, by what they are (null: none). Graphics: vertex (and fragment); compute: compute; mesh: mesh
/// (and task, fragment, primitive: the header-only stage that lists its per-primitive outputs)
struct Stages {
    const Code *vertex = nullptr, *fragment = nullptr, *compute = nullptr, *task = nullptr, *mesh = nullptr,
               *primitive = nullptr;
};

/// A translated stage: its SPIR-V, what Eden says of it, the constants it reads as c1
struct TranslatedStage {
    int nvn_stage = 0;       // (the stage whose banks it reads: 0 vertex, 1 fragment, 5 compute, 6 task, 7 mesh)
    uint32_t vk_stage = 0;   // (VkShaderStageFlagBits)
    Shader::Info info;
    std::vector<uint32_t> spirv;
    std::vector<uint8_t> c1;
};

enum class Outcome : uint32_t { Translated = 0, LeftOut = 1, Failed = 2 };

/// A translation's result. Stages in descriptor order: graphics vertex, fragment; compute; mesh (task,) mesh, then with the
/// fallback its generated vertex stage, then fragment
struct Translated {
    Outcome outcome = Outcome::Failed;
    std::string why;   // (not translated: why; LeftOut: a network this card does not run as the console does)
    std::vector<TranslatedStage> stages;
    std::array<uint32_t, 3> workgroup{1, 1, 1};
    uint32_t shared_memory = 0;
    int texture_questions = 0;   // (how many texture questions its stages asked: the variant depends on them)
    // (the mesh fallback: what the compute dispatches and the generated vertex stage are sized by)
    bool fallback = false, fallback_task = false;
    uint32_t fallback_topology = 3;   // (VkPrimitiveTopology: 0 points, 1 lines, 3 triangles)
    uint32_t fallback_vertices_per_workgroup = 1, fallback_record_words = 1, fallback_payload_words = 0, fallback_task_threads = 1;
};

/// A program translated (init first). Never throws: a failure is the result's outcome, a refused allocation one of them
Translated translate(const LsrRequest& request, const Stages& stages, const LsrEnv& env);

} // namespace lsr

/// What translated programs are good for: this translator (LONGSHOT_SHADER_STAMP) and what lsr::init was told
uint64_t translator_stamp();
/// (the C++ renderer's) What the translator is told of this device: dev's answers and policy, the host's depth mode; all
/// but how it multiplies, which coopmat_caps gives: mma is zero here, so these caps are not the translator's alone
/// (mma_fault refuses them when native_mma is set)
LsrCaps device_caps();
/// (the C++ renderer's) How this device multiplies, as coopmat_init decided (vk_coopmat.cpp): the path taken and its
/// settings only, the device's facts, the orders the identity off the 16x8x16 path
LsrMma coopmat_caps();
/// (the C++ renderer's) Where global loads find guest memory, as coopmat_init decided (mma_layout.h graphics_table_loads:
/// 0, 1, or 2, RX_VK_GP_TABLE's check, which only this renderer binds the miss log for; lsr.h's caps_fault refuses 2)
uint8_t coopmat_table_loads();
/// (the C++ renderer's) The colour NaN guard, as coopmat_init decided (mma_layout.h frag_nan_guard: on unless
/// RX_VK_NAN_GUARD=0)
uint8_t coopmat_nan_guard();

} // namespace mkwvk
