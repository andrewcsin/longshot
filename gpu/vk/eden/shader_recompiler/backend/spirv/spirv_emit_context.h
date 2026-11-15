// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <unordered_map>
#include <unordered_set>
#include <array>
#include <functional>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <sirit/sirit.h>
#include "common/container/unordered_set.h"

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/shader_info.h"

namespace Shader::Backend::SPIRV {

using Sirit::Id;

class VectorTypes {
public:
    void Define(Sirit::Module& sirit_ctx, Id base_type, std::string_view name);

    [[nodiscard]] Id operator[](size_t size) const noexcept {
        return defs[size - 1];
    }

private:
    std::array<Id, 4> defs{};
};

struct TextureDefinition {
    Id id;
    Id sampled_type;
    Id pointer_type;
    Id image_type;
    u32 count;
    bool is_multisample;
    bool is_integer;
};

struct TextureBufferDefinition {
    Id id;
    u32 count;
    Id image_type{};     // (longshot) its image: image_buffer_type, but U32 or S32 texels with a codec (RuntimeInfo::texel_codecs)
    Id pointer_type{};   // (a pointer to one)
    TexelCodec codec{};
};

struct ImageBufferDefinition {
    Id id;
    Id image_type;
    Id pointer_type;
    u32 count;
    bool is_integer;
    TexelCodec codec{};   // (longshot) RuntimeInfo::texel_codecs: a carrier codec's image is its carrier, R8, R16 or R32 UINT
};

struct ImageDefinition {
    Id id;
    Id image_type;
    Id pointer_type;
    u32 count;
    bool is_integer;
};

struct UniformDefinitions {
    Id U8{};
    Id S8{};
    Id U16{};
    Id S16{};
    Id U32{};
    Id F32{};
    Id U32x2{};
    Id U32x4{};

    constexpr static size_t NumElements(Id UniformDefinitions::*member_ptr) {
        if (member_ptr == &UniformDefinitions::U8) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::S8) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::U16) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::S16) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::U32) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::F32) {
            return 1;
        }
        if (member_ptr == &UniformDefinitions::U32x2) {
            return 2;
        }
        if (member_ptr == &UniformDefinitions::U32x4) {
            return 4;
        }
        ASSERT(false);
        return 1;
    }

    constexpr static bool IsFloat(Id UniformDefinitions::*member_ptr) {
        if (member_ptr == &UniformDefinitions::F32) {
            return true;
        }
        return false;
    }
};

struct StorageTypeDefinition {
    Id array{};
    Id element{};
};

struct StorageTypeDefinitions {
    StorageTypeDefinition U8{};
    StorageTypeDefinition S8{};
    StorageTypeDefinition U16{};
    StorageTypeDefinition S16{};
    StorageTypeDefinition U32{};
    StorageTypeDefinition U64{};
    StorageTypeDefinition F32{};
    StorageTypeDefinition U32x2{};
    StorageTypeDefinition U32x4{};
};

struct StorageDefinitions {
    Id U8{};
    Id S8{};
    Id U16{};
    Id S16{};
    Id U32{};
    Id F32{};
    Id U64{};
    Id U32x2{};
    Id U32x4{};
};

enum class InputGenericLoadOp {
    None,
    Bitcast,
    SToF,
    UToF,
};

struct InputGenericInfo {
    Id id;
    Id pointer_type;
    Id component_type;
    InputGenericLoadOp load_op;
};

struct GenericElementInfo {
    Id id{};
    u32 first_element{};
    u32 num_components{};
};

class EmitContext final : public Sirit::Module {
public:
    explicit EmitContext(const Profile& profile, const RuntimeInfo& runtime_info,
                         IR::Program& program, Bindings& binding);
    ~EmitContext();

    [[nodiscard]] Id Def(const IR::Value& value);

    [[nodiscard]] Id BitOffset8(const IR::Value& offset);
    [[nodiscard]] Id BitOffset16(const IR::Value& offset);

    Id Const(u32 value) {
        return Constant(U32[1], value);
    }

    Id Const(u32 element_1, u32 element_2) {
        return ConstantComposite(U32[2], Const(element_1), Const(element_2));
    }

    Id Const(u32 element_1, u32 element_2, u32 element_3) {
        return ConstantComposite(U32[3], Const(element_1), Const(element_2), Const(element_3));
    }

    Id Const(u32 element_1, u32 element_2, u32 element_3, u32 element_4) {
        return ConstantComposite(U32[4], Const(element_1), Const(element_2), Const(element_3),
                                 Const(element_4));
    }

