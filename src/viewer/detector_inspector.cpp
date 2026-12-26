#include <viewer/detector_inspector.hpp>

#include <detail/overloaded.hpp>
#include <ir/semantic/id_spec.hpp>

#include <format>
#include <string_view>
#include <variant>

namespace nodehammer::viewer {
namespace {

using namespace ir::semantic;

// Show the most significant fields first. A zero value can identify a
// real channel, so leave it visible alongside the other fields.
std::string describeId(const std::vector<IdField> &fields, std::uint64_t id) {
    std::string label;
    for (auto it = fields.rbegin(); it != fields.rend(); ++it) {
        if (!label.empty()) {
            label += ", ";
        }
        label += std::format("{} {}", it->name, it->value(id));
    }
    return label;
}

// Local bounding size of the polygon over all extrusion sections. Every
// section has a positive scale and the side surfaces interpolate linearly.
glm::dvec3 extrusionSize(const ExtrudedShape &solid) {
    auto lo = solid.polygon.front();
    auto hi = lo;
    for (const auto &point : solid.polygon) {
        lo = glm::min(lo, point);
        hi = glm::max(hi, point);
    }
    const auto &first = solid.sections.front();
    auto min = first.offset + first.scale * lo;
    auto max = first.offset + first.scale * hi;
    for (const auto &section : solid.sections) {
        min = glm::min(min, section.offset + section.scale * lo);
        max = glm::max(max, section.offset + section.scale * hi);
    }
    return {max - min, solid.sections.back().z - first.z};
}

void describeShape(DetectorDetails &details, const ShapeVariant &shape, double scale,
                   std::string_view unit) {
    auto &fields = details.fields;
    const auto label = [&](std::string_view name) { fields.emplace_back("Shape", name); };
    const auto size = [&](glm::dvec3 d) {
        d /= scale;
        fields.emplace_back("Size (XYZ)",
                            std::format("{:.6g} x {:.6g} x {:.6g} {}", d.x, d.y, d.z, unit));
    };
    std::visit(
        detail::overloaded{
            [&](const BoxShape &s) {
                label("Box");
                size({2 * s.dx, 2 * s.dy, 2 * s.dz});
            },
            [&](const TrdShape &s) {
                label("Trapezoid");
                // Widths are stored as half-lengths at the two Z faces.
                const auto widths = [&](std::string_view axis, double a, double b) {
                    if (a == b) {
                        fields.emplace_back(axis, std::format("{:.6g} {}", 2 * a / scale, unit));
                    } else {
                        fields.emplace_back(
                            std::format("{} (-Z / +Z)", axis),
                            std::format("{:.6g} / {:.6g} {}", 2 * a / scale, 2 * b / scale, unit));
                    }
                };
                widths("X", s.dx1, s.dx2);
                widths("Y", s.dy1, s.dy2);
                fields.emplace_back("Z", std::format("{:.6g} {}", 2 * s.dz / scale, unit));
            },
            [&](const ExtrudedShape &s) {
                label("Extruded polygon");
                if (!s.polygon.empty() && !s.sections.empty()) {
                    size(extrusionSize(s));
                }
            },
            [&](const TubeShape &s) {
                label("Tube");
                fields.emplace_back("Radii", std::format("{:.6g} / {:.6g} {}", s.rMin / scale,
                                                         s.rMax / scale, unit));
                fields.emplace_back("Z", std::format("{:.6g} {}", 2 * s.dz / scale, unit));
            },
            [&](const CutTubeShape &) { label("Cut tube"); },
            [&](const ConeShape &) { label("Cone"); },
            [&](const ParaShape &) { label("Parallelepiped"); },
            [&](const PconShape &) { label("Polycone"); },
            [&](const PgonShape &) { label("Polyhedra"); },
            [&](const TorusShape &) { label("Torus"); },
            [&](const GenericTrapShape &) { label("Generic trapezoid"); },
            [&](const TessellatedShape &) { label("Tessellated solid"); },
            [&](const BooleanUnion &) { label("Union"); },
            [&](const BooleanIntersection &) { label("Intersection"); },
            [&](const BooleanSubtraction &) { label("Subtraction"); },
            [&](const UnknownShape &s) {
                label(s.originalType.empty() ? "Unknown" : s.originalType);
            },
        },
        shape);
}

} // namespace

DetectorDetails inspectDetector(const ir::semantic::Scene &source, const ir::expanded::Node &node,
                                std::uint64_t ordinal) {
    DetectorDetails details;
    details.path = node.originalPath;
    auto &fields = details.fields;
    const auto &volume = source.logVols.at(node.logVolId);
    const auto &material = source.materials.at(volume.materialId);
    const double scale = source.detector ? source.detector->worldUnitsPerMillimeter : 1.;
    const std::string_view unit = source.detector ? "mm" : "world units";
    fields.emplace_back("Logical volume", volume.name);
    fields.emplace_back("Material", material.name);
    describeShape(details, source.shapes.at(volume.shapeId).data, scale, unit);
    const auto p = glm::dvec3{node.worldTransform[3]} / scale;
    fields.emplace_back("Position",
                        std::format("({:.6g}, {:.6g}, {:.6g}) {}", p.x, p.y, p.z, unit));
    for (const auto &[key, value] : node.tags) {
        fields.emplace_back(key == "sensitive"     ? "Sensitive"
                            : key == "subdetector" ? "Subdetector"
                                                   : "Tag " + key,
                            value);
    }
    if (source.detector) {
        for (const auto &[readout, entries] : source.detector->readouts) {
            const auto spec = source.detector->idSpecs.find(readout);
            std::vector<IdField> layout;
            for (const auto &entry : entries) {
                if (entry.ordinal != ordinal) {
                    continue;
                }
                fields.emplace_back("Element", std::format("{}[{}]", readout, entry.id));
                if (spec != source.detector->idSpecs.end()) {
                    if (layout.empty()) {
                        layout = parseIdSpec(spec->second);
                    }
                    fields.emplace_back(readout, describeId(layout, entry.id));
                }
            }
        }
    }
    if (material.density > 0) {
        fields.emplace_back("Density", std::format("{:.6g} g/cm^3", material.density));
    }
    fields.emplace_back("Source ordinal", std::to_string(ordinal));
    return details;
}

} // namespace nodehammer::viewer
