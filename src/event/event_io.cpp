#include "diagnostic_codes.hpp"
#include "event_input.hpp"
#include "event_json.hpp"
#include <array>
#include <nodehammer/event_io.hpp>
#include <utility>

namespace nodehammer {
namespace {
struct Reader {
    EventFormat format;
    EventReadResult (*decode)(std::string_view, EventReadOptions);
};

EventReadResult readJson(std::string_view input, std::string_view format,
                         std::optional<double> scale) {
    EventReadResult result;
    event_json::readEventFile(input, format, scale, result.events, result.diags,
                              event_json::EventCount::Map);
    return result;
}

constexpr Reader readers[] = {
    {{"phoenix", "Phoenix", ".json", true},
     [](std::string_view input, EventReadOptions options) {
         return readJson(input, "phoenix", options.energyToGeV);
     }},
    {{"edm4hep", "EDM4hep", ".json", false},
     [](std::string_view input, EventReadOptions) {
         return readJson(input, "edm4hep", std::nullopt);
     }},
    {{"jivexml", "JiveXML", ".xml", false},
     [](std::string_view input, EventReadOptions) { return fromJiveXml(input); }},
};
} // namespace

EventReadResult detail::readTextEvents(std::string_view input, std::string_view format,
                                       std::optional<double> energyScale) {
    if (format == "auto") {
        const auto start =
            input.find_first_not_of(" \r\n\t", input.starts_with("\xef\xbb\xbf") ? 3 : 0);
        if (start == std::string_view::npos || input[start] != '<') {
            return readJson(input, format, energyScale);
        }
        format = "jivexml";
    }
    if (energyScale && format != "phoenix") {
        throw Error(codes::kFatalCliUsage, "--event-energy-scale applies only to Phoenix JSON");
    }
    return fromEventData(input, format, {.energyToGeV = energyScale.value_or(1.)});
}

std::span<const EventFormat> eventReadFormats() noexcept {
    static constexpr auto formats = [] {
        std::array<EventFormat, std::size(readers)> result{};
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i] = readers[i].format;
        }
        return result;
    }();
    return formats;
}

EventReadResult fromEventData(std::string_view input, std::string_view format,
                              EventReadOptions options) {
    for (const auto &reader : readers) {
        if (reader.format.name == format) {
            if (!reader.format.configurableEnergy && options.energyToGeV != 1) {
                throw Error(codes::kFatalImportOptionsMismatch,
                            "Energy scaling is unsupported for this format", format);
            }
            return reader.decode(input, options);
        }
    }
    throw Error(codes::kFatalImportFormatUnknown, "Unknown event format", format);
}
} // namespace nodehammer
