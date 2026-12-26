#include "outline_renderer.hpp"

#include <viewer/backend_caps.hpp>
#include <viewer/event_wedge.hpp>
#include <viewer/outline_data.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include "outline.glsl.h"

namespace nodehammer::viewer {
namespace {

struct EdgeVertex {
    glm::vec4 a, b;
    glm::vec3 normal_a, normal_b;
};

void destroy(sg_buffer &buffer) {
    if (buffer.id != SG_INVALID_ID) {
        sg_destroy_buffer(buffer);
        buffer = {};
    }
}

template <typename T> sg_buffer makeBuffer(const std::vector<T> &values, const char *label) {
    if (values.empty()) {
        return {};
    }
    sg_buffer_desc desc{};
    desc.usage.vertex_buffer = true;
    desc.usage.immutable = true;
    desc.size = values.size() * sizeof(T);
    desc.data = {values.data(), desc.size};
    desc.label = label;
    auto buffer = sg_make_buffer(&desc);
    if (sg_query_buffer_state(buffer) != SG_RESOURCESTATE_VALID) {
        destroy(buffer);
        throw std::runtime_error(std::string("GPU allocation failed for ") + label);
    }
    return buffer;
}

} // namespace

void OutlineRenderer::upload(std::span<const OutlineMesh> meshes) {
    // Two triangles form the stroke. Repeat the endpoints only in the local
    // mesh buffer, independent of the number of placements using this solid.
    constexpr std::array<glm::vec2, 6> corners{
        {{0.f, -1.f}, {1.f, -1.f}, {0.f, 1.f}, {0.f, 1.f}, {1.f, -1.f}, {1.f, 1.f}}};
    constexpr auto max_edges =
        std::numeric_limits<int>::max() / sizeof(EdgeVertex) / corners.size();
    std::size_t edge_count = 0;
    for (const auto &mesh : meshes) {
        if (mesh.edges.size() > max_edges - edge_count) {
            throw std::runtime_error("Outline meshes exceed GPU buffer limits");
        }
        edge_count += mesh.edges.size();
    }
    std::vector<EdgeVertex> vertices;
    vertices.reserve(edge_count * corners.size());
    std::vector<Mesh> ranges;
    ranges.reserve(meshes.size());
    for (const auto &mesh : meshes) {
        ranges.push_back({static_cast<int>(vertices.size()),
                          static_cast<int>(mesh.edges.size() * corners.size())});
        for (const auto &edge : mesh.edges) {
            for (const auto &corner : corners) {
                vertices.push_back(
                    {{edge.a, corner.x}, {edge.b, corner.y}, edge.normal_a, edge.normal_b});
            }
        }
    }
    const auto buffer = makeBuffer(vertices, "outline edges");
    clear();
    vertices_ = buffer;
    meshes_ = std::move(ranges);
}

void OutlineRenderer::setInstances(std::span<const OutlineInstance> instances) {
    if (instances.size() > std::numeric_limits<int>::max() / sizeof(glm::mat4)) {
        throw std::runtime_error("Outline instances exceed GPU buffer limits");
    }
    // Pack selected elements last for the selected-only X-ray pass and to
    // keep them legible in overlays. Store selection in the matrix's last w.
    std::map<std::pair<bool, std::size_t>, std::vector<glm::mat4>> groups;
    for (const auto &instance : instances) {
        if (meshes_.at(instance.mesh).vertex_count != 0) {
            auto &group = groups[{instance.selected, instance.mesh}];
            group.emplace_back(instance.world)[3].w = instance.selected ? 1.f : 0.f;
        }
    }
    std::vector<Draw> draws;
    std::size_t selected_draws = 0;
    std::vector<glm::mat4> packed;
    packed.reserve(instances.size());
    for (const auto &[key, group] : groups) {
        if (key.first) {
            ++selected_draws;
        }
        draws.push_back({meshes_.at(key.second),
                         static_cast<int>(packed.size() * sizeof(glm::mat4)),
                         static_cast<int>(group.size())});
        packed.insert(packed.end(), group.begin(), group.end());
    }
    const auto buffer = makeBuffer(packed, "outline instances");
    destroy(instances_);
    instances_ = buffer;
    draws_ = std::move(draws);
    selected_draws_ = selected_draws;
}

sg_pipeline OutlineRenderer::ensurePipeline(sg_pixel_format color_format, Pass pass) {
    // The X-ray and scene targets may use different color formats.
    auto &cached = pipelines_.at(static_cast<std::size_t>(pass));
    if (cached.handle.id != SG_INVALID_ID && color_format == cached.color_format) {
        return cached.handle;
    }
    if (shader_.id == SG_INVALID_ID) {
        shader_ = sg_make_shader(outline_outline_shader_desc(sg_query_backend()));
        if (sg_query_shader_state(shader_) != SG_RESOURCESTATE_VALID) {
            if (shader_.id != SG_INVALID_ID) {
                sg_destroy_shader(shader_);
                shader_ = {};
            }
            throw std::runtime_error("Outline shader creation failed");
        }
    }
    sg_pipeline_desc desc{};
    desc.shader = shader_;
    desc.layout.buffers[0].stride = static_cast<int>(sizeof(EdgeVertex));
    desc.layout.buffers[1].stride = static_cast<int>(sizeof(glm::mat4));
    desc.layout.buffers[1].step_func = SG_VERTEXSTEP_PER_INSTANCE;
    auto &attrs = desc.layout.attrs;
    attrs[ATTR_outline_outline_edge_a].format = SG_VERTEXFORMAT_FLOAT4;
    attrs[ATTR_outline_outline_edge_a].offset = offsetof(EdgeVertex, a);
    attrs[ATTR_outline_outline_edge_b].format = SG_VERTEXFORMAT_FLOAT4;
    attrs[ATTR_outline_outline_edge_b].offset = offsetof(EdgeVertex, b);
    attrs[ATTR_outline_outline_normal_a].format = SG_VERTEXFORMAT_FLOAT3;
    attrs[ATTR_outline_outline_normal_a].offset = offsetof(EdgeVertex, normal_a);
    attrs[ATTR_outline_outline_normal_b].format = SG_VERTEXFORMAT_FLOAT3;
    attrs[ATTR_outline_outline_normal_b].offset = offsetof(EdgeVertex, normal_b);
    constexpr std::array columns{ATTR_outline_outline_inst0, ATTR_outline_outline_inst1,
                                 ATTR_outline_outline_inst2, ATTR_outline_outline_inst3};
    for (std::size_t i = 0; i < columns.size(); ++i) {
        auto &attr = attrs[columns[i]];
        attr.buffer_index = 1;
        attr.format = SG_VERTEXFORMAT_FLOAT4;
        attr.offset = static_cast<int>(i * sizeof(glm::vec4));
    }
    // Scene compositing uses depth to identify the sky. The X-ray pass
    // needs the nearest event depth to compare with the detector.
    desc.depth.write_enabled = true;
    desc.depth.compare = pass == Pass::Overlay ? SG_COMPAREFUNC_ALWAYS
                         : useReversedZ()      ? SG_COMPAREFUNC_GREATER_EQUAL
                                               : SG_COMPAREFUNC_LESS_EQUAL;
    desc.cull_mode = SG_CULLMODE_NONE;
    desc.color_count = 1;
    desc.colors[0].pixel_format = color_format;
    // Preserve straight color and coverage for the later X-ray blend.
    if (pass != Pass::Xray) {
        auto &blend = desc.colors[0].blend;
        blend.enabled = true;
        blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
        blend.dst_factor_alpha = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    }
    desc.label = "outline pipeline";
    const auto pipeline = sg_make_pipeline(&desc);
    if (sg_query_pipeline_state(pipeline) != SG_RESOURCESTATE_VALID) {
        if (pipeline.id != SG_INVALID_ID) {
            sg_destroy_pipeline(pipeline);
        }
        throw std::runtime_error("Outline pipeline creation failed");
    }
    if (cached.handle.id != SG_INVALID_ID) {
        sg_destroy_pipeline(cached.handle);
    }
    cached = {pipeline, color_format};
    return pipeline;
}

void OutlineRenderer::renderOccluded(const Camera &camera, const glm::mat4 &view_proj,
                                     std::uint32_t width, std::uint32_t height,
                                     sg_pixel_format color_format, const Config &cfg,
                                     float pixel_scale) {
    if (cfg.event_xray == EventXray::Off) {
        return;
    }
    // setInstances packs the selected groups at the end of the buffer.
    std::span<const Draw> draws{draws_};
    if (cfg.event_xray == EventXray::Selected) {
        draws = draws.last(selected_draws_);
    }
    renderPass(camera, view_proj, width, height, color_format, cfg, pixel_scale, Pass::Xray, draws);
}

void OutlineRenderer::render(const Camera &camera, const glm::mat4 &view_proj, std::uint32_t width,
                             std::uint32_t height, sg_pixel_format color_format, const Config &cfg,
                             bool xray, float pixel_scale) {
    renderPass(camera, view_proj, width, height, color_format, cfg, pixel_scale,
               xray ? Pass::Overlay : Pass::Visible, draws_);
}

void OutlineRenderer::renderPass(const Camera &camera, const glm::mat4 &view_proj,
                                 std::uint32_t width, std::uint32_t height,
                                 sg_pixel_format color_format, const Config &cfg, float pixel_scale,
                                 Pass pass, std::span<const Draw> draws) {
    if (draws.empty() || !width || !height) {
        return;
    }
    sg_apply_pipeline(ensurePipeline(color_format, pass));
    const bool perspective = camera.projection == ProjectionMode::Perspective;
    const auto eye = perspective ? camera.eye() : camera.eye() - camera.target;
    outline_vs_params_t vs{};
    std::memcpy(vs.view_proj, glm::value_ptr(view_proj), sizeof(vs.view_proj));
    std::memcpy(vs.eye, glm::value_ptr(eye), 3 * sizeof(float));
    vs.eye[3] = perspective ? 1.f : 0.f;
    vs.viewport[0] = static_cast<float>(width);
    vs.viewport[1] = static_cast<float>(height);
    vs.viewport[2] = pixel_scale;
    vs.depth_params[0] = camera.near_plane;
    vs.depth_params[1] = camera.far_plane;
    vs.depth_params[2] = useLogDepth() && perspective ? 1.f : 0.f;
    vs.depth_params[3] = useReversedZ() ? (perspective ? 1.e-4f : 2.e-6f) : -1.e-5f;
    sg_apply_uniforms(UB_outline_vs_params, SG_RANGE(vs));

    const EventWedge wedge{cfg};
    outline_fs_params_t fs{};
    fs.cut_start[0] = wedge.start.x;
    fs.cut_start[1] = wedge.start.y;
    fs.cut_start[2] = wedge.active ? 1.f : 0.f;
    fs.cut_start[3] = wedge.large ? 1.f : 0.f;
    fs.cut_end[0] = wedge.end.x;
    fs.cut_end[1] = wedge.end.y;
    // A weak fringe must not replace a solid hit or edge in the nearest-surface target.
    fs.cut_end[2] = pass == Pass::Xray ? 0.5f : 0.f;
    sg_apply_uniforms(UB_outline_fs_params, SG_RANGE(fs));
    sg_bindings bindings{};
    bindings.vertex_buffers[0] = vertices_;
    bindings.vertex_buffers[1] = instances_;
    for (const auto &draw : draws) {
        bindings.vertex_buffer_offsets[1] = draw.instance_offset;
        sg_apply_bindings(&bindings);
        sg_draw(draw.mesh.first_vertex, draw.mesh.vertex_count, draw.instance_count);
    }
}

void OutlineRenderer::clear() {
    destroy(vertices_);
    destroy(instances_);
    meshes_.clear();
    draws_.clear();
    selected_draws_ = 0;
}

void OutlineRenderer::release() {
    clear();
    for (auto &pipeline : pipelines_) {
        if (pipeline.handle.id != SG_INVALID_ID) {
            sg_destroy_pipeline(pipeline.handle);
            pipeline = {};
        }
    }
    if (shader_.id != SG_INVALID_ID) {
        sg_destroy_shader(shader_);
        shader_ = {};
    }
}

} // namespace nodehammer::viewer
