#include <viewer/archive_export.hpp>

#include <config/config_loader.hpp>
#include <lua/lua_config.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/project_manifest.hpp>

#include <algorithm>
#include <deque>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef __EMSCRIPTEN__
#include <detail/file_io.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <system_error>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif
#endif

namespace nodehammer::viewer {

namespace {

/// Case-insensitive suffix test (matches the BuildSession include gate).
bool hasExtCi(std::string_view key, std::string_view ext) {
    if (key.size() < ext.size()) {
        return false;
    }
    for (std::size_t i = 0; i < ext.size(); ++i) {
        char a = key[key.size() - ext.size() + i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (a != ext[i]) {
            return false;
        }
    }
    return true;
}

bool isTomlKey(std::string_view key) { return hasExtCi(key, ".toml"); }
bool isLuaKey(std::string_view key) { return hasExtCi(key, ".lua"); }

/// Resolve `key` and, on Ready, copy its bytes into `ws` under the same key.
/// Returns the resolved bytes for further inspection (include peek), or nullopt
/// when the key did not resolve Ready (appending it to `skipped`).
std::optional<ByteBuffer> takeInto(const ProjectFs &fs, ZipWorkingSet &ws, const std::string &key,
                                   std::vector<std::string> *skipped) {
    auto r = fs.resolve(key);
    if (r.status != ResolveStatus::Ready) {
        if (skipped != nullptr) {
            skipped->push_back(key);
        }
        return std::nullopt;
    }
    const auto sp = r.file.bytes.span();
    ws.writeEntry(key, std::vector<std::byte>(sp.begin(), sp.end()));
    return r.file.bytes;
}

/// Whole-working-set walk for bounded/listable backends: recurse the listing and
/// pull every file leaf into `ws`.
void collectListing(const ProjectFs &fs, ZipWorkingSet &ws, std::vector<std::string> *skipped) {
    // Copy each directory's child keys before recursing: list() spans are only
    // valid until the next generation() bump, and independent-directory spans may
    // share storage in some backends.
    std::deque<std::string> dirs;
    dirs.emplace_back(); // root
    while (!dirs.empty()) {
        const std::string dir = std::move(dirs.front());
        dirs.pop_front();

        std::vector<std::pair<std::string, bool>> children; // (key, is_directory)
        for (const auto &node : fs.list(dir)) {
            children.emplace_back(node.key, node.is_directory);
        }
        for (auto &[key, is_dir] : children) {
            if (is_dir) {
                dirs.push_back(std::move(key));
            } else {
                takeInto(fs, ws, key, skipped);
            }
        }
    }
}

/// Build-closure walk for incomplete backends (filesystem): the root config, its
/// transitive includes, and the geometry blob — nothing else from the tree.
void collectClosure(const ProjectFs &fs, ZipWorkingSet &ws, std::string_view config_key,
                    std::string_view geometry_key, std::vector<std::string> *skipped) {
    std::unordered_set<std::string> seen;
    std::deque<std::string> queue;
    if (!config_key.empty() && seen.insert(std::string{config_key}).second) {
        queue.emplace_back(config_key);
    }
    while (!queue.empty()) {
        const std::string key = std::move(queue.front());
        queue.pop_front();
        auto bytes = takeInto(fs, ws, key, skipped);
        if (!bytes) {
            continue;
        }
        if (isTomlKey(key)) {
            for (const auto &rel : config::ConfigLoader::peekIncludesFromBytes(bytes->span())) {
                auto abs = config::ConfigLoader::resolveIncludeKey(key, rel);
                if (seen.insert(abs).second) {
                    queue.push_back(std::move(abs));
                }
            }
        } else if (isLuaKey(key)) {
            // A script's include set is computed, so there is nothing to peek
            // at: the closure is discovered by running it. The fetcher both
            // serves each fragment and packs it, so what ends up in the archive
            // is exactly what the script reached for — no more (a fragment the
            // script never took would be dead weight) and no less (a missing one
            // would make the archive unopenable).
            //
            // Diagnostics are ignored on purpose. A script that fails to
            // evaluate still had a reason to ask for the files it asked for, and
            // packing them is what lets the user open the archive somewhere else
            // and fix it. Reporting the failure is the build's job, not the
            // exporter's.
            std::unordered_map<std::string, ByteBuffer> pinned;
            auto fetcher = [&](std::string_view k) -> std::optional<std::span<const std::byte>> {
                const std::string sub{k};
                if (const auto it = pinned.find(sub); it != pinned.end()) {
                    return it->second.span();
                }
                auto taken = takeInto(fs, ws, sub, skipped);
                if (!taken) {
                    return std::nullopt;
                }
                auto [ins, _] = pinned.emplace(sub, std::move(*taken));
                return ins->second.span();
            };
            const auto sp = bytes->span();
            (void)lua::evalLuaConfig(
                std::string_view{reinterpret_cast<const char *>(sp.data()), sp.size()}, key,
                fetcher);
        }
    }
    // Geometry is a single self-contained blob — no include expansion.
    if (!geometry_key.empty() && seen.insert(std::string{geometry_key}).second) {
        takeInto(fs, ws, std::string{geometry_key}, skipped);
    }
}

void stampRoots(ZipWorkingSet &ws, std::string_view config_key, std::string_view geometry_key,
                std::optional<float> scale = {}) {
    if (!config_key.empty() && !geometry_key.empty()) {
        const auto toml = serializeProjectManifest(
            ProjectManifest{std::string{config_key}, std::string{geometry_key}, scale});
        const auto *bytes = reinterpret_cast<const std::byte *>(toml.data());
        ws.writeEntry(kProjectManifestKey, std::vector<std::byte>(bytes, bytes + toml.size()));
    }
}

bool refreshLooseRoots(ZipWorkingSet &ws, std::string_view config_key,
                       std::string_view geometry_key) {
    if (config_key.empty() || geometry_key.empty()) {
        return true;
    }
    const auto file = ws.read(kProjectManifestKey);
    if (!file) {
        stampRoots(ws, config_key, geometry_key);
        return true;
    }
    if (config_key == kProjectManifestKey || geometry_key == kProjectManifestKey) {
        return false;
    }
    const auto bytes = file->span();
    std::string text{reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    if (!editProjectRoots(text, config_key, geometry_key)) {
        return false;
    }
    const auto updated = std::as_bytes(std::span{text});
    const auto roots = parseProjectManifest(updated);
    if (!roots || roots->config_key != config_key || roots->geometry_key != geometry_key) {
        return false;
    }
    ws.writeEntry(kProjectManifestKey, std::vector<std::byte>(updated.begin(), updated.end()));
    return true;
}

} // namespace

ZipWorkingSet buildLooseArchive(const ProjectFs &bag, std::string_view config_key,
                                std::string_view geometry_key, bool *roots_omitted) {
    auto ws = ZipWorkingSet::create();
    for (const auto &file : bag.progress()) {
        if (!takeInto(bag, ws, file.url, nullptr)) {
            throw std::runtime_error("could not read " + file.url);
        }
    }
    const bool saved = refreshLooseRoots(ws, config_key, geometry_key);
    if (roots_omitted) {
        *roots_omitted = !saved;
    }
    return ws;
}

std::optional<float> folderDetectorScale(const ProjectFs &fs, std::string_view config_key,
                                         std::string_view geometry_key, bool *events_omitted) {
    const auto file = fs.resolve(kProjectManifestKey);
    if (file.status == ResolveStatus::Ready) {
        const auto manifest = parseProjectManifest(file.file.bytes.span());
        if (manifest && manifest->config_key == config_key &&
            manifest->geometry_key == geometry_key) {
            if (events_omitted) {
                *events_omitted = !manifest->event_source.empty();
            }
            return manifest->world_scale;
        }
    }
    return std::nullopt;
}

ZipWorkingSet buildArchiveWorkingSet(const ProjectFs &fs, std::string_view config_key,
                                     std::string_view geometry_key,
                                     std::vector<std::string> *skipped, bool *events_omitted) {
    ZipWorkingSet ws = ZipWorkingSet::create();
    if (events_omitted) {
        *events_omitted = false;
    }
    if (fs.listingIsComplete()) {
        collectListing(fs, ws, skipped);
    } else {
        collectClosure(fs, ws, config_key, geometry_key, skipped);
        if (!config_key.empty() && !geometry_key.empty()) {
            stampRoots(ws, config_key, geometry_key,
                       folderDetectorScale(fs, config_key, geometry_key, events_omitted));
            return ws;
        }
    }

    // Stamp the roots into the archive so it is self-describing, the way
    // `scripts/make_nhproj.py` already does. Without this every byte is present
    // but nothing names the entry points, so the archive opens blank and waits
    // for someone to pick a config out of the tree — it knows what it contains,
    // just not what to build.
    //
    // On a complete backend update only the roots, preserving a bundled
    // example, detector scale and the original view.
    if (!refreshLooseRoots(ws, config_key, geometry_key)) {
        stampRoots(ws, config_key, geometry_key);
    }
    return ws;
}

#ifndef __EMSCRIPTEN__

bool writeBytesAtomic(const std::filesystem::path &target, std::span<const std::byte> bytes,
                      std::string &err, const std::filesystem::path &staging_dir) {
    namespace fs = std::filesystem;
    const auto parent = target.has_parent_path() ? target.parent_path() : fs::path{"."};
    const auto &staging = staging_dir.empty() ? parent : staging_dir;
    // Own the temporary name exclusively. A fixed sibling like "a.nhtmp" could
    // itself be a user file or belong to an overlapping save.
    static std::atomic_uint64_t sequence{0};
    const auto unique =
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
        std::to_string(sequence++);
    const auto scratch = staging / (".nodehammer-save-" + unique);
    std::error_code ec;
    if (!fs::create_directory(scratch, ec)) {
        err = ec ? ec.message() : "temporary save directory already exists";
        return false;
    }
    const auto tmp = scratch / "payload";
    try {
        detail::file_io::writeFile(tmp, bytes);
#if !defined(_WIN32)
        const int fd = ::open(tmp.c_str(), O_RDONLY);
        if (fd < 0 || ::fsync(fd) != 0) {
            ec = std::error_code(errno, std::generic_category());
        }
        if (fd >= 0) {
            ::close(fd);
        }
#endif
        if (!ec) {
            // rename replaces a regular file. Never unlink the destination to
            // work around an error: that would destroy the last good copy.
            fs::rename(tmp, target, ec);
        }
    } catch (const std::exception &e) {
        err = e.what();
        fs::remove(tmp, ec);
        fs::remove(scratch, ec);
        return false;
    }
    std::error_code ignored;
    fs::remove(tmp, ignored);
    fs::remove(scratch, ignored);
    if (ec) {
        err = ec.message();
        return false;
    }
#if !defined(_WIN32)
    if (int dfd = ::open(parent.c_str(), O_RDONLY); dfd >= 0) {
        ::fsync(dfd);
        ::close(dfd);
    }
#endif
    return true;
}

#endif // __EMSCRIPTEN__

} // namespace nodehammer::viewer
