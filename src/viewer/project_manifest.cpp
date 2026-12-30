#include <viewer/project_manifest.hpp>

#include <toml++/toml.hpp>

#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace nodehammer::viewer {
namespace {

toml::table parseTable(std::span<const std::byte> bytes) {
    return toml::parse(
        std::string_view{reinterpret_cast<const char *>(bytes.data()), bytes.size()});
}

// toml++ counts Unicode code points, starting after any UTF-8 byte order mark.
std::size_t manifestOffset(std::string_view text, toml::source_position target) {
    toml::source_position pos{1, 1};
    std::size_t offset = text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
    while (offset < text.size() && pos != target) {
        if (text[offset] == '\n') {
            ++pos.line;
            pos.column = 1;
        } else {
            ++pos.column;
        }
        do {
            ++offset;
        } while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80);
    }
    if (pos != target) {
        throw std::runtime_error("Invalid project manifest source position");
    }
    return offset;
}

// Locate each key in the current text so either edit can add a missing value.
// Keep the original comments, view and unrecognised keys byte for byte.
bool patchSetting(std::string &text, std::string_view section, std::string_view key,
                  const toml::node *replacement) {
    const auto root = toml::parse(text);
    const auto *table = root[section].as_table();
    const auto *value = root[section][key].node();
    if (!replacement) {
        if (!value) {
            return true;
        }
        if (!table || table->is_inline() || !value->is_value()) {
            return false;
        }
        const auto start = manifestOffset(text, table->find(key)->first.source().begin);
        text.erase(start, manifestOffset(text, value->source().end) - start);
        return true;
    }

    std::ostringstream quoted;
    quoted << toml::toml_formatter{*replacement};
    if (value) {
        if (!value->is_value()) {
            return false;
        }
        if (!value->is_string() || !replacement->is_string() ||
            value->as_string()->get() != replacement->as_string()->get()) {
            const auto &source = value->source();
            const auto start = manifestOffset(text, source.begin);
            text.replace(start, manifestOffset(text, source.end) - start, quoted.str());
        }
        return true;
    }

    const std::string line = std::string{key} + " = " + quoted.str();
    const std::string newline = text.contains("\r\n") ? "\r\n" : "\n";
    if (!table) {
        text += newline + "[" + std::string{section} + "]" + newline + line + newline;
    } else {
        const auto start = manifestOffset(text, table->source().begin);
        if (table->is_inline()) {
            text.insert(start + 1, line + (table->empty() ? "" : ", "));
        } else if (text.at(start) == '[') {
            const auto next = text.find('\n', start);
            if (next == std::string::npos) {
                text += newline + line + newline;
            } else {
                text.insert(next + 1, line + newline);
            }
        } else {
            // A dotted key such as project.config implicitly creates the table.
            text.insert(start, std::string{section} + "." + line + newline);
        }
    }
    return true;
}

bool validScale(double scale) {
    return std::isfinite(scale) && scale >= std::numeric_limits<float>::min() &&
           scale <= std::numeric_limits<float>::max();
}

void writeScale(toml::table &root, const ProjectManifest &settings) {
    auto *project = root["project"].as_table();
    if (!project) {
        throw std::runtime_error("Missing [project] in nodehammer.toml");
    }
    if (settings.world_scale) {
        if (!validScale(*settings.world_scale)) {
            throw std::invalid_argument("Invalid detector scale");
        }
        project->insert_or_assign("world_scale", static_cast<double>(*settings.world_scale));
    } else {
        project->erase("world_scale");
    }
}

void writeSource(toml::table &root, const ProjectManifest &settings) {
    if (!settings.event_source.empty()) {
        if (!validEventMember(settings.event_source) ||
            !std::in_range<std::int64_t>(settings.initial_index)) {
            throw std::invalid_argument("Invalid project event source or index");
        }
        root.insert("events", toml::table{});
        auto *events = root["events"].as_table();
        if (!events) {
            throw std::runtime_error("Invalid [events] table in nodehammer.toml");
        }
        events->insert_or_assign("source", settings.event_source);
        events->insert_or_assign("initial_index",
                                 static_cast<std::int64_t>(settings.initial_index));
    } else if (auto *events = root["events"].as_table()) {
        events->erase("source");
        events->erase("initial_index");
    } else {
        root.erase("events");
    }
}

} // namespace

