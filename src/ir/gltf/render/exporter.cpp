#include <ir/gltf/render/exporter.hpp>

#include <detail/file_io.hpp>
#include <detail/overloaded.hpp>
#include <detail/utf8.hpp>
#include <diagnostic_codes.hpp>
#include <ir/id_order.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <tiny_gltf_v3.h>

#include <algorithm>
#include <cfloat>
#include <clocale>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <xlocale.h>
#endif

namespace nodehammer::ir {
namespace {

using Value = detail::JsonValue;

template <typename T> T checkedSize(auto size) {
    if (!std::in_range<T>(size)) {
        throw std::overflow_error("glTF array or string exceeds TinyGLTF's size limit");
    }
    return static_cast<T>(size);
}

tg3_str view(std::string_view text) {
    // TinyGLTF 3 copies arbitrary bytes into JSON, even when the source
    // (e.g. a Lua string) is not valid UTF-8.
    if (!detail::validUtf8(text)) {
        throw std::runtime_error("invalid UTF-8 in glTF string");
    }
    return {text.data(), checkedSize<uint32_t>(text.size())};
}

// TinyGLTF 3 borrows every array and string until serialization. Keep the
// top-level vectors in the exporter and give nested arrays stable addresses.
// Metadata can be temporary, so copy its strings too.
class Storage {
  public:
    template <typename T> std::span<T> array(std::size_t size) {
        if (size == 0) {
            return {};
        }
        auto data = std::make_shared<T[]>(checkedSize<uint32_t>(size));
        std::span<T> result{data.get(), size};
        arrays_.push_back(std::move(data));
        return result;
    }

    tg3_str copy(std::string_view text) { return view(strings_.emplace_back(text)); }

    const tg3_value *extras(const Value &source) {
        if (source.empty()) {
            return nullptr;
        }
        auto &result = array<tg3_value>(1).front();
        result = value(source);
        return &result;
    }

    tg3_value value(const Value &source) {
        tg3_value result{};
        std::visit(detail::overloaded{
                       [](std::monostate) {},
                       [&](bool b) {
                           result.type = TG3_VALUE_BOOL;
                           result.bool_val = b;
                       },
                       [&](int64_t i) {
                           result.type = TG3_VALUE_INT;
                           result.int_val = i;
                       },
                       [&](double d) {
                           result.type = TG3_VALUE_REAL;
                           result.real_val = d;
                       },
                       [&](const std::string &str) {
                           result.type = TG3_VALUE_STRING;
                           result.string_val = copy(str);
                       },
                       [&](const Value::Array &items) {
                           auto elements = array<tg3_value>(items.size());
                           std::ranges::transform(items, elements.begin(),
                                                  [&](const Value &item) { return value(item); });
                           result.type = TG3_VALUE_ARRAY;
                           result.array_data = elements.data();
                           result.array_count = checkedSize<uint32_t>(elements.size());
                       },
                       [&](const Value::Object &members) {
                           auto pairs = array<tg3_kv_pair>(members.size());
                           std::ranges::transform(members, pairs.begin(), [&](const auto &member) {
                               return tg3_kv_pair{copy(member.first), value(member.second)};
                           });
                           result.type = TG3_VALUE_OBJECT;
                           result.object_data = pairs.data();
                           result.object_count = checkedSize<uint32_t>(pairs.size());
                       },
                   },
                   source.value());
        return result;
    }

