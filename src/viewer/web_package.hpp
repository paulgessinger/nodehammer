#pragma once

#include <viewer/app_state.hpp>
#include <viewer/zip_working_set.hpp>
#include <web/publication.hpp>
#include <web/runtime_locator.hpp>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>

namespace nodehammer::viewer {

/// Snapshot a browser publication before the asynchronous fetch. Accept only
/// known runtime names. Give the recording a validated content-derived key so
/// a path or URL from the source cannot leak into the archive or sidecar.
class WebPackage {
  public:
    WebPackage(std::vector<std::byte> archive, bool lock, web::PublicationEvents events,
               std::optional<bool> recording_is_nhe, std::string title = {},
               std::string view_defaults = {})
        : lock_(lock), events_(std::move(events)), recording_is_nhe_(recording_is_nhe),
          title_(std::move(title)), view_defaults_(std::move(view_defaults)) {
        if (!archive.empty()) {
            archive_name_ = publishedArchiveName(archive);
            package_.writeEntry(archive_name_, std::move(archive));
        }
    }

    void add(std::string_view name, std::span<const std::byte> bytes) {
        if (name.empty()) {
            if (!recording_is_nhe_ || bytes.size() > (64u << 20)) {
                throw std::runtime_error("Unexpected or oversized recording");
            }
            events_.source = web::publicationFileName(bytes, *recording_is_nhe_, events_);
            name = events_.source;
        } else if (std::ranges::find(web::kRuntimeFiles, name) == std::end(web::kRuntimeFiles)) {
            throw std::runtime_error("Unknown runtime file");
        }
        package_.writeEntry(name, std::vector<std::byte>(bytes.begin(), bytes.end()));
    }

    [[nodiscard]] std::vector<std::byte> finish() {
        if (recording_is_nhe_ && events_.source.empty()) {
            throw std::runtime_error("Recording missing from package");
        }
        for (const auto file : web::kRuntimeFiles) {
            if (!package_.contains(file)) {
                throw std::runtime_error("Cannot publish without " + std::string(file));
            }
        }
        const auto sidecar =
            web::publicationManifest(archive_name_, lock_, events_, title_, view_defaults_);
        if (sidecar.empty()) {
            throw std::runtime_error("Choose a project or a recording");
        }
        const auto bytes = std::as_bytes(std::span{sidecar});
        package_.writeEntry("nh_manifest.json", std::vector<std::byte>(bytes.begin(), bytes.end()));
        return package_.serialize();
    }

  private:
    ZipWorkingSet package_ = ZipWorkingSet::create();
    std::string archive_name_;
    bool lock_;
    web::PublicationEvents events_;
    std::optional<bool> recording_is_nhe_;
    std::string title_;
    std::string view_defaults_;
};

} // namespace nodehammer::viewer