    Id SConst(s32 value) {
        return Constant(S32[1], value);
    }

    Id SConst(s32 element_1, s32 element_2) {
        return ConstantComposite(S32[2], SConst(element_1), SConst(element_2));
    }

    Id SConst(s32 element_1, s32 element_2, s32 element_3) {
        return ConstantComposite(S32[3], SConst(element_1), SConst(element_2), SConst(element_3));
    }

    Id SConst(s32 element_1, s32 element_2, s32 element_3, s32 element_4) {
        return ConstantComposite(S32[4], SConst(element_1), SConst(element_2), SConst(element_3),
                                 SConst(element_4));
    }

    Id Const(f32 value) {
        return Constant(F32[1], value);
    }

    const Profile& profile;
    const RuntimeInfo& runtime_info;
    Stage stage{};

    Id void_id{};
    Id U1{};
    Id U8{};
    Id S8{};
    Id U16{};
    Id S16{};
    Id U64{};
    VectorTypes F32;
    VectorTypes U32;
    VectorTypes S32;
    VectorTypes F16;
    VectorTypes F64;

    Id true_value{};
    Id false_value{};
    Id u32_zero_value{};
    Id f32_zero_value{};

    UniformDefinitions uniform_types;
    StorageTypeDefinitions storage_types;

    Id private_u32{};

    Id shared_u8{};
    Id shared_u16{};
    Id shared_u32{};
    Id shared_u64{};
    Id shared_u32x2{};
    Id shared_u32x4{};

    Id input_f32{};
    Id input_u32{};
    Id input_s32{};

    Id output_f32{};
    Id output_u32{};

    Id image_buffer_type{};
    Id image_u32{};

    std::array<UniformDefinitions, Info::MAX_CBUFS> cbufs{};
    std::array<StorageDefinitions, Info::MAX_SSBOS> ssbos{};
    std::vector<TextureBufferDefinition> texture_buffers;
    std::vector<ImageBufferDefinition> image_buffers;
    std::vector<TextureDefinition> textures;
    std::vector<ImageDefinition> images;

    Id workgroup_id{};
    Id num_workgroups{};
    Id local_invocation_id{};
    Id invocation_id{};
    Id patch_vertices_in{};
    Id sample_id{};
    Id is_helper_invocation{};
    Id subgroup_local_invocation_id{};
    Id software_matrix_function{};   // (longshot: emit_spirv_warp.cpp)
    Id wmma16_function{};   // (longshot: emit_spirv_warp.cpp DefineWmma16MatrixFunction)
    Id subgroup_mask_eq{};
    Id subgroup_mask_lt{};
    Id subgroup_mask_le{};
    Id subgroup_mask_gt{};
    Id subgroup_mask_ge{};
    Id instance_id{};
    Id instance_index{};
    Id base_instance{};
    Id vertex_id{};
    Id vertex_index{};
    Id draw_index{};
    Id base_vertex{};
    Id front_face{};
    Id point_coord{};
    Id tess_coord{};
    Id clip_distances{};
    Id layer{};
    Id viewport_index{};
    Id viewport_mask{};
    Id primitive_id{};

    Id fswzadd_lut_a{};
    Id fswzadd_lut_b{};

    Id indexed_load_func{};
    Id indexed_store_func{};

    Id rescaling_uniform_constant{};
    Id rescaling_push_constants{};
    Id rescaling_textures_type{};
    Id rescaling_images_type{};
    u32 rescaling_textures_member_index{};
    u32 rescaling_images_member_index{};
    u32 rescaling_downfactor_member_index{};
    u32 guest_pages_member_index{};   // (longshot: GUEST_PAGES_PUSH_OFFSET's member, compute only)
    bool wants_guest_pages{};
    Id probe_log{};   // (EvilOOT, RX_VK_BLOCK_PROBE: the miss log's U32 storage buffer, per-block entry counters at word 128+)
    u32 mesh_first_member_index{};    // (longshot: MESH_FIRST_PUSH_OFFSET's member, task programs)
    bool wants_mesh_first{};
    Id mesh_first_block_pointer{};    // (a PhysicalStorageBuffer pointer to a block of one u32, and to its member)
    Id mesh_first_member_pointer{};
    u32 texture_rescaling_index{};
    u32 image_rescaling_index{};

    Id render_area_push_constant{};
    u32 render_are_member_index{};

    Id local_memory{};

