#include <nodehammer/geomodel.hpp>
#include <nodehammer/nhb.hpp>

#include <GeoModelKernel/GeoBox.h>
#include <GeoModelKernel/GeoElement.h>
#include <GeoModelKernel/GeoEllipticalTube.h>
#include <GeoModelKernel/GeoIdentifierTag.h>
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

    auto *unheld = new GeoPhysVol(new GeoLogVol("world", new GeoBox(1, 1, 1), material));
    try {
        (void)nodehammer::fromGeoModel(*unheld);
        std::cerr << "Expected rejection of a root without a GeoModel reference\n";
        return 1;
    } catch (const nodehammer::Error &error) {
        if (error.code() != "NH1300" || error.context() != "<geomodel>") {
            throw;
        }
    }
    // Rejection must leave the root intact. Acquire its first reference and retry.
    GeoIntrusivePtr<GeoPhysVol> world = unheld;
    const auto snapshot = nodehammer::fromGeoModel(*world);
    if (!snapshot.diags.empty() || snapshot.scene.nodeCount() != 1 || world->refCount() != 1) {
        std::cerr << "Conversion changed the caller's ownership of the root\n";
        return 1;
    }

    auto *module = new GeoPhysVol(new GeoLogVol("module", new GeoBox(1, 1, 1), material));
    auto *sensor = new GeoPhysVol(new GeoLogVol("sensor", new GeoBox(1, 1, 1), material));
    module->add(new GeoIdentifierTag(17));
    module->add(sensor);
    world->add(module);
    world->add(module);
    const auto tagged = nodehammer::fromGeoModel(*world, {.identifyElement = [&](const auto &ctx) {
        if (!ctx.parent) {
            return ctx.useDefault();
        }
        if (&ctx.volume == sensor && ctx.parent == module && ctx.placementId == 17 &&
            ctx.path.size() == 2) {
            return ctx.bind("experiment", 100 + ctx.path.front());
        }
        return ctx.skip();
    }});
    const auto bindings = nodehammer::detectorCatalog(tagged.scene).elements;
    if (bindings.size() != 2 || bindings.front().ordinal != 2 || bindings.back().ordinal != 4 ||
        bindings.front().id != 100 || bindings.back().id != 101) {
        std::cerr << "Expected independent IDs for both placements of the shared sensor\n";
        return 1;
    }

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
