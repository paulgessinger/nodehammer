#include "../event_client.hpp"

#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_recording.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace nh = nodehammer;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Options {
    int port{};
    std::optional<int> events;
    std::filesystem::path input;
    std::optional<std::chrono::milliseconds> interval;
    std::filesystem::path recording;
};

int integer(std::string_view input, int minimum, int maximum) {
    int value{};
    const auto end = input.data() + input.size();
    const auto [last, ec] = std::from_chars(input.data(), end, value);
    if (ec != std::errc{} || last != end || value < minimum || value > maximum) {
        throw std::invalid_argument("Invalid number: " + std::string(input));
    }
    return value;
}

Options parse(int argc, char **argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (++i == argc) {
            throw std::invalid_argument("Missing value for " + std::string(flag));
        }
        if (flag == "--port") {
            options.port = integer(argv[i], 1, 65535);
        } else if (flag == "--events") {
            options.events = integer(argv[i], 1, 1000000);
        } else if (flag == "--input") {
            options.input = argv[i];
        } else if (flag == "--monitor-ms") {
            options.interval = std::chrono::milliseconds(integer(argv[i], 0, 60000));
        } else if (flag == "--record") {
            options.recording = argv[i];
        } else {
            throw std::invalid_argument("Unknown option: " + std::string(flag));
        }
    }
    if (!options.port && (options.recording.empty() || options.interval)) {
        throw std::invalid_argument("Specify --port for live delivery or --record for offline use");
    }
    if (!options.input.empty() && (!options.port || options.events)) {
        throw std::invalid_argument("--input requires --port and replaces --events");
    }
    if (!options.recording.empty() && std::filesystem::exists(options.recording)) {
        throw std::invalid_argument("Choose a new recording path");
    }
    return options;
}

// A rotating pair of jets and a fan of charged tracks. Synthetic coordinates
// use mm, GeV and ns. The variation makes a stale event visible even without IDs.
nh::EventScene collision(int sequence) {
    const auto id = std::to_string(sequence);
    nh::EventBuilder event{"42/" + id, {.runNumber = "42", .eventNumber = id}};
    const auto vertex = event.vertices("Primary").add({});
    const auto tracks = event.tracks("Charged");
    const auto hits = event.hits("Tracker");
    const auto jets = event.jets("Jets");
    const auto cells = event.caloCells("Calorimeter");
    const double rotation = 0.63 * sequence;
    for (int side : {-1, 1}) {
        const double phi = rotation + (side < 0 ? std::numbers::pi : 0.);
        const double eta = side * 0.4;
        jets.add({.direction = {.phi = phi, .eta = eta}, .energy = 80.});
        for (int i = -3; i <= 3; ++i) {
            for (int j = -3; j <= 3; ++j) {
                cells.add({.energy = 8. * std::exp(-0.3 * (i * i + j * j)),
                           .direction = {.phi = phi + 0.045 * i, .eta = eta + 0.045 * j}});
            }
        }
    }
    for (int i = 0; i < 32; ++i) {
        const double phi = rotation + i * 2.4;
        const double eta = 1.15 * std::sin(i * 1.7 + rotation);
        const double pt = 0.54 + 0.13 * (i % 9);
        const double charge = i % 2 == 0 ? 1. : -1.;
        const auto track = tracks.add({.charge = charge, .pt = pt});
        vertex.addTrack(track);
        // Circular transverse motion in a uniform +2 T axial field.
        const double curvature = -charge * 0.000299792458 * 2. / pt;
        std::array<nh::Vec3, 41> path;
        for (std::size_t sample = 0; sample < path.size(); ++sample) {
            const double arc = 40. * static_cast<double>(sample);
            const double angle = phi + curvature * arc;
            const nh::Vec3 p{(std::sin(angle) - std::sin(phi)) / curvature,
                             (std::cos(phi) - std::cos(angle)) / curvature, arc * std::sinh(eta)};
            path[sample] = p;
            if (sample > 0 && sample % 5 == 0) {
                track.addHit(hits.add({.position = p, .time = arc * std::cosh(eta) / 299.792458}));
            }
        }
        track.setTrajectory(path);
    }
    return event.finish();
}

// The example EventClient handles blocking inspection. Monitoring has
// different acknowledgement and drain semantics and uses its own session.
class Monitor {
  public:
    explicit Monitor(int port) : http_("127.0.0.1", port) {
        std::random_device random;
        session_ = std::to_string(random()) + "-" + std::to_string(random());
        http_.set_read_timeout(10s);
    }