    bool uses_explicit_workgroup_layout{};
    Id shared_memory_u8{};
    Id shared_memory_u16{};
    Id shared_memory_u32{};
    Id shared_memory_u64{};
    Id shared_memory_u32x2{};
    Id shared_memory_u32x4{};

    Id shared_memory_u32_type{};

    Id shared_store_u8_func{};
    Id shared_store_u16_func{};
    Id increment_cas_shared{};
    Id increment_cas_ssbo{};
    Id decrement_cas_shared{};
    Id decrement_cas_ssbo{};
    Id f32_add_cas{};
    bool native_f32_add{};   // (longshot) the float adds are OpAtomicFAddEXT, not f32_add_cas (DefineStorageBuffers)
    Id f16x2_add_cas{};
    Id f16x2_min_cas{};
    Id f16x2_max_cas{};
    Id f32x2_add_cas{};
    Id f32x2_min_cas{};
    Id f32x2_max_cas{};
    // (longshot, MslArrayPtr) each CasLoop function's operation (its CasFunction), by the loop function's id: CasLoopHere calls it
    std::unordered_map<u32, Id> cas_operations;

    Id write_storage_cas_loop_func{};

    // (longshot) storage buffer tables (Info::global_tables): one array variable a type, which only the global
    // memory fallbacks use; and those fallbacks for the 32-bit atomics (IAdd SMin UMin SMax UMax And Or Xor Exchange)
    struct GlobalTableVars {
        u32 cbuf_index{};
        u32 cbuf_offset{};
        u32 count{};
        StorageDefinitions vars{};
        u32 pieces{};   // (longshot: RuntimeInfo::segmented, each entry's pieces at k * pieces + j; 0: bound whole)
    };
    std::vector<GlobalTableVars> ssbo_tables;
    std::array<Id, 9> atomic_global_func_u32{};
    Id atomic_global_cas_func_u32{};   // (longshot) (address, comparator, value) -> the old value

    Id load_global_func_u32{};
    Id load_global_func_u32x2{};
    Id load_global_func_u32x4{};
    Id write_global_func_u32{};
    Id write_global_func_u32x2{};
    Id write_global_func_u32x4{};
    Id write_global_cas_loop_func{};
    Id atomic_global_add_f32_func{};   // (longshot) (address, value) -> the old value

    bool need_input_position_indirect{};
    Id input_position{};
    std::array<InputGenericInfo, 32> input_generics{};
    /// Screen-linear fragment inputs read through perspective interpolation, times FragCoord.w.
    std::array<bool, 32> noperspective_as_smooth_inputs{};

    Id output_point_size{};
    Id output_position{};
    std::array<std::array<GenericElementInfo, 4>, 32> output_generics{};

    Id output_tess_level_outer{};
    Id output_tess_level_inner{};
    std::array<Id, 30> patches{};

    std::array<Id, 8> frag_color{};
    Id sample_mask{};
    Id frag_depth{};

    std::vector<Id> interfaces;
    std::vector<std::pair<u32, spv::Op>> opcode_rewrites;

