#pragma once

#include "diagnostic_codes.hpp"
#include "event_data.hpp"
#include <nlohmann/json.hpp>
#include <nodehammer/diagnostics.hpp>

#include <cmath>
#include <functional>

namespace nodehammer::event_json {

// Insertion order matters both for the event selector and for named collections.
using Json = nlohmann::ordered_json;

struct Context {
    std::string_view code;
    std::string path;

    [[noreturn]] void fail(std::string_view message) const { throw Error(code, message, path); }

    double finite(double value) const {
        if (!std::isfinite(value)) {
            fail("Expected a finite number");
        }
        return value;
    }

    void object(const Json &value) const {
        if (!value.is_object()) {
            fail("Expected an object");
        }
    }

    void array(const Json &value) const {
        if (!value.is_array()) {
            fail("Expected an array");
        }
    }
};

struct ReadContext : Context {
    DiagnosticList &diags;

    // Decorations use the SDK's own values, including exact signed and unsigned
    // integers. They never contain a second copy of the typed payload.
    EventValue attribute(const Json &v) const {
        if (v.is_object()) {
            return {attributes(v)};
        }
        if (v.is_array()) {
            EventValue::Array result;
            result.reserve(v.size());
            for (const auto &item : v) {
                result.push_back(attribute(item));
            }
            return {std::move(result)};
        }
        if (v.is_string()) {
            return {v.get<std::string>()};
        }
        if (v.is_boolean()) {
            return {v.get<bool>()};
        }
        if (v.is_number_unsigned()) {
            return {v.get<std::uint64_t>()};
        }
        if (v.is_number_integer()) {
            return {v.get<std::int64_t>()};
        }
        if (v.is_number_float()) {
            return {v.get<double>()};
        }
        return {nullptr};
    }

    EventAttributes attributes(const Json &j) const {
        EventAttributes result;
        result.reserve(j.size());
        for (const auto &[key, value] : j.items()) {
            result.emplace_back(key, attribute(value));
        }
        return result;
    }

    Json take(Json &j, const char *key) const {
        auto it = j.find(key);
        if (it == j.end()) {
            fail(std::string("Missing '") + key + "'");
        }
        auto result = std::move(*it);
        j.erase(it);
        return result;
    }

    double number(const Json &v, double scale = 1) const {
        if (!v.is_number()) {
            fail("Expected a number");
        }
        return finite(v.get<double>() * scale);
    }

    // Some JSON producers encode non-finite measurements as null. Keep
    // required fields, individual coordinates and identifiers strict.
    bool hasValue(Json &j, const char *key) const {
        auto it = j.find(key);
        if (it == j.end()) {
            return false;
        }
        if (!it->is_null()) {
            return true;
        }
        j.erase(it);
        diags.warn(codes::kWarnNullEventValue, std::string("Ignoring null '") + key + "'", path);
        return false;
    }

    std::optional<double> optional(Json &j, const char *key, double scale = 1) const {
        if (!hasValue(j, key)) {
            return {};
        }
        return number(take(j, key), scale);
    }

    std::optional<std::string> id(Json &j, const char *key) const {
        if (!j.contains(key)) {
            return {};
        }
        auto v = take(j, key);
        if (v.is_string()) {
            return v.get<std::string>();
        }
        if (v.is_number_integer()) {
            return v.dump();
        }
        fail(std::string("Expected an integer or string for '") + key + "'");
    }
};

using ReadEvent = std::function<void(Json &, detail::EventData &)>;
void readEventMap(std::string_view input, Context &context, std::vector<EventScene> &events,
                  const ReadEvent &readEvent);

// Only complete signatures can contradict an explicit format. An incomplete
// envelope may be legal metadata in the other format.
enum class Signature { None, Incomplete, Complete };
Signature probePhoenixGroup(std::string_view name, const Json &value);
Signature probeEdm4hepCollection(std::string_view name, const Json &value);
void readPhoenixEvent(Json &j, detail::EventData &scene, DiagnosticList &diags, double energyScale);
void readEdm4hepEvent(Json &j, detail::EventData &scene, DiagnosticList &diags);
enum class EventCount { Map, Single };
void readEventFile(std::string_view input, std::string_view format,
                   std::optional<double> energyScale, std::vector<EventScene> &events,
                   DiagnosticList &diags, EventCount count);

} // namespace nodehammer::event_json