    bool publish(int sequence, std::span<const std::byte> record) {
        if (record.size() > 32u * 1024 * 1024) {
            throw std::length_error("Event exceeds the viewer's 32 MiB event limit");
        }
        const httplib::Headers headers{{"X-NH-Session", session_},
                                       {"X-NH-Sequence", std::to_string(sequence)},
                                       {"X-NH-Format", "nhe"}};
        // A transport failure leaves the admitted sequence unknown. Only
        // send /end after a definite acceptance or rejection.
        const auto previous = std::exchange(last_accepted_, 0);
        const auto reply =
            http_.Post("/publish", headers, reinterpret_cast<const char *>(record.data()),
                       record.size(), "application/x-nhe");
        if (reply && reply->status == 202) {
            last_accepted_ = sequence;
            return true;
        }
        if (reply && reply->status == 200 &&
            nlohmann::json::parse(reply->body).value("action", "") == "stop") {
            return false;
        }
        if (reply && reply->status >= 400 && reply->status < 500) {
            last_accepted_ = previous;
        }
        throw std::runtime_error("Publish failed: " +
                                 (reply ? std::to_string(reply->status) + " " + reply->body
                                        : httplib::to_string(reply.error())));
    }

    void finish() {
        if (!last_accepted_) {
            return;
        }
        const httplib::Headers headers{{"X-NH-Session", session_},
                                       {"X-NH-Sequence", std::to_string(last_accepted_)}};
        const auto reply = http_.Post("/end", headers, "", "text/plain");
        if (!reply || (reply->status != 204 && reply->status != 202)) {
            throw std::runtime_error("Monitor end failed: " +
                                     (reply ? reply->body : httplib::to_string(reply.error())));
        }
    }

  private:
    httplib::Client http_;
    std::string session_;
    int last_accepted_{};
};

} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "Usage: nodehammer_live_probe [--port PORT [--monitor-ms MS]] "
                     "[--events N | --input RUN.nhe] [--record NEW_FILE.nhe]\n"
                     "Supply --port for live delivery or --record for offline use.\n";
        return 0;
    }
    const auto start = Clock::now();
    int sequence = 0;
    std::string key;
    auto report = [&](std::string_view status, std::string message = {}) {
        const std::chrono::duration<double, std::milli> elapsed = Clock::now() - start;
        nlohmann::json output{{"status", status},
                              {"sequence", sequence},
                              {"key", key},
                              {"elapsed_ms", elapsed.count()}};
        if (!message.empty()) {
            output["message"] = message;
        }
        std::cout << output.dump() << std::endl;
    };
    std::optional<nh::example::EventClient> display;
    std::optional<Monitor> monitor;
    std::optional<nh::EventRecordingWriter> writer;
    bool failed = false;
    try {
        const auto options = parse(argc, argv);
        if (options.interval) {
            monitor.emplace(options.port);
        } else if (options.port) {
            display.emplace(options.port, 120s);
        }
        std::optional<nh::EventRecording> input;
        if (!options.input.empty()) {
            input.emplace(options.input);
            if (input->index().empty()) {
                throw std::invalid_argument("No events in input recording");
            }
        }
        const auto count = input ? input->index().size() : std::size_t(options.events.value_or(3));
        if (!options.recording.empty()) {
            writer.emplace(options.recording);
        }
        for (std::size_t i = 0; i < count; ++i) {
            ++sequence;
            std::vector<std::byte> record;
            if (input) {
                key = input->index().at(i).key;
                record = input->record(i);
            } else {
                const auto event = collision(sequence);
                key = event.key();
                record = nh::encodeEventRecord(event);
            }
            if (writer) {
                writer->appendRecord(record);
            }
            if (!options.port) {
                report("recorded");
                continue;
            }
            report("sending");
            const bool stopped =
                monitor ? !monitor->publish(sequence, record)
                        : display->showRecordAndWait(record) == nh::example::Action::Stop;
            if (stopped) {
                report("stop");
                break;
            }
            report(monitor ? "accepted" : "next");
            if (monitor && i + 1 < count) {
                std::this_thread::sleep_for(*options.interval);
            }
        }
    } catch (const std::exception &error) {
        report("error", error.what());
        failed = true;
    }
    // Close the recording even after a transport error. EventClient
    // remembers whether a rejected step left the preceding Next open.
    const auto finish = [&](auto &resource) {
        try {
            if (resource) {
                resource->finish();
            }
        } catch (const std::exception &error) {
            report("error", error.what());
            failed = true;
        }
    };
    finish(display);
    finish(monitor);
    finish(writer);
    if (failed) {
        return 1;
    }
    report("finished");
    return 0;
}
