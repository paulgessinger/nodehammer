#pragma once

#include <diagnostics.hpp>
#include <ir/semantic.hpp>

class TGeoShape;

namespace nodehammer::ir {

/// Dispatch a TGeoShape* to the matching semantic::ShapeVariant, register the
/// resulting semantic::Shape in the scene, and return its ID.
///
/// Assemblies use their bounding box. Curved TGeoHype profiles use 32
/// axial polycone intervals, sampled at both ends and at the waist.
/// On unknown or invalid parametric shapes emits NH0301, sets DegradationBit::UnknownShape on
/// the returned shape's provenance (via UnknownShape.originalType), and still
/// returns a valid ID — nodes are never silently omitted.
[[nodiscard]] semantic::ShapeId
dispatchTGeoShape(const TGeoShape *shape, semantic::GeometryCatalogs &scene, DiagnosticList &diags);

} // namespace nodehammer::ir
