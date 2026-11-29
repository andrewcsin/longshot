// SPDX-License-Identifier: GPL-3.0-or-later
// Included in vk_draw.cpp. Bind the resident terrain atlas and populate the native
// blade list immediately before the mesh pool pass reads it.

struct TurfPopulationPipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

struct TurfPopulationControls {
    float actor[2], pitch, reach, fade_start_fraction;
    float patch_radius_min, patch_radius_step, inverse_reference_radius;
    uint32_t tiles, terrain_base, quota, budget, list_base, dispatch_base, mode;
    float fade_power = 1.0f;
};
static_assert(sizeof(TurfPopulationControls) == 64);

struct TurfPopulation {
    BufferRef demand;
    VkDescriptorBufferInfo pool_headers[2]{};
    uint32_t pool_bases[2]{};
    uint32_t auto_fade_key = 0;
    uint32_t fade_power = 1;
    uint32_t mesh_trigger_groups = 0;
};

const TurfPopulationPipeline& turf_population_pipeline() {
    static const TurfPopulationPipeline made = [] {
        TurfPopulationPipeline result;
        if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return result;
        VkDescriptorSetLayoutBinding bindings[4]{};
        for (uint32_t i = 0; i < std::size(bindings); ++i)
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        si.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
        si.bindingCount = std::size(bindings);
        si.pBindings = bindings;
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(dev.device, &si, nullptr, &set) != VK_SUCCESS) return result;
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TurfPopulationControls)};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &set;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &push;
        const VkResult layout_result = vkCreatePipelineLayout(dev.device, &li, nullptr, &result.layout);
        vkDestroyDescriptorSetLayout(dev.device, set, nullptr);
        if (layout_result != VK_SUCCESS) return TurfPopulationPipeline{};

        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        const auto spv = BUILTIN_SPV(TURF_POPULATION_COMP_SPV);
        mi.codeSize = spv.size;
        mi.pCode = spv.code;
        VkShaderModule module = VK_NULL_HANDLE;
        {
            IntelDriverGate gate;
            guarded_shader_module(&mi, &module);
        }
        if (module) {
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                        module, "main", nullptr};
            ci.layout = result.layout;
            texture_compute_pipeline(ci, result.pipeline);
            vkDestroyShaderModule(dev.device, module, nullptr);
        }
        if (!result.pipeline) {
            vkDestroyPipelineLayout(dev.device, result.layout, nullptr);
            result.layout = VK_NULL_HANDLE;
        }
        logf("vk: actor turf population pipeline %s", result.pipeline ? "ready" : "unavailable");
        return result;
    }();
    return made;
}

uint64_t turf_list_address(const NvnState& s, const Stage& st, uint32_t offset) {
    return stage_cbuf_word(s, st, 0, offset) | (uint64_t)stage_cbuf_word(s, st, 0, offset + 4) << 32;
}

// The native pool programs read their atlas pointer through c0+0x40.
VkDescriptorBufferInfo turf_terrain(const NvnState& s, const Stage& stage, TurfPopulationControls& controls) {
    constexpr VkDescriptorBufferInfo empty{VK_NULL_HANDLE, 0, 16};
    const uint64_t table = turf_list_address(s, stage, 0x40);
    uint64_t addr = 0;
    if (!table || !memory_read_as_submitted(table, &addr, sizeof addr) || (addr & 3)) return empty;
    const uint64_t end = gpu_pool_end(addr);
    uint32_t header[2]{};
    if (end <= addr || end - addr < sizeof header || !memory_read_as_submitted(addr, header, sizeof header)) return empty;
    const uint32_t tiles = header[1];
    if (header[0] != 4 || !tiles || tiles > dev.props.limits.maxComputeWorkGroupCount[0]) return empty;

    // Eight header words, one packed origin per tile, then the cumulative offsets
    // of the three-word patch records. The last offset is the atlas's record count.
    const uint64_t tables = (9 + 2ull * tiles) * sizeof(uint32_t);
    uint32_t records = 0;
    if (tables > end - addr ||
        !memory_read_as_submitted(addr + tables - sizeof records, &records, sizeof records) ||
        records > 256ull * tiles || records > UINT32_MAX / sim_turf_population::max_blades_per_patch) return empty;
    const uint64_t bytes = tables + 12ull * records;
    if (bytes > end - addr) return empty;
    const uint64_t align = storage_binding_align();
    const uint64_t prefix = addr & (align - 1);
    if (prefix + bytes > dev.props.limits.maxStorageBufferRange) return empty;
    const BufferRef terrain = gpu_buffer_bind(addr - prefix, prefix + bytes, false);
    if (!terrain || terrain.offset % dev.props.limits.minStorageBufferOffsetAlignment) return empty;
    controls.tiles = tiles;
    controls.terrain_base = static_cast<uint32_t>(prefix / sizeof(uint32_t));
    return {terrain.buffer, terrain.offset, prefix + bytes};
}

