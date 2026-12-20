#include <ir/fb/semantic/exporter.hpp>

#include <diagnostic_codes.hpp>
#include <ir/semantic/flatbuffer.hpp>

#include <format>

namespace nodehammer::ir {

std::string_view SemanticFlatbufferExporter::formatName() const noexcept { return "nhb"; }

std::vector<std::string> SemanticFlatbufferExporter::supportedExtensions() const {
    return {"nhb", "nhb.zst"};
}

void SemanticFlatbufferExporter::write(const semantic::Scene &scene,
                                       const std::filesystem::path &path,
                                       const SemanticExportConfig &config) const {
    try {
        semantic::writeFlatbuffer(scene, path, config.compressionLevel);
    } catch (const Error &) {
        throw;
    } catch (const std::exception &ex) {
        throw Error{codes::kFatalExportWriteFailed,
                    std::format("failed to write FlatBuffer '{}': {}", path.string(), ex.what()),
                    path.string()};
    }
}

} // namespace nodehammer::ir
