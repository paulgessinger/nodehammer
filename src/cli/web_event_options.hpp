#pragma once

#include "web/stage.hpp"

#include <CLI/CLI.hpp>

namespace nodehammer::cli {

inline CLI::Option *addWebEventOptions(CLI::App &sub) {
    auto *file = sub.add_option("--event-file",
                                "Publish an NHE recording or JSON event map beside the detector");
    auto *key = sub.add_option("--event-key", "Initial event key")->needs(file);
    sub.add_option("--event-index", "Initial zero-based event ordinal")
        ->needs(file)
        ->excludes(key)
        ->check(CLI::NonNegativeNumber);
    sub.add_option("--event-format", "Event reader (auto, nhe, phoenix or edm4hep)")
        ->needs(file)
        ->check(CLI::IsMember({"auto", "nhe", "phoenix", "edm4hep"}));
    sub.add_option("--event-energy-scale", "GeV per Phoenix energy unit")
        ->needs(file)
        ->check(CLI::PositiveNumber);
    sub.add_option("--event-world-scale", "Detector world units per mm")
        ->check(CLI::PositiveNumber);
    return file;
}

inline void setWebEventOptions(const CLI::App &sub, web::StageOptions &stage) {
    if (sub.count("--event-file")) {
        stage.events = sub.get_option("--event-file")->as<std::string>();
    }
    if (sub.count("--event-key")) {
        stage.initialEvent = sub.get_option("--event-key")->as<std::string>();
    }
    if (sub.count("--event-index")) {
        stage.event_index = sub.get_option("--event-index")->as<std::size_t>();
    }
    if (sub.count("--event-format")) {
        stage.event_format = sub.get_option("--event-format")->as<std::string>();
    }
    if (sub.count("--event-energy-scale")) {
        stage.event_energy_scale = sub.get_option("--event-energy-scale")->as<double>();
    }
    if (sub.count("--event-world-scale")) {
        stage.event_world_scale = sub.get_option("--event-world-scale")->as<double>();
    }
}

} // namespace nodehammer::cli