    // Task and mesh programs. Their stage buffer: the task's output region is the task payload
    // (the mesh stage's input region); the mesh output regions live in workgroup memory until
    // the epilogue copies them to the outputs. The two mesh instructions Sirit lacks are emitted
    // as OpStore markers with these operands and replaced after assembly (PatchMeshInstructions).
    struct MeshLineTarget {
        Id variable;    ///< arrayed output
        u32 element;    ///< vector element, or ~0 for a scalar output
        bool is_float;  ///< bitcast the stage buffer word to F32
    };
    Id mesh_payload{};
    Id mesh_payload_u32{};  ///< pointer type to one payload word
    Id mesh_attributes{};
    Id mesh_map{};
    Id mesh_primitive_count{};
    /// (longshot) a fallback mesh workgroup's slot (task workgroup * threads + its index), read from the task's map in the
    /// entry block (EmitMeshPrologue); invalid without a task program, where the slot is the workgroup id
    Id mesh_fallback_slot{};
    Id mesh_fallback_epilogue_word{};   ///< (longshot) the fallback epilogue's loop index, a function variable of the entry block
    Id mesh_fallback_epilogue_line{};   ///< (longshot) the Soa records' line, WriteFallbackLines' inner loop index, as above
    /// (longshot, mma_layout.h mesh_fallback_global_attributes) the attribute region in a pool slot, not in workgroup memory: the
    /// slot's bytes, the function that takes a ticket for it (thread 0, into the workgroup word), and in the entry block the
    /// ticket and the region's device address (EmitMeshPrologue)
    bool mesh_attributes_global{};
    u32 mesh_attribute_slot_bytes{};
    Id mesh_attribute_ticket_shared{};
    Id mesh_attribute_claim{};
    Id mesh_attribute_ticket{};
    Id mesh_attribute_base{};
    Id mesh_shared_u32{};   ///< pointer type to one workgroup word
    /// (longshot, mma_layout.h mesh_fallback_shared_warp) the warp in workgroup memory: the words (a region's entered and
    /// reached lanes, a ballot's lanes and arrivals, a shuffle's values and arrivals), the function that waits for lanes'
    /// bits in a word, this invocation's lane and bit (entry block), the lanes that run the block being emitted and those of
    /// the ifs around it, and the ifs (by their body) with a ballot, vote or shuffle inside (PlanSharedWarp)
    bool warp_shared{};
    bool warp_shared_check{};
    Id warp_words{};
    Id warp_word_pointer{};
    Id warp_wait{};
    Id warp_lane{};
    Id warp_bit{};
    Id warp_region{};
    std::vector<Id> warp_regions;
    std::vector<bool> warp_region_opened;   ///< each open if: whether it opened a region
    u32 warp_word_count{};
    u32 warp_word_next{};
    std::unordered_set<const IR::Block*> warp_region_ifs;
    Id mesh_primitive_indices{};
    MeshInfo mesh_info{};
    u32 mesh_threads{};
    u32 mesh_attribute_words{};
    u32 mesh_map_bytes{};
    u32 mesh_primitive_base{}; ///< first word of the per-primitive groups
    std::vector<MeshLineTarget> mesh_vertex_targets;
    // (longshot) a vertex generic output and the components no vertex line writes: they get (0,0,0,1) as in the vertex stage
    struct MeshDefault {
        Id variable;
        u32 missing;
    };
    std::vector<MeshDefault> mesh_vertex_defaults;
    std::vector<MeshLineTarget> mesh_primitive_targets;
    std::array<Id, 2> mesh_outputs_marker{};
    bool mesh_zero_outputs_marker{};   ///< (longshot) OpStore(zero, zero): OpSetMeshOutputsEXT 0 0 where a branch has no target
    std::array<Id, 4> mesh_tasks_marker{};

    // (longshot) a GPU without VK_EXT_mesh_shader: Task and Mesh are compute shaders. Their stage buffer outputs go to
    // the payload, map and record buffers, pushed as device addresses; a generated vertex stage reads the records.
    bool mesh_fallback{};
    bool wants_mesh_fallback{};
    Id mesh_fallback_word_ptr{};   ///< PhysicalStorageBuffer pointer to a block of one u32
    u32 mesh_fallback_payload_member_index{};
    u32 mesh_fallback_records_member_index{};
    u32 mesh_fallback_indirect_input_member_index{};
    /// A pointer to the u32 at a PhysicalStorageBuffer device address
    Id MeshFallbackWord(Id address);
    /// (longshot, mma_layout.h mesh_fallback_shared_warp) a pointer to one of the shared warp's counters past the records
    Id MeshFallbackWarpCounter(u32 counter);

    Id load_const_func_u8{};
    Id load_const_func_u16{};
    Id load_const_func_u32{};
    Id load_const_func_f32{};
    Id load_const_func_u32x2{};
    Id load_const_func_u32x4{};

    // Sirit::Id doesn't play nice with *::set<>
    ::Common::unordered_set<u32> non_uniform_ids;

    bool uses_nonuniform_sampled_image{};
    bool uses_nonuniform_storage_image{};
    bool uses_nonuniform_uniform_texel_buffer{};
    bool uses_nonuniform_storage_texel_buffer{};

    // (longshot, AMD RDNA 3/3.5/4) Fused WMMA 16x16x16 N-pair, zero-C, quad-A, and K-chain state.
    struct Wmma16Step {
        enum class Kind : u8 { Skip, Single, Pair, PairZeroC, QuadZeroC, PairK2ZeroC };
        Kind kind{Kind::Single};
        IR::Inst* m0{};
        IR::Inst* m1{};
        IR::Inst* m2{};
        IR::Inst* m3{};
        std::vector<IR::Inst*> deferred_extracts;
    };
    struct Wmma16FusedState {
        bool active{};
        Id pair_fn{};
        Id pair_zero_c_fn{};
        Id quad_zero_c_fn{};
        Id quad_ret_type{};
        Id pair_k2_zero_c_fn{};
        std::unordered_map<const IR::Inst*, Wmma16Step> steps;
        std::unordered_set<const IR::Inst*> skip_insts;
    };
    Wmma16FusedState wmma16_fused{};