  private:
    // Type-erased owners keep each array's deleter. std::pmr would require
    // libc++ symbols unavailable on the macOS 13 wheel deployment target.
    std::vector<std::shared_ptr<void>> arrays_;
    std::deque<std::string> strings_;
};

tg3_material makeMaterial(const render::Material &mat, Storage &storage,
                          std::set<std::string_view> &used) {
    tg3_material result{};
    result.name = view(mat.name);
    result.alpha_mode = view(mat.alphaMode);
    result.alpha_cutoff = mat.alphaCutoff;
    result.double_sided = mat.doubleSided;
    std::copy_n(glm::value_ptr(mat.emissiveFactor), 3, result.emissive_factor);
    auto &pbr = result.pbr_metallic_roughness;
    std::copy_n(glm::value_ptr(mat.baseColorFactor), 4, pbr.base_color_factor);
    pbr.metallic_factor = mat.metallicFactor;
    pbr.roughness_factor = mat.roughnessFactor;
    // In the C API zero is a valid index, including for optional textures.
    pbr.base_color_texture.index = -1;
    pbr.metallic_roughness_texture.index = -1;
    result.normal_texture.index = -1;
    result.occlusion_texture.index = -1;
    result.emissive_texture.index = -1;

    std::vector<tg3_extension> extensions;
    auto add = [&](std::string_view name, Value::Object fields) {
        used.insert(name);
        extensions.push_back({view(name), storage.value(Value::makeObject(std::move(fields)))});
    };
    if (mat.ior) {
        add("KHR_materials_ior", {{"ior", *mat.ior}});
    }
    if (mat.transmissionFactor) {
        add("KHR_materials_transmission", {{"transmissionFactor", *mat.transmissionFactor}});
    }
    if (mat.clearcoatFactor) {
        Value::Object fields{{"clearcoatFactor", *mat.clearcoatFactor}};
        if (mat.clearcoatRoughnessFactor) {
            fields.emplace_back("clearcoatRoughnessFactor", *mat.clearcoatRoughnessFactor);
        }
        add("KHR_materials_clearcoat", std::move(fields));
    }
    if (mat.anisotropyStrength) {
        Value::Object fields{{"anisotropyStrength", *mat.anisotropyStrength}};
        if (mat.anisotropyRotation) {
            fields.emplace_back("anisotropyRotation", *mat.anisotropyRotation);
        }
        add("KHR_materials_anisotropy", std::move(fields));
    }
    if (mat.specularFactor || mat.specularColorFactor) {
        Value::Object fields;
        if (mat.specularFactor) {
            fields.emplace_back("specularFactor", *mat.specularFactor);
        }
        if (mat.specularColorFactor) {
            const auto &c = *mat.specularColorFactor;
            fields.emplace_back("specularColorFactor", Value::makeArray({c.r, c.g, c.b}));
        }
        add("KHR_materials_specular", std::move(fields));
    }

    auto data = storage.array<tg3_extension>(extensions.size());
    std::ranges::copy(extensions, data.begin());
    result.ext.extensions = data.data();
    result.ext.extensions_count = checkedSize<uint32_t>(data.size());
    return result;
}

const tg3_value *nodeExtras(const render::Node &node, Storage &storage) {
    if (!node.wireLod || !(node.extras.isNull() || node.extras.isObject())) {
        return storage.extras(node.extras);
    }
    const auto &wire = *node.wireLod;
    const auto numbers = [](const auto &values) {
        return Value::makeArray(Value::Array(values.begin(), values.end()));
    };
    auto extras = node.extras;
    auto lod = Value::makeObject({
        {"radius", wire.radius},
        {"half_length", wire.halfLength},
        {"min_pixels", wire.minPixels},
        {"max_distance", wire.maxDistance},
        {"distance_factors", numbers(wire.distanceFactors)},
        {"fractions", numbers(wire.fractions)},
        {"hint_pixels", wire.hintPixels},
    });
    extras.set("nodehammer_wire_lod", std::move(lod));
    return storage.extras(extras);
}

tg3_node makeNode(const render::Node &node, int32_t mesh, const ExportConfig &config,
                  bool standalone) {
    tg3_node result{};
    result.name = view(node.name);
    result.camera = result.skin = result.light = result.emitter = -1;
    result.mesh = mesh;
    // GLM and glTF both store column-major matrices.
    glm::mat4 transform = standalone ? node.worldTransform : node.localTransform;
    if (config.bakeUnitScale) {
        transform[3] = glm::vec4(glm::vec3(transform[3]) * static_cast<float>(config.unitScale),
                                 transform[3].w);
    } else if (standalone || !node.parentId) {
        transform = glm::mat4(glm::scale(glm::dmat4(transform), glm::dvec3(config.unitScale)));
    }
    std::copy_n(glm::value_ptr(transform), 16, result.matrix);
    result.has_matrix = 1;
    return result;
}

// TinyGLTF 3.1 uses snprintf for JSON numbers on MSVC and platforms where
// long double has double precision. The host (e.g. Python) may use a decimal
// comma. Restrict the C locale to this thread for the duration of the write.
#if defined(_MSC_VER) || LDBL_MANT_DIG <= 53
class NumericLocale {
  public:
    NumericLocale(const NumericLocale &) = delete;
    NumericLocale &operator=(const NumericLocale &) = delete;
#ifdef _WIN32
    NumericLocale() {
        if (mode_ == -1) {
            throw std::runtime_error("cannot enable a thread-local locale");
        }
        if (!std::setlocale(LC_NUMERIC, "C")) {
            _configthreadlocale(mode_);
            throw std::runtime_error("cannot set the numeric locale for glTF");
        }
    }
    ~NumericLocale() {
        std::setlocale(LC_NUMERIC, previous_.c_str());
        _configthreadlocale(mode_);
    }

