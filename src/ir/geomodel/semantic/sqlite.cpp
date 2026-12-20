#include <GeoModelDBManager/GMDBManager.h>
#include <GeoModelRead/ReadGeoModel.h>
#include <diagnostic_codes.hpp>
#include <ir/geomodel/semantic/importer.hpp>

#include <fstream>
#include <memory>
#include <stdexcept>

namespace nodehammer::ir {

std::span<const ImporterOptionSpec> GeoModelImporter::optionSpecs() const {
    static const ImporterOptionSpec specs[] = {
        {"geomodel.allowOpaqueShapes", false, "--geomodel-allow-opaque-shapes",
         "Preserve opaque GeoModel shapes with warnings; these shapes cannot be rendered"}};
    return specs;
}

void GeoModelImporter::configure(const ImporterOptions &options) {
    auto it = options.find("geomodel.allowOpaqueShapes");
    options_.allowOpaqueShapes = it != options.end() && std::get<bool>(it->second);
}

ImportResult GeoModelImporter::import(const std::filesystem::path &path) const {
    if (!std::filesystem::is_regular_file(path)) {
        throw Error{codes::kFatalImportFileNotFound, "GeoModel database does not exist",
                    path.string()};
    }
    try {
        std::ifstream input(path, std::ios::binary);
        char header[16]{};
        input.read(header, 16);
        if (!input || std::string_view(header, 16) != std::string_view("SQLite format 3\0", 16)) {
            throw std::runtime_error("not a SQLite database");
        }
        auto db = std::make_shared<GMDBManager>(path.string());
        if (!db->checkIsDBOpen()) {
            throw std::runtime_error("cannot open GeoModel database");
        }
        if (!db->checkTableFromDB("RootVolume") || !db->checkTableFromDB("GeoNodesTypes")) {
            throw std::runtime_error("SQLite database is not a GeoModel geometry");
        }
        GeoModelIO::ReadGeoModel reader(db);
        auto root = reader.buildGeoModel();
        if (!root) {
            throw std::runtime_error("GeoModel database has no world volume");
        }
        return importGeoModel(*root, path.string(), options_);
    } catch (const std::bad_alloc &) {
        throw;
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        throw Error{codes::kFatalGeoModelRead, e.what(), path.string()};
    }
}

} // namespace nodehammer::ir
