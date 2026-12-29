#include "event_renderer.hpp"

#include <tessellation/primitive_tessellator.hpp>
#include <viewer/backend_caps.hpp>
#include <viewer/event_inspector.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/event_wedge.hpp>
#include <viewer/event_xray.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "event.glsl.h"

namespace nodehammer::viewer {
namespace {

using ir::render::Vertex;

// Three exactly representable float attributes cover a size_t on both wasm32
// and native. Do the same split for the selection uniform, so sparse rows
// above 2^24 remain distinct even when a batch skips most of its source rows.
glm::vec3 rowKey(std::uint64_t row) {
    return {static_cast<float>(row & 0xffffffu), static_cast<float>((row >> 24) & 0xffffffu),
            static_cast<float>(row >> 48)};
}

template <class T> sg_buffer makeBuffer(const std::vector<T> &values, const char *label) {
    sg_buffer_desc desc{};
    desc.usage.index_buffer = std::is_same_v<T, std::uint32_t>;
    desc.usage.vertex_buffer = !desc.usage.index_buffer;
    desc.usage.immutable = true;
    desc.size = values.size() * sizeof(T);
    desc.data = {values.data(), desc.size};
    desc.label = label;
    const auto buffer = sg_make_buffer(&desc);
    if (sg_query_buffer_state(buffer) != SG_RESOURCESTATE_VALID) {
        if (buffer.id != SG_INVALID_ID) {
            sg_destroy_buffer(buffer);
        }
        throw std::runtime_error(std::string("GPU allocation failed for ") + label);
    }
    return buffer;
}

void destroy(sg_buffer &buffer) {
    if (buffer.id != SG_INVALID_ID) {
        sg_destroy_buffer(buffer);
        buffer = {};
    }
}

} // namespace

void EventRenderer::ensureMeshes() {
    if (vertices_.id != SG_INVALID_ID) {
        return;
    }

    // One vertex and index buffer across all unit meshes. A layer only
    // needs to bind its slice of the instance buffer, even for AllCalo.
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    const tessellation::PrimitiveTessellator tessellator;
    const auto append = [&](EventShape shape, const ir::semantic::ShapeVariant &solid,
                            int segments) {
        const auto mesh = tessellator.tessellate(solid, {.maxSegmentsCircle = segments});
        meshes_.at(static_cast<std::size_t>(shape)) = {static_cast<int>(indices.size()),
                                                       static_cast<int>(mesh.indices.size())};
        const auto base = static_cast<std::uint32_t>(vertices.size());
        for (const auto index : mesh.indices) {
            indices.push_back(base + index);
        }
        for (auto vertex : mesh.vertices) {
            if (shape == EventShape::Sphere) {
                vertex.normal = 2.f * vertex.position;
            }
            vertices.push_back(vertex);
        }
    };
    append(EventShape::Box, ir::semantic::BoxShape{0.5, 0.5, 0.5}, 0);
    append(EventShape::Cylinder, ir::semantic::TubeShape{.rMax = 0.5, .dz = 0.5}, 12);
    append(EventShape::Ring,
           ir::semantic::TubeShape{.rMin = kRingInnerRadius, .rMax = 0.5, .dz = 0.5}, 48);
    append(EventShape::Cone, ir::semantic::ConeShape{.rMax2 = 0.5, .dz = 0.5}, 32);
    ir::semantic::PconShape sphere;
    for (int i = -4; i <= 4; ++i) {
        const double latitude = i * std::numbers::pi / 8;
        sphere.sections.push_back(
            {0.5 * std::sin(latitude), 0.0, std::abs(i) == 4 ? 0.0 : 0.5 * std::cos(latitude)});
    }
    append(EventShape::Sphere, sphere, 12);

    try {
        vertices_ = makeBuffer(vertices, "event mesh vertices");
        indices_ = makeBuffer(indices, "event mesh indices");
        shader_ = sg_make_shader(event_event_shader_desc(sg_query_backend()));
        if (sg_query_shader_state(shader_) != SG_RESOURCESTATE_VALID) {
            throw std::runtime_error("Event shader creation failed");
        }
    } catch (...) {
        release();
        throw;
    }
}

void EventRenderer::upload(const EventRenderData &data) {
    if (data.instance_count == 0) {
        clear();
        return;
    }
    // Sokol binding offsets are signed ints.
    if (data.instance_count >
        static_cast<std::size_t>(std::numeric_limits<int>::max()) / sizeof(glm::mat4)) {
        throw std::runtime_error("Event exceeds GPU buffer offset limits");
    }
    ensureMeshes();
    std::vector<glm::mat4> packed;
    packed.reserve(data.instance_count);
    std::vector<Draw> draws;
    for (std::size_t i = 0; i < data.layers.size(); ++i) {
        const auto &layer = data.layers[i];
        for (std::size_t j = 0; j < layer.batches.size(); ++j) {
            const auto &batch = layer.batches[j];
            if (batch.instances.empty()) {
                continue;
            }
            const auto mesh = meshes_.at(static_cast<std::size_t>(batch.shape));
            draws.push_back({i, j, mesh, static_cast<int>(packed.size() * sizeof(glm::mat4))});
            for (const auto &instance : batch.instances) {
                auto &matrix = packed.emplace_back(instance.transform);
                const auto key = rowKey(instance.row);
                matrix[0].w = key.x;
                matrix[1].w = key.y;
                matrix[2].w = key.z;
                matrix[3].w = instance.energy;
                if (layer.kind == EventKind::Track) {
                    // Tracks have no energy cut. Reuse that slot for sign and
                    // log momentum without growing the buffer for every cell.
                    const auto &info = layer.tracks.at(instance.row);
                    matrix[3].w = 5.f * info.charge_sign + info.log_momentum;
                }
            }
        }
    }
    // Keep the previous event usable until the replacement is fully resident.
    const auto instances = makeBuffer(packed, "event instances");
    clear();
    instances_ = instances;
    draws_ = std::move(draws);
}

sg_pipeline EventRenderer::ensurePipeline(sg_pixel_format color_format, bool blend) {
    if (color_format != color_format_) {
        for (auto &pipeline : pipelines_) {
            sg_destroy_pipeline(pipeline);
            pipeline = {};
        }
        color_format_ = color_format;
    }
    auto &cached = pipelines_[blend ? 1 : 0];
    if (cached.id != SG_INVALID_ID) {
        return cached;
    }

    sg_pipeline_desc desc{};
    desc.shader = shader_;
    desc.layout.buffers[0].stride = static_cast<int>(sizeof(Vertex));
    desc.layout.buffers[1].stride = static_cast<int>(sizeof(glm::mat4));
    desc.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;
    desc.layout.attrs[ATTR_event_event_a_position].format = SG_VERTEXFORMAT_FLOAT3;
    desc.layout.attrs[ATTR_event_event_a_position].offset = offsetof(Vertex, position);
    desc.layout.attrs[ATTR_event_event_a_normal].format = SG_VERTEXFORMAT_FLOAT3;
    desc.layout.attrs[ATTR_event_event_a_normal].offset = offsetof(Vertex, normal);
    constexpr std::array columns{ATTR_event_event_inst0, ATTR_event_event_inst1,
                                 ATTR_event_event_inst2, ATTR_event_event_inst3};
    for (std::size_t i = 0; i < columns.size(); ++i) {
        auto &attribute = desc.layout.attrs[columns[i]];
        attribute.buffer_index = 1;
        attribute.format = SG_VERTEXFORMAT_FLOAT4;
        attribute.offset = static_cast<int>(i * sizeof(glm::vec4));
    }
    desc.index_type = SG_INDEXTYPE_UINT32;
    // The composite pass identifies background by clear depth. Blended
    // event objects over empty space must leave depth too, like outlines.
    desc.depth.write_enabled = true;
    desc.depth.compare = useReversedZ() ? SG_COMPAREFUNC_GREATER_EQUAL : SG_COMPAREFUNC_LESS_EQUAL;
    desc.cull_mode = SG_CULLMODE_NONE;
    desc.color_count = 1;
    desc.colors[0].pixel_format = color_format;
    if (blend) {
        // Draw the front surface once, after all opaque event layers.
        desc.face_winding = SG_FACEWINDING_CCW;
        desc.cull_mode = SG_CULLMODE_BACK;
        auto &alpha = desc.colors[0].blend;
        alpha.enabled = true;
        alpha.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        alpha.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        alpha.src_factor_alpha = SG_BLENDFACTOR_ONE;
        alpha.dst_factor_alpha = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    }
    desc.label = "event pipeline";
    const auto pipeline = sg_make_pipeline(&desc);
    if (sg_query_pipeline_state(pipeline) != SG_RESOURCESTATE_VALID) {
        if (pipeline.id != SG_INVALID_ID) {
            sg_destroy_pipeline(pipeline);
        }
        throw std::runtime_error("Event pipeline creation failed");
    }
    cached = pipeline;
    return cached;
}

void EventRenderer::render(const EventRenderData &data, const Camera &camera,
                           const glm::mat4 &view_proj, sg_pixel_format color_format,
                           const Config &cfg, float viewport_height, Target target,
                           CollisionFrame collision) {
    if (draws_.empty()) {
        return;
    }
    // Links depend only on the immutable event and selection. Reuse them
    // across frames, especially for clusters with many calorimeter cells.
    if (selection_ != data.selection) {
        selected_rows_ = selectedEventRows(data, true);
        selection_ = data.selection;
    }
    const bool xray = target == Target::Xray;
    const auto projection = camera.proj(1.f, true);
    const float pixel_scale = 2.f / (projection[1][1] * viewport_height);
    const EventWedge wedge{cfg};
    event_fs_params_t fs{};
    fs.cut_start[0] = wedge.start.x;
    fs.cut_start[1] = wedge.start.y;
    fs.cut_start[2] = wedge.active ? 1.f : 0.f;
    fs.cut_start[3] = wedge.large ? 1.f : 0.f;
    fs.cut_end[0] = wedge.end.x;
    fs.cut_end[1] = wedge.end.y;
    fs.pulse[0] = collision.inverse_radius;
    fs.pulse[1] = collision.progress;
    fs.pulse[2] = collision.hide_unlit ? 1.f : 0.f;

    event_vs_params_t vs{};
    std::memcpy(vs.view_proj, glm::value_ptr(view_proj), sizeof(vs.view_proj));
    vs.depth_params[0] =
        useLogDepth() && camera.projection == ProjectionMode::Perspective ? 1.f : 0.f;
    vs.depth_params[1] = camera.far_plane;

    sg_bindings bindings{};
    bindings.vertex_buffers[0] = vertices_;
    bindings.vertex_buffers[1] = instances_;
    bindings.index_buffer = indices_;
    for (const bool blend : {false, true}) {
        // For X-ray keep the nearest surface and its straight alpha. Blend it
        // once, against detector color, after resolving all event geometry.
        if (xray && blend) {
            break;
        }
        bool started = false;
        for (const auto &draw : draws_) {
            const auto &layer = data.layers.at(draw.layer);
            const auto &batch = layer.batches.at(draw.batch);
            auto style = data.batchStyle(draw.layer, batch);
            if (xray) {
                style.visibility = occludedVisibility(cfg.event_xray, style.visibility);
            } else if ((style.opacity < 1.f) != blend) {
                continue;
            }
            if (style.visibility == EventVisibility::Hidden ||
                (style.visibility == EventVisibility::Selected && selected_rows_.empty())) {
                continue;
            }
            if (!started) {
                sg_apply_pipeline(ensurePipeline(color_format, blend));
                sg_apply_uniforms(UB_event_fs_params, SG_RANGE(fs));
                started = true;
            }
            vs.color_cut[0] = layer.color.r;
            vs.color_cut[1] = layer.color.g;
            vs.color_cut[2] = layer.color.b;
            vs.color_cut[3] = layer.has_energy ? layer.energy_cut : -1.f;
            const auto key = data.selection && data.selection->layer == draw.layer
                                 ? rowKey(data.selection->row)
                                 : glm::vec3{-1.f};
            vs.selection[0] = key.x;
            vs.selection[1] = key.y;
            vs.selection[2] = key.z;
            vs.selection[3] = style.opacity;
            vs.style[0] = style.scale;
            vs.style[1] = style.min_pixels * pixel_scale;
            vs.style[2] = batch.shape == EventShape::Sphere ? 1.f : 0.f;
            vs.style[3] =
                layer.kind == EventKind::Track ? static_cast<float>(data.style.track_color) : 0.f;
            sg_apply_uniforms(UB_event_vs_params, SG_RANGE(vs));
            visitEventRanges(
                batch, draw.layer, style.visibility, selected_rows_,
                [&](std::size_t first, std::size_t count) {
                    bindings.vertex_buffer_offsets[1] =
                        draw.instance_offset + static_cast<int>(first * sizeof(glm::mat4));
                    sg_apply_bindings(&bindings);
                    sg_draw(draw.mesh.first_index, draw.mesh.index_count, static_cast<int>(count));
                    ++stats_.draw_calls;
                    stats_.instances += static_cast<std::uint32_t>(count);
                    stats_.triangles +=
                        static_cast<std::uint64_t>(draw.mesh.index_count / 3) * count;
                });
        }
    }
}

void EventRenderer::clear() {
    destroy(instances_);
    draws_.clear();
    selection_.reset();
    selected_rows_.clear();
    stats_ = {};
}

void EventRenderer::release() {
    clear();
    destroy(vertices_);
    destroy(indices_);
    for (auto &pipeline : pipelines_) {
        sg_destroy_pipeline(pipeline);
        pipeline = {};
    }
    if (shader_.id != SG_INVALID_ID) {
        sg_destroy_shader(shader_);
        shader_ = {};
    }
}

} // namespace nodehammer::viewer