  private:
    std::string previous_{std::setlocale(LC_NUMERIC, nullptr)};
    int mode_{_configthreadlocale(_ENABLE_PER_THREAD_LOCALE)};
#else
    NumericLocale() {
        if (!previous_) {
            if (locale_) {
                freelocale(locale_);
            }
            throw std::runtime_error("cannot set the numeric locale for glTF");
        }
    }
    ~NumericLocale() {
        uselocale(previous_);
        freelocale(locale_);
    }

  private:
    locale_t locale_{newlocale(LC_NUMERIC_MASK, "C", nullptr)};
    locale_t previous_{locale_ ? uselocale(locale_) : nullptr};
#endif
};
#endif

// A glTF buffer URI is relative to the JSON file. Encode the UTF-8 filename
// as a single path segment so a literal '#' or '%' survives URI resolution.
std::string bufferUri(const std::filesystem::path &path) {
    std::string uri;
    for (const auto ch : path.filename().u8string()) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '.' || ch == '_' || ch == '~') {
            uri += static_cast<char>(ch);
        } else {
            uri += std::format("%{:02X}", static_cast<unsigned>(ch));
        }
    }
    return uri;
}

// Both the Conan and source builds leave TinyGLTF's optional filesystem layer
// disabled. Use the same checked file writes as the other exporters.
void writeModel(tg3_model model, std::span<const std::byte> bytes,
                const std::filesystem::path &path, bool binary) {
    std::filesystem::path binPath;
    std::string uri;
    tg3_buffer buffer{};
    if (!bytes.empty()) {
        buffer.byte_length = bytes.size();
        if (binary) {
            buffer.data = {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()};
        } else {
            binPath = path;
            binPath.replace_extension(".bin");
            if (binPath == path) {
                binPath += ".bin";
            }
            uri = bufferUri(binPath);
            buffer.uri = view(uri);
        }
        model.buffers = &buffer;
        model.buffers_count = 1;
    }

    tinygltf3::ErrorStack errors;
    tg3_write_options options;
    tg3_write_options_init(&options);
    options.pretty_print = 0;
    options.write_binary = binary;
    uint8_t *data = nullptr;
    uint64_t size = 0;
    const auto status = [&] {
#if defined(_MSC_VER) || LDBL_MANT_DIG <= 53
        NumericLocale locale;
#endif
        return tg3_write_to_memory(&model, errors.get(), &data, &size, &options);
    }();
    auto release = [&](uint8_t *ptr) { tg3_write_free(ptr, &options); };
    const std::unique_ptr<uint8_t, decltype(release)> output{data, release};
    if (status != TG3_OK) {
        const auto *error = errors.entry(0);
        throw std::runtime_error(error && error->message ? error->message
                                                         : "TinyGLTF serialization failed");
    }
    if (!binary && !bytes.empty()) {
        detail::file_io::writeFile(binPath, bytes);
    }
    detail::file_io::writeFile(
        path, std::as_bytes(std::span{output.get(), checkedSize<std::size_t>(size)}));
}

} // namespace

std::string_view GltfExporter::formatName() const noexcept { return "gltf"; }

std::vector<std::string> GltfExporter::supportedExtensions() const { return {".glb", ".gltf"}; }

