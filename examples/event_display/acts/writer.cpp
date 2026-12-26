#include "writer.hpp"

#include "../event_client.hpp"

#include <nodehammer/event_recording.hpp>

#include <ActsExamples/Framework/Sequencer.hpp>

#include <stdexcept>
#include <utility>

namespace nodehammer::acts_example {

using ActsExamples::ProcessCode;

std::shared_ptr<EventWriter> EventWriter::attach(ActsExamples::Sequencer &sequence, Config config) {
    if (sequence.config().numThreads != 1) {
        throw std::invalid_argument("NodehammerEventWriter requires Sequencer(numThreads=1)");
    }
    auto writer = std::shared_ptr<EventWriter>(new EventWriter(std::move(config)));
    sequence.addWriter(writer);
    return writer;
}

EventWriter::EventWriter(Config config)
    : WriterT(config.inputTracks, "NodehammerEventWriter", Acts::Logging::INFO),
      config_(std::move(config)) {
    if (config_.recording.empty() && config_.port == 0) {
        throw std::invalid_argument("Provide a recording path or a viewer port");
    }
    if (config_.stage.empty()) {
        throw std::invalid_argument("Missing ACTS reconstruction stage");
    }
    if (!config_.inputMeasurements.empty()) {
        measurements_.initialize(config_.inputMeasurements);
    }
    if (config_.port != 0) {
        viewer_ = std::make_unique<example::EventClient>(config_.port);
    }
}

EventWriter::~EventWriter() = default;

ProcessCode EventWriter::initialize() {
    if (!config_.recording.empty()) {
        recording_ = std::make_unique<EventRecordingWriter>(config_.recording);
    }
    return ProcessCode::SUCCESS;
}

ProcessCode EventWriter::writeT(const ActsExamples::AlgorithmContext &ctx,
                                const ActsExamples::ConstTrackContainer &tracks) {
    if (!viewer_ && !recording_) {
        return ProcessCode::SUCCESS;
    }
    const auto *measurements = measurements_.isInitialized() ? &measurements_(ctx) : nullptr;
    const auto *mapping = config_.detector ? &*config_.detector : nullptr;
    const auto event = convert(ctx, tracks, measurements, config_.stage, mapping);
    const auto bytes = encodeEventRecord(event);
    if (recording_) {
        recording_->appendRecord(bytes);
    }
    if (viewer_) {
        try {
            if (viewer_->showRecordAndWait(bytes) == example::Action::Stop) {
                // END is an error in the example sequencer. Stop only the display.
                viewer_.reset();
            }
        } catch (const std::exception &error) {
            ACTS_WARNING("Detaching event display: " << error.what());
            // A rejected or oversized event can leave a session open after Next.
            // EventClient suppresses /end for a lost reply or a completed Stop.
            closeViewer();
        }
    }
    return ProcessCode::SUCCESS;
}

void EventWriter::closeViewer() {
    if (viewer_) {
        try {
            viewer_->finish();
        } catch (const std::exception &error) {
            ACTS_WARNING("Could not close event display: " << error.what());
        }
        viewer_.reset();
    }
}

ProcessCode EventWriter::finalize() {
    closeViewer();
    if (recording_) {
        recording_->finish();
    }
    return ProcessCode::SUCCESS;
}
} // namespace nodehammer::acts_example