bool editProjectRoots(std::string &text, std::string_view config, std::string_view geometry) {
    try {
        const auto root = toml::parse(text);
        const auto project = root["project"];
        if (!project.is_table() && (project || !root["view"].is_table())) {
            return false;
        }
        if ((project["config"] && !project["config"].is_string()) ||
            (project["geometry"] && !project["geometry"].is_string())) {
            return false;
        }
        const toml::value configKey{std::string{config}};
        const toml::value geometryKey{std::string{geometry}};
        return patchSetting(text, "project", "config", &configKey) &&
               patchSetting(text, "project", "geometry", &geometryKey);
    } catch (const toml::parse_error &) {
        return false;
    }
}

bool validEventMember(std::string_view key) {
    if (key.find_first_of("\\:") != std::string_view::npos ||
        key.find('\0') != std::string_view::npos) {
        return false;
    }
    for (;;) {
        const auto slash = key.find('/');
        const auto segment = key.substr(0, slash);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        if (slash == std::string_view::npos) {
            return true;
        }
        key.remove_prefix(slash + 1);
    }
}

std::optional<ProjectManifest> parseProjectManifest(std::span<const std::byte> toml_bytes) {
    try {
        const auto tbl = parseTable(toml_bytes);
        const auto proj = tbl["project"];
        ProjectManifest m;
        m.config_key = proj["config"].value_or(std::string{});
        m.geometry_key = proj["geometry"].value_or(std::string{});
        if (m.config_key.empty() || m.geometry_key.empty()) {
            return std::nullopt;
        }
        if (const auto scale = proj["world_scale"]) {
            const double value = scale.value_or(0.0);
            if (scale.is_number() && validScale(value)) {
                m.world_scale = static_cast<float>(value);
            } else {
                m.event_error = "Invalid project.world_scale in nodehammer.toml";
            }
        }
        if (const auto events = tbl["events"]; events && !events.is_table()) {
            m.event_error = "Invalid [events] table in nodehammer.toml";
        } else if (events["source"] || events["initial_index"]) {
            auto source = events["source"].value_or(std::string{});
            const auto index = events["initial_index"];
            if (!validEventMember(source)) {
                m.event_error = "Expected an archive member in events.source";
            } else if (index && (!index.is_integer() || !index.value<std::size_t>())) {
                m.event_error = "Invalid events.initial_index in nodehammer.toml";
            } else {
                m.event_source = std::move(source);
                m.initial_index = index.value_or(std::size_t{});
            }
        }
        return m;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

std::string editProjectManifest(std::span<const std::byte> bytes, const ProjectManifest &settings,
                                ProjectSetting field) {
    auto root = parseTable(bytes);
    if (field == ProjectSetting::DetectorScale) {
        writeScale(root, settings);
    } else {
        writeSource(root, settings);
    }
    // Verify the edited syntax against the intended TOML tree. For complex
    // shapes such as removing an inline key, let toml++ format that tree.
    std::string text{reinterpret_cast<const char *>(bytes.data()), bytes.size()};
    try {
        const auto patch = [&](std::string_view section, std::string_view key) {
            return patchSetting(text, section, key, root[section][key].node());
        };
        const bool changed = field == ProjectSetting::DetectorScale
                                 ? patch("project", "world_scale")
                                 : patch("events", "initial_index") && patch("events", "source");
        if (changed && toml::parse(text) == root) {
            return text;
        }
    } catch (const toml::parse_error &) {
        // A dotted key can implicitly define the table that owns it.
    }
    std::ostringstream out;
    out << root << '\n';
    return out.str();
}

std::string serializeProjectManifest(const ProjectManifest &manifest) {
    toml::table project;
    project.insert("config", manifest.config_key);
    project.insert("geometry", manifest.geometry_key);
    toml::table root;
    root.insert("project", std::move(project));
    writeScale(root, manifest);
    writeSource(root, manifest);
    std::ostringstream out;
    out << "# Project manifest — names the entry config and geometry so this\n"
           "# archive builds on open. See ProjectManifest.\n"
        << root << '\n';
    return out.str();
}

} // namespace nodehammer::viewer
