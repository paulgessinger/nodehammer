#include <nodehammer/nhb.hpp>
#if NH_WITH_GEOMODEL
#include <nodehammer/geomodel.hpp>
#endif
#if NH_WITH_TGEO
#include <nodehammer/tgeo.hpp>
#endif
#if NH_WITH_DD4HEP
#include <nodehammer/dd4hep.hpp>
#endif
// Geometry ingestion and NHB I/O without format registries.

#include <api/handles_semantic.hpp>

#include <detail/zstd_io.hpp>
#include <diagnostic_codes.hpp>
#include <ir/fb/semantic/exporter.hpp>
#include <ir/fb/semantic/importer.hpp>
#include <ir/semantic/flatbuffer.hpp>

#if NH_WITH_GEOMODEL
#include <ir/geomodel/semantic/importer.hpp>
#endif

#if NH_WITH_TGEO
#include <ir/tgeo/semantic/importer.hpp>
#include <ir/tgeo/semantic/shared_importer.hpp>
#endif

#if NH_WITH_DD4HEP
#include <ir/dd4hep/semantic/importer.hpp>
#include <ir/dd4hep/semantic/shared_importer.hpp>
#endif

#include <exception>
#include <utility>

namespace nodehammer {

#if NH_WITH_GEOMODEL
SemanticResult fromGeoModel(const GeoVPhysVol &root, GeoModelOptions options) {
    try {
        return api::asHandle(ir::importGeoModel(root, "<geomodel>", options));
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalGeoModelRead, "<geomodel>");
    }
}
#endif

#if NH_WITH_TGEO
SemanticResult fromTGeo(TGeoManager &manager) {
    try {
        auto result = ir::semantic::importTGeo(&manager);
        return api::asHandle(std::move(result));
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalTgeoOpenFailed);
    }
}
#endif

#if NH_WITH_DD4HEP
SemanticResult fromDD4hep(dd4hep::Detector &detector) {
    try {
        auto result = ir::semantic::importDD4hep(detector);
        diagnostics::throwIfErrors(result.diags, "fromDD4hep");
        return api::asHandle(std::move(result));
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalTgeoOpenFailed);
    }
}
#endif

SemanticResult readNhb(const std::filesystem::path &path) {
    return api::asHandle(ir::FlatBufferImporter{}.import(path));
}

void writeNhb(const SemanticScene &handle, const std::filesystem::path &path,
              int compressionLevel) {
    const auto &scene = api::sceneOrThrow(handle, "writeNhb");
    ir::SemanticFlatbufferExporter{}.write(scene, path, {compressionLevel});
}

SemanticResult fromNhb(std::span<const std::byte> nhb) {
    try {
        return api::asHandle(ir::FlatBufferImporter::importFromBytes("<memory>.nhb", nhb));
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalImportFileNotFound, "<memory>.nhb");
    }
}

std::vector<std::byte> toNhb(const SemanticScene &handle) {
    const auto &scene = api::sceneOrThrow(handle, "toNhb");
    try {
        return ir::semantic::sceneToBytes(scene);
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalExportWriteFailed);
    }
}

std::vector<std::byte> toNhbZstd(const SemanticScene &handle, int compressionLevel) {
    const auto &scene = api::sceneOrThrow(handle, "toNhbZstd");
    try {
        return detail::zstd_io::compress(ir::semantic::sceneToBytes(scene), compressionLevel);
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalExportWriteFailed);
    }
}

bool SemanticScene::valid() const noexcept { return impl_ != nullptr; }

// The observers are members, so they read the state rather than going through
// a helper to ask whether there is any: `api::sceneOrThrow` is for the verbs, which
// are not members and have a caller to name.

std::size_t SemanticScene::nodeCount() const noexcept {
    return impl_ ? static_cast<std::size_t>(impl_->occurrenceCount) : 0;
}

std::size_t SemanticScene::logVolCount() const noexcept {
    return impl_ ? impl_->scene.logVols.size() : 0;
}

std::size_t SemanticScene::shapeCount() const noexcept {
    return impl_ ? impl_->scene.shapes.size() : 0;
}

std::size_t SemanticScene::materialCount() const noexcept {
    return impl_ ? impl_->scene.materials.size() : 0;
}

} // namespace nodehammer