    // (longshot) RuntimeInfo::segmented: the descriptors bound as pieces, by storage buffer, table, texture buffer and image
    // buffer descriptor index: how many, 0 for one bound whole. Empty when no descriptor of the kind is (the common path)
    std::vector<u32> seg_storage_pieces;
    std::vector<u32> seg_table_pieces;
    std::vector<u32> seg_texture_buffer_pieces;
    std::vector<u32> seg_image_buffer_pieces;

    [[nodiscard]] bool IsSegmentedStorage(const IR::Value& binding) const;
    [[nodiscard]] bool IsSegmentedTextureBuffer(u32 index) const;
    [[nodiscard]] bool IsSegmentedImageBuffer(u32 index) const;
    [[nodiscard]] u32 SegmentedStoragePieces(size_t index) const {
        return index < seg_storage_pieces.size() ? seg_storage_pieces[index] : 0;
    }

    /// (longshot) The piece a segmented helper found: a pointer to it (a storage buffer's: to its block; a texel or image
    /// buffer's: to its image), that image loaded (Id{} for a storage buffer), and the element or texel in it
    struct SegPiece {
        Id pointer;
        Id image;
        Id index;
    };
    /// What a segmented helper does in the piece it found: the access, and its result (Id{} when the helper returns none).
    /// params: the helper's parameters after the index. Called after main, so it takes nothing of the caller's block
    using SegAccess = std::function<Id(EmitContext& ctx, const SegPiece& piece, std::span<const Id> params)>;
    struct SegArg {
        Id type;
        Id value;
    };
    /// (longshot) A call to the DontInline helper that runs access in the piece of storage buffer binding (its member view)
    /// that holds element index, the elements counted from the descriptor's start. One helper per descriptor, view, op and
    /// result type, made after main (DefineSegmentedHelpers): it tests the pieces in order by their OpArrayLength, with
    /// constant indices, so no descriptor array is indexed dynamically, and the caller's block is not split (a loop header
    /// stays with its merge). (MslArrayPtr) cas_loop: access writes a compare-exchange loop out in the piece (CasLoopHere,
    /// CasStoreHere): the helper makes the loop's two variables first
    Id SegmentedStorageCall(u32 binding, const StorageTypeDefinition& type_def, Id StorageDefinitions::*member,
                            std::string_view op, Id result_type, Id index, std::initializer_list<SegArg> args,
                            SegAccess access, bool cas_loop = false);
    /// (longshot, MslArrayPtr) The compare-exchange loop of CasLoop function `function` (increment_cas_ssbo .. f32x2_max_cas) on
    /// word index of the storage buffer block at block_pointer, op_b its operand, written out here (in a segmented helper made
    /// with cas_loop), attempt for attempt as the function runs it. A piece of a descriptor bound as pieces is an element of a
    /// storage buffer array, and SPIRV-Cross's MSL passes such an element to a function as the address of the pointer the array
    /// holds, which Metal refuses (reports/2026-11-14-msl-arrayptr.md): no pointer into one is passed to a function
    Id CasLoopHere(Id function, Id value_type, Id op_b, Id block_pointer, Id index);
    /// The same for write_storage_cas_loop_func's loop: value's bit_count bits inserted at bit_offset of the word
    void CasStoreHere(Id block_pointer, Id index, Id value, Id bit_offset, Id bit_count);
    /// The same for texel coord of texture buffer index, the pieces tested by their OpImageQuerySize
    Id SegmentedTextureBufferCall(u32 index, std::string_view op, Id result_type, Id coord,
                                  std::initializer_list<SegArg> args, SegAccess access);
    /// The same for texel coord of image buffer index
    Id SegmentedImageBufferCall(u32 index, std::string_view op, Id result_type, Id coord,
                                std::initializer_list<SegArg> args, SegAccess access);
    /// A segmented texture buffer's size in texels (a carrier codec's: in its elements): its pieces' OpImageQuerySize summed.
    /// *first: piece 0's image
    Id SegmentedTextureBufferSize(u32 index, Id* first = nullptr);
    /// The same for a segmented image buffer
    Id SegmentedImageBufferSize(u32 index);
    /// EmitSPIRV, after main: the helpers the calls above asked for. Nothing when none was
    void DefineSegmentedHelpers();
    /// EmitSPIRV, in the assembled module: each call to a helper made to name it (the calls were emitted before the helper
    /// existed, naming an id nothing defines). Nothing when there is no helper
    void PatchSegmentedCalls(std::vector<u32>& code) const;
    /// An atomic's name in a helper's key: OpAtomicIAdd .. OpAtomicExchange
    static std::string_view AtomicOpName(Id (Sirit::Module::*atomic_func)(Id, Id, Id, Id, Id));