void turf_push_buffers(VkCommandBuffer cmd, const TurfPopulationPipeline& pipeline,
                       const VkDescriptorBufferInfo (&buffers)[4]) {
    VkWriteDescriptorSet writes[4]{};
    for (uint32_t i = 0; i < std::size(buffers); ++i) {
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &buffers[i];
    }
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout, 0, std::size(writes), writes);
    descriptors_disturbed();
}

void turf_clip_mesh(VkCommandBuffer cmd, const TurfPopulation& population) {
    const auto& pipeline = turf_population_pipeline();
    const VkDescriptorBufferInfo zero{zero_buffer, 0, 16};
    TurfPopulationControls controls{};
    controls.mode = 3;
    controls.budget = sim_turf_group_limit(true);
    full_barrier(cmd, "barrier (before turf mesh limit)");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline);
    for (size_t i = 0; i < std::size(population.pool_headers); ++i) {
        const VkDescriptorBufferInfo buffers[]{zero, zero, zero, population.pool_headers[i]};
        turf_push_buffers(cmd, pipeline, buffers);
        controls.dispatch_base = population.pool_bases[i];
        vkCmdPushConstants(cmd, pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof controls, &controls);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    full_barrier(cmd, "barrier (after turf mesh limit)");
}

bool turf_populate(VkCommandBuffer cmd, const NvnState& s, const Stage& stage, uint64_t indirect,
                   const TurfActorSnapshot& turf_actor, uint32_t& budget, TurfPopulation& population) {
    const auto& descriptors = stage.info.storage_buffers_descriptors;
    const auto input = std::find_if(descriptors.begin(), descriptors.end(), [](const auto& d) {
        return Shader::IsSimTurfStorage(d) && !(d.cbuf_offset & Shader::kSimTurfStoragePool);
    });
    if (input == descriptors.end()) return false;
    const uint64_t addr = turf_list_address(s, stage, Shader::SimTurfStorageOrig(*input));
    if (addr != indirect) return false;
    const auto& pipeline = turf_population_pipeline();
    if (!pipeline.pipeline) return false;
    const uint64_t align = storage_binding_align();
    const uint64_t prefix = indirect & (align - 1);
    const BufferRef header = gpu_buffer_bind(indirect - prefix, prefix + Shader::Optimization::kSimTurfListHeader, true);
    if (!header || header.offset % dev.props.limits.minStorageBufferOffsetAlignment) return false;
    const auto& actor = turf_actor.position;
    const bool actor_valid = turf_actor.valid;
    SimTurfPrivate list{false, Shader::Optimization::kSimTurfBladeCap};
    {
        std::lock_guard lock(sim_turf_mu);
        const auto found = std::find_if(sim_turf_private[0].begin(), sim_turf_private[0].end(), [indirect](const auto& g) {
            return g.addr == indirect && g.rings;
        });
        if (found == sim_turf_private[0].end()) return false;
        list = *found;
    }
    const float pitch = std::bit_cast<float>(stage_cbuf_word(s, stage, 3, 152)) / 32.0f;
    using namespace sim_turf_population;
    const auto& bound = sim_turf_bound();
    uint32_t pool_capacities[2]{};
    for (uint32_t i = 0; i < std::size(population.pool_headers); ++i) {
        const uint32_t orig = 0x60 + 16 * i;
        const auto pool_binding = std::find_if(bound.begin(), bound.end(), [orig](const auto& b) { return b.pool && b.orig == orig; });
        if (pool_binding == bound.end()) return false;
        pool_capacities[i] = pool_binding->capacity;
        const uint64_t pool = pool_binding->addr;
        const uint64_t offset = pool & (align - 1);
        const BufferRef args = pool && !(pool & 3) ? gpu_buffer_bind(pool - offset, offset + 16, true) : BufferRef{};
        if (!args || args.offset % dev.props.limits.minStorageBufferOffsetAlignment) return false;
        population.pool_headers[i] = {args.buffer, args.offset, offset + 16};
        population.pool_bases[i] = static_cast<uint32_t>(offset / 4);
    }
    const Limits limits{std::min(list.policy.capacity(), sim_turf_max_records(false, align)),
                        pool_capacities[0], pool_capacities[1]};
    budget = limits.capacity();
    const auto [quota_value, reach_value] = settings.load(std::memory_order_relaxed);
    const float radius = static_cast<float>(reach_value);
    population.auto_fade_key = static_cast<uint32_t>(quota_value * max_reach + reach_value);
    {
        std::lock_guard lock(sim_turf_workload_mu);
        population.fade_power = sim_turf_auto_fade.begin(population.auto_fade_key, texture_frame_no() + 1);
        population.mesh_trigger_groups = sim_turf_auto_fade.trigger_groups;
    }
    const bool valid_pitch = std::isfinite(pitch) && pitch >= 0.01f;
    const float min_patch_radius = std::bit_cast<float>(stage_cbuf_word(s, stage, 3, 312));
    const float max_patch_radius = std::bit_cast<float>(stage_cbuf_word(s, stage, 3, 316));
    const bool valid_footprint = std::isfinite(min_patch_radius) && std::isfinite(max_patch_radius) &&
                                 min_patch_radius >= 0.0f && max_patch_radius > 0.0f && min_patch_radius <= max_patch_radius;
    // Normalize against the middle of this atlas's authored radius range.
    const float reference = valid_footprint ? 2.0f / (min_patch_radius + max_patch_radius) : 1.0f;
    TurfPopulationControls controls{{actor[0], actor[2]}, valid_pitch ? pitch : 1.0f, radius, fade_start_fraction,
                                    valid_footprint ? min_patch_radius : 1.0f,
                                    valid_footprint ? (max_patch_radius - min_patch_radius) / 255.0f : 0.0f, reference, 0, 0,
                                    actor_valid ? static_cast<uint32_t>(quota_value) : 0u,
                                    budget, static_cast<uint32_t>(prefix / 4 + 4),
                                    static_cast<uint32_t>(prefix / 4), 0};
    controls.fade_power = static_cast<float>(population.fade_power);
    const VkDescriptorBufferInfo terrain = actor_valid && valid_pitch ? turf_terrain(s, stage, controls)
                                                                     : VkDescriptorBufferInfo{};
    if (actor_valid && !terrain.buffer) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true)) logf("vk: actor turf could not bind the resident terrain atlas");
    }
    const VkDescriptorBufferInfo zero{zero_buffer, 0, 16};
    const VkDescriptorBufferInfo buffers[] = {
        terrain.buffer ? terrain : VkDescriptorBufferInfo{zero_buffer, 0, 16},
        {list.buf, list.rings, ring_bytes},
        {list.buf, 0, list.size},
        {header.buffer, header.offset, prefix + Shader::Optimization::kSimTurfListHeader},
    };
    vkCmdUpdateBuffer(cmd, list.buf, 0, sizeof actor, actor);
    vkCmdFillBuffer(cmd, list.buf, list.rings, ring_bytes, 0);
    full_barrier(cmd, "barrier (prepare turf population)");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline);
    turf_push_buffers(cmd, pipeline, buffers);
    for (uint32_t mode = 0; mode != 3; ++mode) {
        if (mode != 1 && (!controls.tiles || !controls.quota)) continue;
        controls.mode = mode;
        vkCmdPushConstants(cmd, pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof controls, &controls);
        vkCmdDispatch(cmd, mode == 1 ? 1 : controls.tiles, 1, 1);
        full_barrier(cmd, "barrier (turf population)");
    }
    population.demand = {list.buf, list.rings + ring_bytes - sizeof(uint32_t), sizeof(uint32_t)};
    static std::atomic<bool> reported{false};
    if (controls.tiles && !reported.exchange(true))
        logf("vk: actor turf population: %u resident tiles, %.3f-unit patch pitch, %u blade records available",
             controls.tiles, pitch, budget);
    return true;
}
