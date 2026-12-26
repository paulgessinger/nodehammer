// Start the viewer with `nodehammer viewer open --event-port 8080` or
// `nodehammer viewer serve --live-events --port 8080`.
// Run `nodehammer_event_producer 8080` in another terminal.
#include "event_client.hpp"

#include <nodehammer/event_builder.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <iostream>
#include <string>
#include <string_view>

namespace {

// Replace this conversion with the framework's fitted trajectory and
// measurements in global mm. Phoenix needs explicit sample positions.
nodehammer::EventScene makeScene(int number) {
    nodehammer::EventBuilder event{"demo/" + std::to_string(number)};
    auto hits = event.hits("Tracker");
    const double charge = number == 1 ? 1. : -1.;
    auto track = event.tracks("Fitted").add({.charge = charge});
    std::array<nodehammer::Vec3, 61> path;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const double phi = static_cast<double>(i) / 40.;
        path[i] = {120. * std::sin(phi), charge * 120. * (1. - std::cos(phi)), 45. * phi};
        if (i > 0 && i % 10 == 0) {
            hits.add({.position = path[i]});
        }
    }
    track.setTrajectory(path);
    event.vertices("Primary").add({}).addTrack(track);
    return event.finish();
}

int showEvents(nodehammer::example::EventClient &display) {
    try {
        for (const int number : {1, 2}) {
            const auto scene = makeScene(number);
            std::cout << "Showing " << scene.key() << ". Choose Next or Stop." << std::endl;
            if (display.showAndWait(scene) == nodehammer::example::Action::Stop) {
                break;
            }
        }
        return 0;
    } catch (const nodehammer::Error &e) {
        std::cerr << e.code() << " " << e.what() << " (" << e.context() << ")\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
    }
    return 1;
}

} // namespace

int main(int argc, char **argv) {
    const std::string_view input = argc == 2 ? argv[1] : "";
    int port{};
    const auto end = input.data() + input.size();
    const auto [ptr, error] = std::from_chars(input.data(), end, port);
    if (error != std::errc{} || ptr != end || port < 1 || port > 65535) {
        std::cerr << "Usage: nodehammer_event_producer PORT (1-65535)\n";
        return 1;
    }
    try {
        nodehammer::example::EventClient display(port);
        const int result = showEvents(display);
        // A rejected event leaves the previous Next open. Report the event
        // error first so a failure to end that session cannot hide it.
        display.finish();
        return result;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
