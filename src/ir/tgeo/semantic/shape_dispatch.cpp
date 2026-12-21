#include <diagnostic_codes.hpp>
#include <ir/tgeo/semantic/shape_dispatch.hpp>

#include <TGeoArb8.h>
#include <TGeoBBox.h>
#include <TGeoBoolNode.h>
#include <TGeoCompositeShape.h>
#include <TGeoCone.h>
#include <TGeoHype.h>
#include <TGeoMatrix.h>
#include <TGeoPara.h>
#include <TGeoPcon.h>
#include <TGeoPgon.h>
#include <TGeoShape.h>
#include <TGeoShapeAssembly.h>
#include <TGeoTessellated.h>
#include <TGeoTorus.h>
#include <TGeoTrd1.h>
#include <TGeoTrd2.h>
#include <TGeoTube.h>
#include <TGeoXtru.h>

#include <array>
#include <cmath>
#include <format>
#include <stdexcept>
#include <typeinfo>

namespace nodehammer::ir {

namespace {

glm::dmat4 tgeoMatrixToGlm(const TGeoMatrix *m) {
    const Double_t *r = m->GetRotationMatrix(); // 3×3 row-major
    const Double_t *t = m->GetTranslation();
    return glm::dmat4{
        glm::dvec4{r[0], r[3], r[6], 0.0}, // col 0
        glm::dvec4{r[1], r[4], r[7], 0.0}, // col 1
        glm::dvec4{r[2], r[5], r[8], 0.0}, // col 2
        glm::dvec4{t[0], t[1], t[2], 1.0}, // col 3
    };
}

// ROOT derives many unrelated solids from a bounding box or a tube.
// Only accept the exact concrete type for these fallback-prone cases.
template <class T> const T *exactShape(const TGeoShape *shape) {
    return typeid(*shape) == typeid(T) ? static_cast<const T *>(shape) : nullptr;
}

semantic::TubeShape tubeSegment(const TGeoTubeSeg &tube) {
    constexpr double rad = std::numbers::pi / 180.0;
    return {tube.GetRmin(), tube.GetRmax(), tube.GetDz(), tube.GetPhi1() * rad,
            (tube.GetPhi2() - tube.GetPhi1()) * rad};
}

} // namespace

semantic::ShapeId dispatchTGeoShape(const TGeoShape *shape, semantic::GeometryCatalogs &scene,
                                    DiagnosticList &diags) {
    semantic::ShapeVariant variant;
    // ROOT accepts some solids that cannot be encoded as valid semantic
    // shapes. Report these at the source, before selection or serialization.
    auto checked = [&](auto data) -> semantic::ShapeVariant {
        try {
            semantic::validateShape(data);
            return data;
        } catch (const std::invalid_argument &error) {
            diags.warn(codes::kWarnTgeoUnknownShape,
                       std::format("unsupported {}: {}", shape->ClassName(), error.what()),
                       shape->GetName());
            return semantic::UnknownShape{shape->ClassName()};
        }
    };

    // ── Composite (boolean) ───────────────────────────────────────────────────
    if (const auto *comp = dynamic_cast<const TGeoCompositeShape *>(shape)) {
        const TGeoBoolNode *bn = comp->GetBoolNode();
        const semantic::ShapeId leftId = dispatchTGeoShape(bn->GetLeftShape(), scene, diags);
        const semantic::ShapeId rightId = dispatchTGeoShape(bn->GetRightShape(), scene, diags);
        const glm::dmat4 rightTransform = tgeoMatrixToGlm(bn->GetRightMatrix());

        if (dynamic_cast<const TGeoUnion *>(bn) != nullptr) {
            variant = semantic::BooleanUnion{leftId, rightId, rightTransform};
        } else if (dynamic_cast<const TGeoSubtraction *>(bn) != nullptr) {
            variant = semantic::BooleanSubtraction{leftId, rightId, rightTransform};
        } else {
            variant = semantic::BooleanIntersection{leftId, rightId, rightTransform};
        }
    }
    // ── Tessellated ───────────────────────────────────────────────────────────
    else if (const auto *tess = dynamic_cast<const TGeoTessellated *>(shape)) {
        semantic::TessellatedShape ts;
        for (int i = 0; i < tess->GetNfacets(); ++i) {
            const TGeoFacet &f = tess->GetFacet(i);
            // ROOT supports triangular and quadrilateral facets. Preserve the
            // winding when splitting quads; dropping them opens otherwise
            // closed solids and prevents their use as boolean operands.
            for (int v = 1; v + 1 < f.GetNvert(); ++v) {
                const std::array corners{0, v, v + 1};
                semantic::TessellatedShape::Triangle tri{};
                for (std::size_t c = 0; c < corners.size(); ++c) {
                    const auto &pt = tess->GetVertex(f[corners.at(c)]);
                    tri.vertices.at(c) = glm::dvec3{pt.x(), pt.y(), pt.z()};
                }
                ts.triangles.push_back(tri);
            }
        }
        variant = std::move(ts);
    }
    // ── Tube / TubeSeg ────────────────────────────────────────────────────────
    else if (const auto *cut = exactShape<TGeoCtub>(shape)) {
        // Some ROOT GDML readers scale the normal components along with lengths.
        const auto normal = [](const double *n) {
            return glm::normalize(glm::dvec3{n[0], n[1], n[2]});
        };
        variant = checked(semantic::CutTubeShape{tubeSegment(*cut), normal(cut->GetNlow()),
                                                 normal(cut->GetNhigh())});
    } else if (const auto *hype = exactShape<TGeoHype>(shape)) {
        if (hype->GetStIn() == 0 && hype->GetStOut() == 0) {
            variant = semantic::TubeShape{hype->GetRmin(), hype->GetRmax(), hype->GetDz()};
        } else {
            // Sample the curved axial profile as a polycone. Keep the waist
            // and both ends exact, leaving azimuthal resolution to the renderer.
            semantic::PconShape profile;
            constexpr int halfSteps = 16;
            profile.sections.reserve(2 * halfSteps + 1);
            for (int i = -halfSteps; i <= halfSteps; ++i) {
                const double z = hype->GetDz() * i / halfSteps;
                profile.sections.push_back({z, std::sqrt(hype->RadiusHypeSq(z, true)),
                                            std::sqrt(hype->RadiusHypeSq(z, false))});
            }
            variant = std::move(profile);
        }
    } else if (const auto *tubeSeg = exactShape<TGeoTubeSeg>(shape)) {
        variant = tubeSegment(*tubeSeg);
    } else if (const auto *tube = exactShape<TGeoTube>(shape)) {
        variant = semantic::TubeShape{tube->GetRmin(), tube->GetRmax(), tube->GetDz()};
    }
    // ── Cone / ConeSeg ────────────────────────────────────────────────────────
    else if (const auto *coneSeg = dynamic_cast<const TGeoConeSeg *>(shape)) {
        variant = semantic::ConeShape{coneSeg->GetRmin1(),
                                      coneSeg->GetRmax1(),
                                      coneSeg->GetRmin2(),
                                      coneSeg->GetRmax2(),
                                      coneSeg->GetDz(),
                                      coneSeg->GetPhi1() * std::numbers::pi / 180.0,
                                      (coneSeg->GetPhi2() - coneSeg->GetPhi1()) * std::numbers::pi /
                                          180.0};
    } else if (const auto *cone = dynamic_cast<const TGeoCone *>(shape)) {
        variant = semantic::ConeShape{cone->GetRmin1(), cone->GetRmax1(), cone->GetRmin2(),
                                      cone->GetRmax2(), cone->GetDz()};
    }
    // ── Trd2 / Trd1 ───────────────────────────────────────────────────────────
    else if (const auto *trd2 = dynamic_cast<const TGeoTrd2 *>(shape)) {
        variant = semantic::TrdShape{trd2->GetDx1(), trd2->GetDx2(), trd2->GetDy1(), trd2->GetDy2(),
                                     trd2->GetDz()};
    } else if (const auto *trd1 = dynamic_cast<const TGeoTrd1 *>(shape)) {
        // TGeoTrd1: dy is constant on both ends
        variant = semantic::TrdShape{trd1->GetDx1(), trd1->GetDx2(), trd1->GetDy(), trd1->GetDy(),
                                     trd1->GetDz()};
    }
    // ── Torus ─────────────────────────────────────────────────────────────────
    else if (const auto *tor = dynamic_cast<const TGeoTorus *>(shape)) {
        variant = semantic::TorusShape{tor->GetRmin(), tor->GetRmax(), tor->GetR(),
                                       tor->GetPhi1() * std::numbers::pi / 180.0,
                                       tor->GetDphi() * std::numbers::pi / 180.0};
    }
    // ── Pgon (must precede Pcon — TGeoPgon derives from TGeoPcon) ────────────
    else if (const auto *pgon = dynamic_cast<const TGeoPgon *>(shape)) {
        semantic::PgonShape ps;
        ps.phiStart = pgon->GetPhi1() * std::numbers::pi / 180.0;
        ps.phiDelta = pgon->GetDphi() * std::numbers::pi / 180.0;
        ps.nSides = pgon->GetNedges();
        for (int i = 0; i < pgon->GetNz(); ++i) {
            ps.sections.push_back({pgon->GetZ(i), pgon->GetRmin(i), pgon->GetRmax(i)});
        }
        variant = std::move(ps);
    }
    // ── Pcon ──────────────────────────────────────────────────────────────────
    else if (const auto *pcon = dynamic_cast<const TGeoPcon *>(shape)) {
        semantic::PconShape ps;
        ps.phiStart = pcon->GetPhi1() * std::numbers::pi / 180.0;
        ps.phiDelta = pcon->GetDphi() * std::numbers::pi / 180.0;
        for (int i = 0; i < pcon->GetNz(); ++i) {
            ps.sections.push_back({pcon->GetZ(i), pcon->GetRmin(i), pcon->GetRmax(i)});
        }
        variant = std::move(ps);
    }
    // Specialized solids must precede the exact box case.
    else if (const auto *arb = dynamic_cast<const TGeoArb8 *>(shape)) {
        // Includes TGeoTrap and TGeoGtra. SetPoints preserves vertex pairing.
        std::array<double, 24> points{};
        arb->SetPoints(points.data());
        semantic::GenericTrapShape trap;
        trap.dz = arb->GetDz();
        for (std::size_t i = 0; i < trap.vertices.size(); ++i) {
            trap.vertices[i] = {points[i * 3], points[i * 3 + 1]};
        }
        variant = checked(trap);
    } else if (const auto *xtru = dynamic_cast<const TGeoXtru *>(shape)) {
        semantic::ExtrudedShape extrusion;
        for (int i = 0; i < xtru->GetNvert(); ++i) {
            extrusion.polygon.push_back({xtru->GetX(i), xtru->GetY(i)});
        }
        for (int i = 0; i < xtru->GetNz(); ++i) {
            extrusion.sections.push_back(
                {xtru->GetZ(i), {xtru->GetXOffset(i), xtru->GetYOffset(i)}, xtru->GetScale(i)});
        }
        variant = checked(std::move(extrusion));
    } else if (const auto *para = dynamic_cast<const TGeoPara *>(shape)) {
        constexpr double rad = std::numbers::pi / 180.0;
        variant = semantic::ParaShape{para->GetX(),           para->GetY(),
                                      para->GetZ(),           para->GetAlpha() * rad,
                                      para->GetTheta() * rad, para->GetPhi() * rad};
    } else if (const auto *assembly = dynamic_cast<const TGeoShapeAssembly *>(shape)) {
        // An assembly has no intrinsic solid. Retain its ROOT bounding box
        // for consumers that display or approximate its envelope.
        variant = semantic::BoxShape{assembly->GetDX(), assembly->GetDY(), assembly->GetDZ()};
    } else if (const auto *box = exactShape<TGeoBBox>(shape)) {
        variant = semantic::BoxShape{box->GetDX(), box->GetDY(), box->GetDZ()};
    }
    // ── Unknown ───────────────────────────────────────────────────────────────
    else {
        const std::string typeName = shape->ClassName();
        diags.warn(codes::kWarnTgeoUnknownShape,
                   std::format("unknown TGeo shape type '{}'", typeName), shape->GetName());
        variant = semantic::UnknownShape{typeName};
    }

    const semantic::ShapeId id = scene.nextShapeId();
    scene.shapes[id] = semantic::Shape{id, std::move(variant)};
    return id;
}

} // namespace nodehammer::ir
