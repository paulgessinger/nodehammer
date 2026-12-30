#pragma once

#include <nodehammer/event_io.hpp>

#include <algorithm>
#include <filesystem>
#include <span>
#include <string_view>

namespace nodehammer::viewer {

inline bool eventFileExtension(std::string_view key, std::string_view extension) {
    return key.size() >= extension.size() &&
           std::ranges::equal(
               key.substr(key.size() - extension.size()), extension,
               [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a + 'a' - 'A' : a) == b; });
}

/// JSON and XML also occur as ordinary project files. Ask about ambiguous drops
/// before reading a recording into the project or its recovery store.
inline bool possibleEventFile(std::string_view key) {
    return eventFileExtension(key, ".nhe") ||
           std::ranges::any_of(eventReadFormats(), [&](const auto &format) {
               return eventFileExtension(key, format.extension);
           });
}

inline bool isProjectArchive(std::string_view name) { return eventFileExtension(name, ".nhproj"); }

/// A nested archive may contain recordings even when none are listed in the
/// outer manifest. Include legacy nested archives in the save disclosure.
inline bool mayContainEvents(std::string_view key) {
    return isProjectArchive(key) || possibleEventFile(key);
}

#ifndef __EMSCRIPTEN__
/// Process a dropped detector before its event prompts in either drop order.
/// Multiple archives have no unambiguous target for the remaining files.
inline bool orderProjectDrop(std::span<std::filesystem::path> paths) {
    const auto archive = [](const auto &p) { return isProjectArchive(p.filename().string()); };
    const auto first = std::ranges::find_if(paths, archive);
    if (first == paths.end()) {
        return true;
    }
    if (std::any_of(first + 1, paths.end(), archive)) {
        return false;
    }
    std::rotate(paths.begin(), first, first + 1);
    return true;
}
#endif

} // namespace nodehammer::viewer
