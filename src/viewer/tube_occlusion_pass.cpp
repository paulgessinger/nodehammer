#include "tube_occlusion_pass.hpp"

#include "scene_instances.hpp"
#include "scene_render_target.hpp"

#if defined(SOKOL_METAL) || defined(SOKOL_WGPU)
#include "tube_occlusion.glsl.h"

#include <sokol_time.h>

#if defined(SOKOL_WGPU)
#include <webgpu/webgpu.h>
#endif

#include <cstring>
#include <print>

namespace nodehammer::viewer {

static_assert(sizeof(tube_Job_t) == sizeof(TubeJob));
static_assert(sizeof(tube_Box_t) == sizeof(TubeBlock));
static_assert(sizeof(tube_Instance_t) == sizeof(InstanceGpu));
static_assert(sizeof(tube_Args_t) == sizeof(sg_draw_indirect_indexed_args));

#if defined(SOKOL_WGPU)
// WebGPU can return valid-looking handles before an allocation or validation
// error is delivered. The callbacks run on the browser event loop and may
// outlive the scene, so they own only the result, never the renderer.
struct TubeOcclusionPass::Validation {
    unsigned pending{};
    bool failed{};

    static void resolved(WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView,
                         void *data, void *) {
        std::unique_ptr<std::shared_ptr<Validation>> owner{
            static_cast<std::shared_ptr<Validation> *>(data)};
        auto &result = **owner;
        result.failed |= status != WGPUPopErrorScopeStatus_Success || type != WGPUErrorType_NoError;
        --result.pending;
    }
};
#endif

bool TubeOcclusionPass::supported() {
    const auto features = sg_query_features();
    return features.compute && features.origin_top_left && features.draw_base_instance &&
           features.draw_indirect_index_buffer_offset &&
           sg_query_limits().max_storage_buffer_bindings_per_stage >= 7;
}

namespace {
sg_view storageView(sg_buffer buffer) {
    sg_view_desc desc{};
    desc.storage_buffer.buffer = buffer;
    return sg_make_view(desc);
}
} // namespace

bool TubeOcclusionPass::Storage::create(size_t size, const void *data, sg_buffer_usage usage) {
    sg_buffer_desc desc{};
    desc.usage = usage;
    desc.usage.storage_buffer = true;
    desc.size = size;
    if (data) {
        desc.data = {data, size};
    }
    buffer = sg_make_buffer(desc);
    if (sg_query_buffer_state(buffer) != SG_RESOURCESTATE_VALID) {
        return false;
    }
    view = storageView(buffer);
    return sg_query_view_state(view) == SG_RESOURCESTATE_VALID;
}

void TubeOcclusionPass::Storage::release() {
    if (view.id != SG_INVALID_ID) {
        sg_destroy_view(view);
    }
    if (buffer.id != SG_INVALID_ID) {
        sg_destroy_buffer(buffer);
    }
    *this = {};
}

bool TubeOcclusionPass::Compute::create(const sg_shader_desc *desc) {
    if (pipeline.id != SG_INVALID_ID) {
        return true;
    }
    shader = sg_make_shader(desc);
    if (sg_query_shader_state(shader) != SG_RESOURCESTATE_VALID) {
        return false;
    }
    sg_pipeline_desc pd{};
    pd.shader = shader;
    pd.compute = true;
    pipeline = sg_make_pipeline(pd);
    return sg_query_pipeline_state(pipeline) == SG_RESOURCESTATE_VALID;
}

void TubeOcclusionPass::Compute::release() {
    if (pipeline.id != SG_INVALID_ID) {
        sg_destroy_pipeline(pipeline);
    }
    if (shader.id != SG_INVALID_ID) {
        sg_destroy_shader(shader);
    }
    *this = {};
}

void TubeOcclusionPass::releaseSource() {
    if (source_.id != SG_INVALID_ID) {
        sg_destroy_view(source_);
        source_ = {};
    }
    for (auto *storage : {&bounds_, &instances_, &arguments_, &jobs_, &tiles_, &history_}) {
        storage->release();
    }
    tile_capacity_ = 0;
}

void TubeOcclusionPass::release() {
    releaseSource();
    reduce_.release();
    compact_.release();
#if defined(SOKOL_WGPU)
    validation_.reset();
#endif
    failed_ = false;
}

bool TubeOcclusionPass::fail() {
    release();
    failed_ = true;
    std::println(stderr, "viewer: GPU tube occlusion unavailable, using regular draws");
    return false;
}

bool TubeOcclusionPass::create(sg_buffer source, std::span<const TubeBlock> blocks,
                               uint32_t capacity) {
    source_ = storageView(source);
    // History keys address the shared source buffer. The compacted output only
    // needs room for the tubes, even if the detector contains many other nodes.
    const std::vector<uint32_t> initial(sg_query_buffer_size(source) / sizeof(InstanceGpu), 0);
    constexpr auto max_jobs = TubeOcclusionPlan::maxJobs;
    sg_buffer_usage vertex{}, indirect{}, transient{};
    vertex.vertex_buffer = true;
    indirect.indirect_buffer = true;
    transient.write_transient = true;
    return sg_query_view_state(source_) == SG_RESOURCESTATE_VALID &&
           reduce_.create(tube_reduce_shader_desc(sg_query_backend())) &&
           compact_.create(tube_compact_shader_desc(sg_query_backend())) &&
           bounds_.create(blocks.size_bytes(), blocks.data()) &&
           instances_.create(capacity * sizeof(InstanceGpu), nullptr, vertex) &&
           arguments_.create(max_jobs * sizeof(tube_Args_t), nullptr, indirect) &&
           jobs_.create(max_jobs * sizeof(TubeJob), nullptr, transient) &&
           history_.create(initial.size() * sizeof(uint32_t), initial.data());
}

bool TubeOcclusionPass::prepare(sg_buffer source, std::span<const TubeBlock> blocks,
                                uint32_t capacity, const SceneRenderTarget &target) {
    if (failed_) {
        return false;
    }
    size_ = {target.width, target.height};
    grid_ = (size_ + 15u) / 16u;
    const auto count = grid_.x * grid_.y;
#if defined(SOKOL_WGPU)
    if (validation_) {
        if (validation_->pending) {
            return false;
        }
        if (validation_->failed) {
            return fail();
        }
        validation_.reset();
    }
#endif
    if (source_.id != SG_INVALID_ID && count <= tile_capacity_) {
        return true;
    }
#if defined(SOKOL_WGPU)
    auto device = static_cast<WGPUDevice>(const_cast<void *>(sg_wgpu_device()));
    constexpr WGPUErrorFilter filters[] = {WGPUErrorFilter_Validation, WGPUErrorFilter_OutOfMemory};
    validation_ = std::make_shared<Validation>();
    for (auto filter : filters) {
        wgpuDevicePushErrorScope(device, filter);
        ++validation_->pending;
    }
#endif
    // Acquire all resources before starting either pass. Failure must leave the
    // complete direct-draw path available, with no half-drawn frame.
    bool ok = source_.id != SG_INVALID_ID || create(source, blocks, capacity);
    if (ok && count > tile_capacity_) {
        tiles_.release();
        tile_capacity_ = count;
        ok = tiles_.create(count * sizeof(tube_Tile_t));
    }
#if defined(SOKOL_WGPU)
    for (unsigned i = 0; i < std::size(filters); ++i) {
        WGPUPopErrorScopeCallbackInfo info{};
        info.mode = WGPUCallbackMode_AllowSpontaneous;
        info.callback = Validation::resolved;
        info.userdata1 = new std::shared_ptr<Validation>(validation_);
        wgpuDevicePopErrorScope(device, info);
    }
#endif
    if (!ok) {
        return fail();
    }
    // Use direct draws until both scopes have reported success.
#if defined(SOKOL_WGPU)
    return false;
#else
    return true;
#endif
}

void TubeOcclusionPass::predict(const TubeOcclusionPlan &plan, const glm::mat4 &vp,
                                double &wait_ms) {
    view_projection_ = vp;
    job_count_ = static_cast<int>(plan.jobs.size());
    sg_write_buffer_desc write{};
    write.src.data = {plan.jobs.data(), plan.jobs.size() * sizeof(TubeJob)};
    write.dst.buffer = jobs_.buffer;
    // On Metal this first write can acquire the command buffer and wait for
    // an in-flight frame, just like the ordinary scene pass's sg_begin_pass.
    const auto start = stm_now();
    sg_write_buffer_transient(write);
    wait_ms = stm_ms(stm_since(start));
    compact(false);
}

void TubeOcclusionPass::retest(const SceneRenderTarget &target) {
    sg_pass pass{};
    pass.compute = true;
    pass.label = "tube_depth_tiles";
    sg_begin_pass(pass);
    sg_apply_pipeline(reduce_.pipeline);
    sg_bindings bind{};
    bind.views[VIEW_tube_surface] = target.depth_texture_view;
    bind.samplers[SMP_tube_nearest_depth] = target.depth_sampler;
    bind.views[VIEW_tube_reduced] = tiles_.view;
    sg_apply_bindings(bind);
    sg_dispatch(static_cast<int>(grid_.x), static_cast<int>(grid_.y), 1);
    sg_end_pass();
    compact(true);
}

void TubeOcclusionPass::compact(bool retest) {
    sg_pass pass{};
    pass.compute = true;
    pass.label = retest ? "tube_retest" : "tube_predict";
    sg_begin_pass(pass);
    sg_apply_pipeline(compact_.pipeline);
    sg_bindings bind{};
    bind.views[VIEW_tube_jobs] = jobs_.view;
    bind.views[VIEW_tube_boxes] = bounds_.view;
    bind.views[VIEW_tube_input_instances] = source_;
    bind.views[VIEW_tube_depths] = tiles_.view;
    bind.views[VIEW_tube_output_instances] = instances_.view;
    bind.views[VIEW_tube_arguments] = arguments_.view;
    bind.views[VIEW_tube_history] = history_.view;
    sg_apply_bindings(bind);
    tube_occlusion_params_t params{};
    std::memcpy(params.vp, &view_projection_, sizeof(view_projection_));
    params.info[0] = static_cast<float>(size_.x);
    params.info[1] = static_cast<float>(size_.y);
    params.info[2] = static_cast<float>(grid_.x);
    params.info[3] = retest ? 1.f : 0.f;
    sg_apply_uniforms(UB_tube_occlusion_params, SG_RANGE(params));
    sg_dispatch(job_count_, 1, 1);
    sg_end_pass();
}

void TubeOcclusionPass::draw(sg_bindings &bindings, size_t job, uint32_t destination) const {
    bindings.vertex_buffers[1] = instances_.buffer;
    bindings.vertex_buffer_offsets[1] = static_cast<int>(destination * sizeof(InstanceGpu));
    sg_apply_bindings(bindings);
    sg_draw_indirect(arguments_.buffer, static_cast<int>(job * sizeof(tube_Args_t)));
}

} // namespace nodehammer::viewer
#else
namespace nodehammer::viewer {
bool TubeOcclusionPass::supported() { return false; }
void TubeOcclusionPass::releaseSource() {}
void TubeOcclusionPass::release() {}
bool TubeOcclusionPass::prepare(sg_buffer, std::span<const TubeBlock>, uint32_t,
                                const SceneRenderTarget &) {
    return false;
}
void TubeOcclusionPass::predict(const TubeOcclusionPlan &, const glm::mat4 &, double &) {}
void TubeOcclusionPass::retest(const SceneRenderTarget &) {}
void TubeOcclusionPass::draw(sg_bindings &, size_t, uint32_t) const {}
} // namespace nodehammer::viewer
#endif
