#pragma once

#include <nodehammer/event_builder.hpp>

#include <ActsExamples/EventData/Track.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ActsExamples {
struct AlgorithmContext;
class MeasurementContainer;
} // namespace ActsExamples

namespace nodehammer::acts_example {

/// Supplied only when the ACTS geometry IDs have been matched to elements
/// of this exact detector revision.
struct DetectorMapping {
    std::string revision;
    std::unordered_map<std::uint64_t, DetectorElementKey> elements;
};

/// Snapshot the reconstruction stage, including measurements referenced by
/// IndexSourceLink. No ACTS views or event-store objects escape this call.
[[nodiscard]] EventScene convert(const ActsExamples::AlgorithmContext &ctx,
                                 const ActsExamples::ConstTrackContainer &tracks,
                                 const ActsExamples::MeasurementContainer *measurements,
                                 std::string_view stage, const DetectorMapping *detector = nullptr);

} // namespace nodehammer::acts_example
