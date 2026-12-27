#include "cli_common.hpp"
#include "run_internal.hpp"

#include <detail/file_io.hpp>
#include <detail/write_new_file.hpp>
#include <event/event_input.hpp>
#include <nodehammer/event_io.hpp>
#include <nodehammer/event_recording.hpp>

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <filesystem>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nodehammer::cli::detail {
namespace {

namespace fs = std::filesystem;
namespace files = nodehammer::detail::file_io;

std::string_view recoveryReason(EventRecovery::Stop reason) {
    using Stop = EventRecovery::Stop;
    switch (reason) {
    case Stop::EndOfFile:
        return "end of file";
    case Stop::Index:
        return "start of index";
    case Stop::PartialHeader:
        return "incomplete header";
    case Stop::PartialPayload:
        return "incomplete payload";
    }
    return "unknown";
}

std::vector<EventScene> readEvents(const fs::path &input, std::string_view format,
                                   std::optional<double> scale) {
    std::vector<std::byte> bytes;
    try {
        bytes = files::readFile(input);
    } catch (const std::exception &e) {
        throw Error{codes::kFatalCliFileOpen, e.what(), input.string()};
    }
    auto result = nodehammer::detail::readTextEvents(
        {reinterpret_cast<const char *>(bytes.data()), bytes.size()}, format, scale);
    if (!result.diags.empty() && !result.diags.hasErrors()) {
        std::println(stderr, "events pack: reading {}", input.string());
    }
    reportOrThrow(result.diags, "events pack");
    return std::move(result.events);
}

void listEvents(const EventRecording &recording) {
    // Stream the index to stdout without building another copy of a large
    // table. No event payload is fetched by this command.
    std::print(R"({{"schema":1,"events":[)");
    std::size_t index = 0;
    for (const auto &entry : recording.index()) {
        using Json = nlohmann::json;
        const Json row{
            {"index", index},
            {"key", entry.key},
            {"runNumber", entry.runNumber ? Json(*entry.runNumber) : Json(nullptr)},
            {"eventNumber", entry.eventNumber ? Json(*entry.eventNumber) : Json(nullptr)},
            {"offset", entry.offset},
            {"length", entry.length}};
        std::print("{}{}", index == 0 ? "" : ",", row.dump());
        ++index;
    }
    std::println("]}}");
}

} // namespace

void registerCmdEvents(CLI::App &app, const CliOptions &options) {
    const Narrator say{options};
    auto *events = app.add_subcommand("events", "Create and inspect indexed NHE event recordings");
    events->require_subcommand(1, 1);
    auto *pack = events->add_subcommand("pack", "Pack event files into one indexed recording");
    auto *input = pack->add_option("-i,--input", "JiveXML or JSON event file (repeat in order)")
                      ->required()
                      ->take_all();
    auto *output = pack->add_option("-o,--output", "New NHE recording")->required();
    std::vector<std::string> formats{"auto"};
    for (const auto &reader : eventReadFormats()) {
        formats.emplace_back(reader.name);
    }
    auto *format = pack->add_option("--event-format", "Input format (auto detects each file)")
                       ->check(CLI::IsMember(formats))
                       ->default_str("auto");
    auto *scale = pack->add_option("--event-energy-scale", "Phoenix energy multiplier to GeV")
                      ->check(CLI::Number);
    auto *raw = pack->add_flag("--raw", "Store uncompressed records");
    pack->callback([=] {
        runOrReport("events pack", [&] {
            std::optional<double> factor;
            if (*scale) {
                factor = scale->as<double>();
                if (!std::isfinite(*factor) || *factor <= 0.) {
                    throw Error{codes::kFatalCliUsage,
                                "--event-energy-scale must be finite and positive"};
                }
            }
            const auto path = output->as<std::string>();
            const auto reader = *format ? format->as<std::string>() : "auto";
            nodehammer::detail::writeNewFile(
                path, codes::kFatalExportWriteFailed, [&](const fs::path &file) {
                    EventRecordingWriter writer(file, !raw->count());
                    std::size_t count = 0;
                    for (const auto &source : input->results()) {
                        try {
                            for (const auto &scene : readEvents(source, reader, factor)) {
                                writer.append(scene);
                                ++count;
                            }
                        } catch (const Error &) {
                            std::println(stderr, "events pack: failed to pack {}", source);
                            throw;
                        }
                    }
                    writer.finish();
                    say("Packed {} events", count);
                });
            std::println("{}", path);
        });
    });

    auto *list = events->add_subcommand("list", "Print the recording index as JSON");
    auto *source = list->add_option("-i,--input", "Indexed NHE recording")->required();
    list->callback([=] {
        runOrReport("events list", [&] { listEvents(EventRecording(source->as<std::string>())); });
    });

    auto *extract = events->add_subcommand("extract", "Copy one stored record without re-encoding");
    auto *from = extract->add_option("-i,--input", "Indexed NHE recording")->required();
    auto *to = extract->add_option("-o,--output", "New single-event record")->required();
    auto *ordinal = extract->add_option("--event-index", "Zero-based event index")->required();
    extract->callback([=] {
        runOrReport("events extract", [&] {
            const auto text = ordinal->as<std::string>();
            const auto end = text.data() + text.size();
            std::size_t index{};
            const auto [last, ec] = std::from_chars(text.data(), end, index);
            if (ec != std::errc{} || last != end) {
                throw Error{codes::kFatalCliUsage, "Expected a non-negative --event-index"};
            }
            const auto path = to->as<std::string>();
            nodehammer::detail::writeNewFile(
                path, codes::kFatalExportWriteFailed, [&](const fs::path &file) {
                    const EventRecording recording(from->as<std::string>());
                    const auto bytes = recording.record(index);
                    (void)decodeIndexedEvent(recording.index().at(index), bytes);
                    files::writeFile(file, bytes);
                });
            std::println("{}", path);
        });
    });

    auto *recover =
        events->add_subcommand("recover", "Index complete records from an interrupted recording");
    auto *partial = recover->add_option("-i,--input", "Interrupted NHE file")->required();
    auto *repaired = recover->add_option("-o,--output", "New indexed NHE recording")->required();
    recover->callback([=] {
        runOrReport("events recover", [&] {
            const auto path = repaired->as<std::string>();
            const auto result = recoverEventRecording(partial->as<std::string>(), path);
            std::println(stderr,
                         "Recovered {} events. Stopped at offset {} ({}) and discarded {} bytes.",
                         result.recovered, result.stopOffset, recoveryReason(result.reason),
                         result.discardedBytes);
            if (result.reason == EventRecovery::Stop::PartialPayload) {
                std::println(stderr, "A damaged payload length can hide later events in the "
                                     "discarded tail. Keep the original file.");
            }
            std::println("{}", path);
        });
    });
}

} // namespace nodehammer::cli::detail
