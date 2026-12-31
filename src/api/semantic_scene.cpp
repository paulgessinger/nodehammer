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

#include <algorithm>
#include <exception>
#include <utility>

namespace nodehammer {

SemanticScene withDetectorCatalog(const SemanticScene &handle, DetectorCatalog catalog) {
    const auto &source = api::sceneOrThrow(handle, "withDetectorCatalog");
    try {
        auto scene = source;
        if (catalog.elements.empty()) {
            scene.detector.reset();
        } else {
            auto &detector = scene.detector.emplace();
            detector.worldUnitsPerMillimeter = catalog.worldUnitsPerMillimeter;
            detector.alignment = std::move(catalog.alignment);
            detector.idSpecs = std::move(catalog.idSpecs);
            for (auto &row : catalog.elements) {
                detector.readouts[std::move(row.readout)].push_back({row.id, row.ordinal});
            }
            for (auto &[name, entries] : detector.readouts) {
                std::ranges::sort(entries, {}, &ir::semantic::DetectorAnnotations::Entry::id);
            }
        }
        // Creating a handle also validates all bindings against the graph.
        return api::asHandle(std::move(scene));
    } catch (const std::exception &e) {
        api::rethrowAsError(e, codes::kFatalExportWriteFailed, "withDetectorCatalog");
    }
}

DetectorCatalog detectorCatalog(const SemanticScene &handle) {
    const auto &detector = api::sceneOrThrow(handle, "detectorCatalog").detector;
    DetectorCatalog catalog;
    if (detector) {
        catalog.worldUnitsPerMillimeter = detector->worldUnitsPerMillimeter;
        catalog.alignment = detector->alignment;
        catalog.idSpecs = detector->idSpecs;
        for (const auto &[name, entries] : detector->readouts) {
            for (const auto &entry : entries) {
                catalog.elements.push_back({name, entry.id, entry.ordinal});
            }
        }
    }
    return catalog;
}

std::string detectorRevision(std::span<const std::byte> nhb) {
    const auto decoded = fromNhb(nhb);
    const auto &detector = decoded.scene.impl().scene.detector;
    if (!detector) {
        throw Error{codes::kFatalImportFormatUnknown, "NHB has no detector catalog"};
    }
    return detector->revision;
}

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
SemanticResult fromDD4hep(dd4hep::Detector &detector, DD4hepOptions options) {
    try {
        auto result = ir::semantic::importDD4hep(detector, {}, options);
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