void GltfExporter::write(const render::Scene &scene, const std::filesystem::path &path,
                         const ExportConfig &config) const try {
    Storage storage;
    tg3_model model{};
    model.asset.version = view("2.0");
    model.asset.generator = view("nodehammer");

    std::vector<tg3_material> materials;
    std::unordered_map<render::MaterialId, int32_t> matIdx;
    std::set<std::string_view> used;
    for (const auto *entry : entriesById(scene.materials)) {
        const auto &[id, mat] = *entry;
        matIdx[id] = checkedSize<int32_t>(materials.size());
        materials.push_back(makeMaterial(mat, storage, used));
    }
    std::vector<tg3_str> extensions;
    for (const auto &name : used) {
        extensions.push_back(view(name));
    }
    model.extensions_used = extensions.data();
    model.extensions_used_count = checkedSize<uint32_t>(extensions.size());
    model.materials = materials.data();
    model.materials_count = checkedSize<uint32_t>(materials.size());

    // Each asset contributes two buffer views and three accessors. Its
    // primitives share the geometry even when they use different materials.
    std::vector<std::byte> bytes;
    std::vector<tg3_buffer_view> views;
    std::vector<tg3_accessor> accessors;
    std::unordered_map<render::MeshAssetId, tg3_primitive> geometry;
    auto appendView = [&](std::span<const std::byte> data, int32_t target, uint32_t stride) {
        const auto index = checkedSize<int32_t>(views.size());
        auto &bv = views.emplace_back();
        bv.buffer = 0;
        bv.byte_offset = bytes.size();
        bv.byte_length = data.size();
        bv.byte_stride = stride;
        bv.target = target;
        bytes.insert(bytes.end(), data.begin(), data.end());
        return index;
    };

    for (const auto *entry : entriesById(scene.meshAssets)) {
        const auto &[id, asset] = *entry;
        if (asset.vertices.empty() || asset.indices.empty()) {
            continue;
        }
        std::vector<render::Vertex> scaled;
        if (config.bakeUnitScale) {
            scaled.reserve(asset.vertices.size());
            for (const auto &v : asset.vertices) {
                scaled.push_back({v.position * static_cast<float>(config.unitScale), v.normal});
            }
        }
        const auto &vertices = config.bakeUnitScale ? scaled : asset.vertices;
        // Both element sizes are multiples of four, so every view starts aligned.
        static_assert(sizeof(render::Vertex) % 4 == 0);
        const auto vertexView = appendView(std::as_bytes(std::span{vertices}),
                                           TG3_TARGET_ARRAY_BUFFER, sizeof(render::Vertex));
        const auto indexView =
            appendView(std::as_bytes(std::span{asset.indices}), TG3_TARGET_ELEMENT_ARRAY_BUFFER, 0);

        glm::vec3 low{std::numeric_limits<float>::max()};
        glm::vec3 high{std::numeric_limits<float>::lowest()};
        for (const auto &v : vertices) {
            low = glm::min(low, v.position);
            high = glm::max(high, v.position);
        }
        auto bounds = storage.array<double>(6);
        std::copy_n(glm::value_ptr(low), 3, bounds.begin());
        std::copy_n(glm::value_ptr(high), 3, bounds.begin() + 3);

        auto attrs = storage.array<tg3_str_int_pair>(2);
        attrs[0] = {view("POSITION"), checkedSize<int32_t>(accessors.size())};
        auto &position = accessors.emplace_back();
        position.buffer_view = vertexView;
        position.byte_offset = offsetof(render::Vertex, position);
        position.component_type = TG3_COMPONENT_TYPE_FLOAT;
        position.type = TG3_TYPE_VEC3;
        position.count = vertices.size();
        position.min_values = bounds.data();
        position.max_values = bounds.data() + 3;
        position.min_values_count = position.max_values_count = 3;

        attrs[1] = {view("NORMAL"), checkedSize<int32_t>(accessors.size())};
        auto &normal = accessors.emplace_back();
        normal.buffer_view = vertexView;
        normal.byte_offset = offsetof(render::Vertex, normal);
        normal.component_type = TG3_COMPONENT_TYPE_FLOAT;
        normal.type = TG3_TYPE_VEC3;
        normal.count = vertices.size();

        auto &primitive = geometry[id];
        primitive.attributes = attrs.data();
        primitive.attributes_count = 2;
        primitive.mode = TG3_MODE_TRIANGLES;
        primitive.material = -1;
        primitive.indices = checkedSize<int32_t>(accessors.size());
        auto &indices = accessors.emplace_back();
        indices.buffer_view = indexView;
        indices.component_type = TG3_COMPONENT_TYPE_UNSIGNED_INT;
        indices.type = TG3_TYPE_SCALAR;
        indices.count = asset.indices.size();
    }
    model.buffer_views = views.data();
    model.buffer_views_count = checkedSize<uint32_t>(views.size());
    model.accessors = accessors.data();
    model.accessors_count = checkedSize<uint32_t>(accessors.size());

    // Share single bindings by (asset, material). Merged nodes can carry
    // several bindings and need one mesh with multiple primitives.
    std::vector<tg3_mesh> meshes;
    using MeshKey = std::pair<uint64_t, uint64_t>;
    std::map<MeshKey, int32_t> sharedMeshes;
    auto meshFor = [&](const render::Node &node) -> int32_t {
        const auto &bindings = node.meshBindings;
        if (bindings.empty()) {
            return -1;
        }
        const auto &first = bindings.front();
        const MeshKey key{first.meshId.value, first.materialId.value};
        if (bindings.size() == 1) {
            if (auto it = sharedMeshes.find(key); it != sharedMeshes.end()) {
                return it->second;
            }
        }

        auto primitives = storage.array<tg3_primitive>(bindings.size());
        std::size_t count = 0;
        for (const auto &binding : bindings) {
            auto it = geometry.find(binding.meshId);
            if (it == geometry.end()) {
                continue;
            }
            auto &primitive = primitives[count++];
            primitive = it->second;
            if (auto material = matIdx.find(binding.materialId); material != matIdx.end()) {
                primitive.material = material->second;
            }
        }
        if (count == 0) {
            return -1;
        }
        const auto index = checkedSize<int32_t>(meshes.size());
        auto &mesh = meshes.emplace_back();
        mesh.primitives = primitives.data();
        mesh.primitives_count = checkedSize<uint32_t>(count);
        if (bindings.size() == 1) {
            mesh.name = view(scene.meshAssets.at(first.meshId).name);
            sharedMeshes.emplace(key, index);
        } else {
            mesh.name = view(node.name);
        }
        return index;
    };

    // Assign node indices in breadth-first order, with parents before
    // children. Multi-scene names omit the world prefix.
    std::unordered_map<render::NodeId, int32_t> nodeIdx;
    std::unordered_map<render::NodeId, std::string> namePaths;
    std::queue<render::NodeId> pending;
    pending.push(scene.rootId);
    while (!pending.empty()) {
        const auto id = pending.front();
        pending.pop();
        if (!scene.nodes.contains(id) || nodeIdx.contains(id)) {
            continue;
        }
        nodeIdx.emplace(id, checkedSize<int32_t>(nodeIdx.size()));
        const auto &node = scene.nodes.at(id);
        if (config.gltf.multiScene && node.parentId) {
            const auto parent = namePaths.find(*node.parentId);
            namePaths[id] = parent == namePaths.end() || parent->second.empty()
                                ? node.name
                                : parent->second + config.gltf.sceneNameSeparator + node.name;
        }
        for (auto child : node.children) {
            pending.push(child);
        }
    }

    std::vector<tg3_node> nodes(nodeIdx.size());
    std::vector<tg3_scene> scenes;
    const auto orderedNodes = entriesById(scene.nodes);
    for (const auto *entry : orderedNodes) {
        const auto &[id, node] = *entry;
        if (!nodeIdx.contains(id)) {
            continue;
        }
        auto &out = nodes.at(static_cast<std::size_t>(nodeIdx.at(id)));
        out = makeNode(node, meshFor(node), config, false);
        auto children = storage.array<int32_t>(node.children.size());
        for (auto child : node.children) {
            if (auto it = nodeIdx.find(child); it != nodeIdx.end()) {
                children[out.children_count++] = it->second;
            }
        }
        out.children = children.data();
        out.ext.extras = nodeExtras(node, storage);
    }

    if (config.gltf.multiScene) {
        for (const auto *entry : orderedNodes) {
            const auto &[id, node] = *entry;
            if (node.meshBindings.empty() || !nodeIdx.contains(id)) {
                continue;
            }
            auto &part = scenes.emplace_back();
            part.name = view(namePaths[id]);
            auto &root = storage.array<int32_t>(1).front();
            root = checkedSize<int32_t>(nodes.size());
            part.nodes = &root;
            part.nodes_count = 1;
            part.ext.extras = storage.extras(node.extras);
            const auto mesh = nodes.at(static_cast<std::size_t>(nodeIdx.at(id))).mesh;
            nodes.push_back(makeNode(node, mesh, config, true));
        }
    } else {
        auto &main = scenes.emplace_back();
        main.name = view("scene");
        if (nodeIdx.contains(scene.rootId)) {
            main.nodes = &nodeIdx.at(scene.rootId);
            main.nodes_count = 1;
        }
    }

    model.nodes = nodes.data();
    model.nodes_count = checkedSize<uint32_t>(nodes.size());
    model.meshes = meshes.data();
    model.meshes_count = checkedSize<uint32_t>(meshes.size());
    model.scenes = scenes.data();
    model.scenes_count = checkedSize<uint32_t>(scenes.size());
    model.default_scene = scenes.empty() ? -1 : 0;
    const bool binary = config.format == ExportConfig::Format::GLB ||
                        (config.format != ExportConfig::Format::GLTF && path.extension() == ".glb");
    writeModel(model, bytes, path, binary);
} catch (const std::exception &e) {
    throw Error{codes::kFatalExportWriteFailed,
                std::format("failed to write glTF to '{}': {}", path.string(), e.what()),
                path.string()};
}

} // namespace nodehammer::ir
