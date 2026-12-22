#include "event_renderer.hpp"

#include <tessellation/primitive_tessellator.hpp>
#include <viewer/backend_caps.hpp>
#include <viewer/event_render_data.hpp>
#include <viewer/event_wedge.hpp>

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

    // One vertex and index buffer across all four unit meshes. A layer only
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
        for (const auto &batch : data.layers[i].batches) {
            if (batch.instances.empty()) {
                continue;
            }
            const auto mesh = meshes_.at(static_cast<std::size_t>(batch.shape));
            draws.push_back({i, mesh, static_cast<int>(packed.size() * sizeof(glm::mat4)),
                             static_cast<int>(batch.instances.size())});
            for (const auto &instance : batch.instances) {
                auto &matrix = packed.emplace_back(instance.transform);
                const auto key = rowKey(instance.row);
                matrix[0].w = key.x;
                matrix[1].w = key.y;
                matrix[2].w = key.z;
                matrix[3].w = instance.energy;
            }
        }
    }
    // Keep the previous event usable until the replacement is fully resident.
    const auto instances = makeBuffer(packed, "event instances");
    clear();
    instances_ = instances;
    draws_ = std::move(draws);
}

void EventRenderer::ensurePipeline(sg_pixel_format color_format) {
    if (pipeline_.id != SG_INVALID_ID && color_format == color_format_) {
        return;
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
    desc.depth.write_enabled = true;
    desc.depth.compare = useReversedZ() ? SG_COMPAREFUNC_GREATER_EQUAL : SG_COMPAREFUNC_LESS_EQUAL;
    desc.cull_mode = SG_CULLMODE_NONE;
    desc.color_count = 1;
    desc.colors[0].pixel_format = color_format;
    desc.label = "event pipeline";
    const auto pipeline = sg_make_pipeline(&desc);
    if (sg_query_pipeline_state(pipeline) != SG_RESOURCESTATE_VALID) {
        if (pipeline.id != SG_INVALID_ID) {
            sg_destroy_pipeline(pipeline);
        }
        throw std::runtime_error("Event pipeline creation failed");
    }
    if (pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(pipeline_);
    }
    pipeline_ = pipeline;
    color_format_ = color_format;
}

void EventRenderer::render(const EventRenderData &data, const Camera &camera, std::uint32_t width,
                           std::uint32_t height, sg_pixel_format color_format, const Config &cfg) {
    stats_ = {};
    if (draws_.empty() || width == 0 || height == 0) {
        return;
    }
    ensurePipeline(color_format);
    sg_apply_pipeline(pipeline_);
    const EventWedge wedge{cfg};
    event_fs_params_t fs{};
    fs.cut_start[0] = wedge.start.x;
    fs.cut_start[1] = wedge.start.y;
    fs.cut_start[2] = wedge.active ? 1.f : 0.f;
    fs.cut_start[3] = wedge.large ? 1.f : 0.f;
    fs.cut_end[0] = wedge.end.x;
    fs.cut_end[1] = wedge.end.y;
    sg_apply_uniforms(UB_event_fs_params, SG_RANGE(fs));

    const auto backend = sg_query_backend();
    const bool gl = backend == SG_BACKEND_GLCORE || backend == SG_BACKEND_GLES3;
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const auto view_proj = camera.proj(aspect, gl, useReversedZ()) * camera.view();
    event_vs_params_t vs{};
    std::memcpy(vs.view_proj, glm::value_ptr(view_proj), sizeof(vs.view_proj));
    vs.depth_params[0] =
        useLogDepth() && camera.projection == ProjectionMode::Perspective ? 1.f : 0.f;
    vs.depth_params[1] = camera.far_plane;

    sg_bindings bindings{};
    bindings.vertex_buffers[0] = vertices_;
    bindings.vertex_buffers[1] = instances_;
    bindings.index_buffer = indices_;
    for (const auto &draw : draws_) {
        const auto &layer = data.layers.at(draw.layer);
        if (!layer.visible) {
            continue;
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
        sg_apply_uniforms(UB_event_vs_params, SG_RANGE(vs));
        bindings.vertex_buffer_offsets[1] = draw.instance_offset;
        sg_apply_bindings(&bindings);
        sg_draw(draw.mesh.first_index, draw.mesh.index_count, draw.instance_count);
        ++stats_.draw_calls;
        stats_.instances += static_cast<std::uint32_t>(draw.instance_count);
        stats_.triangles += static_cast<std::uint64_t>(draw.mesh.index_count / 3) *
                            static_cast<std::uint64_t>(draw.instance_count);
    }
}

void EventRenderer::clear() {
    destroy(instances_);
    draws_.clear();
    stats_ = {};
}

void EventRenderer::release() {
    clear();
    destroy(vertices_);
    destroy(indices_);
    if (pipeline_.id != SG_INVALID_ID) {
        sg_destroy_pipeline(pipeline_);
        pipeline_ = {};
    }
    if (shader_.id != SG_INVALID_ID) {
        sg_destroy_shader(shader_);
        shader_ = {};
    }
}

} // namespace nodehammer::viewer
