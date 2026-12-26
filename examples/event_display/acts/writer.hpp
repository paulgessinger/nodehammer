#pragma once

#include "convert.hpp"

#include <ActsExamples/EventData/Measurement.hpp>
#include <ActsExamples/Framework/WriterT.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace ActsExamples {
class Sequencer;
}

namespace nodehammer {
class EventRecordingWriter;
namespace example {
class EventClient;
}

namespace acts_example {

/// One reconstruction stage, one serial ACTS Examples sequencer.
class EventWriter final : public ActsExamples::WriterT<ActsExamples::ConstTrackContainer> {
  public:
    struct Config {
        std::string inputTracks{"ckf_tracks"};
        std::string inputMeasurements;
        std::string stage{"ckf"};
        std::filesystem::path recording;
        int port{};
        std::optional<DetectorMapping> detector;
    };

    /// Keep the handle to close the viewer if the sequencer throws before finalize().
    [[nodiscard]] static std::shared_ptr<EventWriter> attach(ActsExamples::Sequencer &sequence,
                                                             Config config);
    ~EventWriter() override;
    void closeViewer();
    ActsExamples::ProcessCode initialize() override;
    ActsExamples::ProcessCode finalize() override;

  private:
    explicit EventWriter(Config config);
    ActsExamples::ProcessCode writeT(const ActsExamples::AlgorithmContext &ctx,
                                     const ActsExamples::ConstTrackContainer &tracks) override;

    Config config_;
    ActsExamples::ReadDataHandle<ActsExamples::MeasurementContainer> measurements_{
        this, "InputMeasurements"};
    std::unique_ptr<EventRecordingWriter> recording_;
    std::unique_ptr<example::EventClient> viewer_;
};

} // namespace acts_example
} // namespace nodehammer
