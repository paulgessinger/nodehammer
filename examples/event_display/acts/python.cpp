#include "geometry.hpp"
#include "writer.hpp"

#include <Acts/Geometry/TrackingGeometry.hpp>
#include <ActsExamples/Framework/Sequencer.hpp>
#include <nodehammer/nhb.hpp>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/stl/filesystem.h>

#ifdef NH_ACTS_DD4HEP
#include <Acts/Surfaces/Surface.hpp>
#include <ActsPlugins/DD4hep/DD4hepDetectorElement.hpp>
#include <DD4hep/Readout.h>
#include <DD4hep/Volumes.h>
#include <set>
#endif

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

#ifdef NH_ACTS_DD4HEP
// Resolve once while ACTS owns the live DD4hep geometry. Only the lookup
// table and the exact published detector revision survive event processing.
DetectorMapping bindDD4hep(const Acts::TrackingGeometry &geometry, const py::bytes &source) {
    const std::string_view buffer = source;
    const auto bytes = std::as_bytes(std::span{buffer});
    DetectorMapping mapping;
    mapping.revision = nodehammer::detectorRevision(bytes);
    const auto catalog = nodehammer::detectorCatalog(nodehammer::fromNhb(bytes).scene);
    std::set<std::pair<std::string, std::uint64_t>> available;
    for (const auto &entry : catalog.elements) {
        available.emplace(entry.readout, entry.id);
    }
    geometry.visitSurfaces([&](const Acts::Surface *surface) {
        const auto *element =
            dynamic_cast<const ActsPlugins::DD4hepDetectorElement *>(surface->surfacePlacement());
        if (!element) {
            throw std::runtime_error("Expected a DD4hep-backed sensitive surface");
        }
        const auto &native = element->sourceElement();
        const dd4hep::SensitiveDetector sensitive = native.volume().sensitiveDetector();
        if (!sensitive.isValid() || !sensitive.readout().isValid()) {
            throw std::runtime_error("Missing DD4hep readout for " + native.path());
        }
        nodehammer::DetectorElementKey key{sensitive.readout().name(), native.volumeID()};
        if (!available.contains({key.readout, key.id})) {
            throw std::runtime_error("Sensor missing from NHB: " + key.readout + " " +
                                     std::to_string(key.id));
        }
        if (!mapping.elements.emplace(surface->geometryId().value(), std::move(key)).second) {
            throw std::runtime_error("Duplicate ACTS geometry ID");
        }
    });
    if (mapping.elements.empty()) {
        throw std::runtime_error("No sensitive DD4hep surfaces");
    }
    return mapping;
}
#endif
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
#ifdef NH_ACTS_DD4HEP
    module.def("bindDD4hep", &bindDD4hep);
#endif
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