    // (longshot) RuntimeInfo::texel_codecs (texel_codec.h): by texture buffer and image buffer descriptor index, the codec; Native
    // for one without. Empty when no descriptor of the kind has one (the common path). The functions, made in the constructor with
    // the descriptors (DefineTexelCodecFunctions), each only when a codec needs it: decode (the carrier's elements, k of them, ->
    // the texel's components as U32x4 bits), encode (U32x4 bits -> the k elements, U32 or U32x3) and, by image buffer, the write
    // (texel, U32x4 bits): its bounds, then the encoded elements written. The fetches and reads are made where they are used
    std::vector<TexelCodec> texel_texbuf_codecs;
    std::vector<TexelCodec> texel_imgbuf_codecs;
    std::array<Id, static_cast<size_t>(TexelCodec::Count)> texel_decode{};
    std::array<Id, static_cast<size_t>(TexelCodec::Count)> texel_encode{};
    std::vector<Id> texel_write;   // (by image buffer descriptor: Id{} without a carrier codec or never written)
    Id texel_quantize{};           // ((float bits, max) -> the nearest of 0 .. max to the float clamped to [0, 1], max < 256)

private:
    void DefineCommonTypes(const Info& info);
    void DefineCommonConstants();
    void DefineInterfaces(const IR::Program& program);
    void DefineLocalMemory(const IR::Program& program);
    void DefineSharedMemory(const IR::Program& program);
    void DefineSharedMemoryFunctions(const IR::Program& program);
    void DefineConstantBuffers(const Info& info, u32& binding);
    void DefineConstantBufferIndirectFunctions(const Info& info);
    void DefineStorageBuffers(const Info& info, u32& binding);
    void DefineTextureBuffers(const Info& info, u32& binding);
    void DefineImageBuffers(const Info& info, u32& binding);
    void DefineTextures(const Info& info, u32& binding, u32& scaling_index);
    void DefineImages(const Info& info, u32& binding, u32& scaling_index);
    void DefineAttributeMemAccess(const Info& info);
    void DefineWriteStorageCasLoopFunction(const Info& info);
    void DefineGlobalMemoryFunctions(const Info& info);
    void DefineRescalingInput(const Info& info);
    void DefineRescalingInputPushConstant();
    void DefineRescalingInputUniformConstant();
    void DefineRenderArea(const Info& info);

    void DefineInputs(const IR::Program& program);
    void DefineOutputs(const IR::Program& program);
    void DefineMesh(const IR::Program& program);
    void PlanSharedWarp(const IR::Program& program);
    void DefineSharedWarp();
    void DefineSegmentedDescriptors(const Info& info);
    void DefineTexelCodecs(const Info& info);
    void DefineTexelCodecFunctions(const Info& info);
    Id DefineTexelDecode(TexelCodec codec);
    Id DefineTexelEncode(TexelCodec codec);
    Id DefineTexelQuantize();
    Id DefineTexelWrite(u32 index);

    struct SegHelper {
        Id var;             // (the descriptor's array variable)
        Id piece_pointer;   // (a pointer type to one piece)
        Id image_type;      // (a texel or image buffer's image; Id{}: a storage buffer, its pieces measured by OpArrayLength)
        u32 pieces{};
        Id result_type;
        SegAccess access;
        std::string name;
        std::vector<Id> param_types;
        Id placeholder;     // (what main's calls name until PatchSegmentedCalls)
        Id function;
        bool cas_loop{};    // (MslArrayPtr: the access writes a compare-exchange loop out: its variables, cas_vars, made first)
    };
    std::vector<SegHelper> seg_helpers;
    std::unordered_map<std::string, size_t> seg_helper_keys;
    std::array<Id, 2> cas_vars{};   // (MslArrayPtr: the helper being made's loop variables, expected word and attempts; else Id{})
    /// The loop CasLoopHere and CasStoreHere write out: desired(expected word) -> the word to store; returns the last exchange's
    Id CasWordHere(Id block_pointer, Id index, const std::function<Id(Id expected)>& desired);
    Id SegmentedCall(std::string key, SegHelper helper, Id index, std::initializer_list<SegArg> args);
};

} // namespace Shader::Backend::SPIRV
