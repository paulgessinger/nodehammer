#include "geometry.hpp"

#include <Acts/Definitions/Units.hpp>
#include <Acts/Geometry/TrackingGeometry.hpp>
#include <Acts/Surfaces/PlanarBounds.hpp>
#include <Acts/Surfaces/Surface.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

namespace nodehammer::acts_example {
namespace {
using Acts::UnitConstants::mm;
using Json = nlohmann::json;
using Polygon = std::vector<std::array<double, 2>>;

Json section(double z) { return {{"z", z}, {"offset", {0., 0.}}, {"scale", 1.}}; }
} // namespace

std::vector<std::uint64_t> writeSensors(const Acts::TrackingGeometry &geometry,
                                        const Acts::GeometryContext &gctx,
                                        const std::filesystem::path &json) {
    // Visit only sensitive surfaces. Give every one a stable ordinal independent of traversal.
    std::map<std::uint64_t, const Acts::Surface *> sensors;
    geometry.visitSurfaces([&](const Acts::Surface *surface) {
        const auto id = surface->geometryId().value();
        if (id == 0 || !sensors.emplace(id, surface).second) {
            throw std::runtime_error("Invalid or duplicate ACTS geometry ID " + std::to_string(id));
        }
    });
    if (sensors.empty()) {
        throw std::runtime_error("No sensitive ACTS surfaces");
    }

    Json document = {{"header", {{"version", 1}, {"type", "semantic"}}}};
    auto &content = document["content"];
    content["rootId"] = 1;
    content["materials"] = {{{"id", 1}, {"name", "Vacuum"}, {"density", 0.}},
                            {{"id", 2}, {"name", "Silicon"}, {"density", 2.329}}};
    auto &nodes = content["nodes"];
    auto &volumes = content["logVols"];
    auto &shapes = content["shapes"];
    Json children = Json::array();
    Acts::Vector3 extent = Acts::Vector3::Zero();
    std::map<std::pair<Polygon, double>, std::size_t> profiles;
    std::vector<std::uint64_t> ids;
    ids.reserve(sensors.size());
    for (const auto &[id, sensor] : sensors) {
        const auto *bounds = dynamic_cast<const Acts::PlanarBounds *>(&sensor->bounds());
        const auto &pose = sensor->localToGlobalTransform(gctx);
        const double half = sensor->thickness() * 0.5;
        if (!bounds || sensor->type() != Acts::Surface::Plane || !std::isfinite(half) ||
            half <= 0. || !pose.matrix().allFinite()) {
            throw std::runtime_error("Expected a finite ACTS plane with positive thickness at " +
                                     std::to_string(id) + " (type " +
                                     std::to_string(sensor->type()) + ", planar bounds " +
                                     std::to_string(bounds != nullptr) + ", thickness " +
                                     std::to_string(2 * half / mm) + " mm)");
        }
        Polygon polygon;
        for (const auto &v : bounds->vertices()) {
            if (!v.allFinite()) {
                throw std::runtime_error("Invalid ACTS plane vertex at " + std::to_string(id));
            }
            polygon.push_back({v.x() / mm, v.y() / mm});
            for (double z : {-half, half}) {
                const Acts::Vector3 corner = pose * Acts::Vector3(v.x(), v.y(), z);
                extent = extent.cwiseMax(corner.cwiseAbs());
            }
        }
        if (polygon.size() < 3) {
            throw std::runtime_error("Missing ACTS plane outline at " + std::to_string(id));
        }
        // Share a single extrusion across modules with identical outlines and thickness.
        const auto [it, inserted] =
            profiles.emplace(std::pair{std::move(polygon), half / mm}, profiles.size() + 2);
        const auto &[profile, volume] = *it;
        if (inserted) {
            const auto &[vertices, dz] = profile;
            shapes.push_back({{"id", volume},
                              {"type", "extruded"},
                              {"polygon", vertices},
                              {"sections", {section(-dz), section(dz)}}});
            volumes.push_back(
                {{"id", volume}, {"name", "Sensor"}, {"shapeId", volume}, {"materialId", 2}});
        }

        // Semantic JSON stores the local axes column by column.
        Json rotation = Json::array();
        for (int col = 0; col < 3; ++col) {
            for (int row = 0; row < 3; ++row) {
                rotation.push_back(pose.linear()(row, col));
            }
        }
        const Acts::Vector3 center = pose.translation() / mm;
        const auto node = ids.size() + 2;
        nodes.push_back({{"id", node},
                         {"parentId", 1},
                         {"name", "Sensor_" + std::to_string(id)},
                         {"logVolId", volume},
                         {"locRot", std::move(rotation)},
                         {"locTrl", {center.x(), center.y(), center.z()}}});
        children.push_back(node);
        ids.push_back(id);
    }
    nodes.push_back(
        {{"id", 1}, {"name", "World"}, {"logVolId", 1}, {"children", std::move(children)}});
    volumes.push_back({{"id", 1}, {"name", "World"}, {"shapeId", 1}, {"materialId", 1}});
    shapes.push_back({{"id", 1},
                      {"type", "box"},
                      {"dx", extent.x() / mm + 1.},
                      {"dy", extent.y() / mm + 1.},
                      {"dz", extent.z() / mm + 1.}});

    std::ofstream output(json);
    output << document << '\n';
    output.close();
    if (!output) {
        throw std::runtime_error("Cannot write ACTS sensors to " + json.string());
    }
    return ids;
}

} // namespace nodehammer::acts_example
