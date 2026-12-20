#include <nodehammer/geomodel.hpp>
#include <nodehammer/nhb.hpp>

#include <GeoModelKernel/GeoElement.h>
#include <GeoModelKernel/GeoEllipticalTube.h>
#include <GeoModelKernel/GeoLogVol.h>
#include <GeoModelKernel/GeoMaterial.h>
#include <GeoModelKernel/GeoPhysVol.h>
#include <GeoModelKernel/GeoSimplePolygonBrep.h>
#include <GeoModelKernel/GeoUnidentifiedShape.h>
#include <GeoModelKernel/Units.h>

#include <iostream>

int main() {
    using namespace GeoModelKernelUnits;
    GeoIntrusivePtr<GeoMaterial> material = new GeoMaterial("silicon", 2.33 * gram / cm3);
    material->add(new GeoElement("silicon", "Si", 14, 28.0855 * gram / mole));
    material->lock();

    GeoIntrusivePtr<GeoPhysVol> opaque = new GeoPhysVol(
        new GeoLogVol("opaque", new GeoUnidentifiedShape("extension", "payload", 123), material));
    const auto strict = nodehammer::fromGeoModel(*opaque);
    if (!strict.diags.hasErrors() || strict.diags.size() != 1 ||
        strict.diags.items().front().code != "NH1301" || strict.scene.shapeCount() != 1) {
        std::cerr << "Expected one opaque shape and an NH1301 error\n";
        return 1;
    }
    const auto permissive = nodehammer::fromGeoModel(*opaque, {.allowOpaqueShapes = true});
    if (permissive.diags.size() != 1 || permissive.diags.items().front().code != "NH1301" ||
        permissive.diags.items().front().severity != nodehammer::Diagnostic::Severity::Warning ||
        nodehammer::toNhb(strict.scene) != nodehammer::toNhb(permissive.scene)) {
        std::cerr << "Allowing opaque shapes should change only diagnostic severity\n";
        return 1;
    }

    GeoIntrusivePtr<GeoPhysVol> unsupported =
        new GeoPhysVol(new GeoLogVol("unsupported", new GeoEllipticalTube(1, 2, 3), material));
    const auto other = nodehammer::fromGeoModel(*unsupported, {.allowOpaqueShapes = true});
    if (!other.diags.hasErrors() || other.diags.size() != 1 ||
        other.diags.items().front().code != "NH1302") {
        std::cerr << "Allowing opaque shapes must preserve other unsupported-shape errors\n";
        return 1;
    }

    GeoIntrusivePtr<GeoPhysVol> invalid =
        new GeoPhysVol(new GeoLogVol("invalid", new GeoSimplePolygonBrep(2), material));
    try {
        (void)nodehammer::fromGeoModel(*invalid, {.allowOpaqueShapes = true});
    } catch (const nodehammer::Error &error) {
        if (error.code() == "NH1300" && error.context() == "<geomodel>") {
            return 0;
        }
    }
    std::cerr << "Expected NH1300 for a polygon with no vertices\n";
    return 1;
}
