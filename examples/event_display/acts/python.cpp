#include "geometry.hpp"
#include "writer.hpp"

#include <Acts/Geometry/TrackingGeometry.hpp>
#include <ActsExamples/Framework/Sequencer.hpp>
#include <nodehammer/nhb.hpp>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/stl/filesystem.h>

#include <stdexcept>
#include <utility>

namespace py = pybind11;
using namespace nodehammer::acts_example;

namespace {
DetectorMapping bindSensors(const std::filesystem::path &bare,
                            const std::vector<std::uint64_t> &ids,
                            const std::filesystem::path &destination) {
    auto scene = nodehammer::readNhb(bare).scene;
    if (ids.empty() || scene.nodeCount() != ids.size() + 1) {
        throw std::runtime_error("Sensor placements changed during conversion");
    }
    // GeometryIdentifier::value() packs the extra field at the low end.
    nodehammer::DetectorCatalog catalog{
        .worldUnitsPerMillimeter = 1.,
        .idSpecs = {{"ACTS", "extra:8,sensitive:20,approach:8,layer:12,boundary:8,volume:8"}}};
    DetectorMapping mapping;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        catalog.elements.push_back({"ACTS", ids[i], i + 1});
        mapping.elements.emplace(ids[i], nodehammer::DetectorElementKey{"ACTS", ids[i]});
    }
    scene = nodehammer::withDetectorCatalog(scene, std::move(catalog));
    mapping.revision = nodehammer::detectorRevision(nodehammer::toNhb(scene));
    nodehammer::writeNhb(scene, destination);
    return mapping;
}
} // namespace

PYBIND11_MODULE(nodehammer_acts, module) {
    py::module_::import("acts.examples");
    py::class_<DetectorMapping>(module, "DetectorMapping")
        .def_readonly("revision", &DetectorMapping::revision);
    py::class_<EventWriter, std::shared_ptr<EventWriter>>(module, "EventWriter")
        .def(
            "__enter__", [](EventWriter &writer) -> EventWriter & { return writer; },
            py::return_value_policy::reference_internal)
        .def("__exit__", [](EventWriter &writer, py::object, py::object, py::object) {
            // Sequencer::run skips finalize() if another algorithm throws.
            writer.closeViewer();
        });
    module.def("_writeSensors", &writeSensors);
    module.def("_bindSensors", &bindSensors);
    module.def(
        "addEventWriter",
        [](ActsExamples::Sequencer &sequence, std::string tracks, std::string measurements,
           std::string stage, std::filesystem::path recording, int port,
           std::optional<DetectorMapping> detector) {
            return EventWriter::attach(sequence, {.inputTracks = std::move(tracks),
                                                  .inputMeasurements = std::move(measurements),
                                                  .stage = std::move(stage),
                                                  .recording = std::move(recording),
                                                  .port = port,
                                                  .detector = std::move(detector)});
        },
        py::arg("sequence"), py::kw_only(), py::arg("inputTracks") = "ckf_tracks",
        py::arg("inputMeasurements") = "", py::arg("stage") = "ckf", py::arg("recording") = "",
        py::arg("port") = 0, py::arg("detector") = py::none());
}
