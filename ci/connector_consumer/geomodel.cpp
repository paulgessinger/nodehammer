#include <nodehammer/geomodel.hpp>
#include <nodehammer/nhb.hpp>

#include <GeoModelKernel/GeoBox.h>
#include <GeoModelKernel/GeoElement.h>
#include <GeoModelKernel/GeoLogVol.h>
#include <GeoModelKernel/GeoMaterial.h>
#include <GeoModelKernel/GeoPhysVol.h>
#include <GeoModelKernel/GeoTransform.h>
#include <GeoModelKernel/Units.h>

namespace {
nodehammer::SemanticResult importModule() {
    GeoIntrusivePtr<GeoMaterial> silicon =
        new GeoMaterial("silicon", 2.33 * GeoModelKernelUnits::gram / GeoModelKernelUnits::cm3);
    silicon->add(new GeoElement("silicon", "Si", 14,
                                28.0855 * GeoModelKernelUnits::gram / GeoModelKernelUnits::mole));
    silicon->lock();

    GeoIntrusivePtr<GeoPhysVol> module =
        new GeoPhysVol(new GeoLogVol("module", new GeoBox(12, 8, 1), silicon));
    GeoIntrusivePtr<GeoPhysVol> sensor =
        new GeoPhysVol(new GeoLogVol("sensor", new GeoBox(4, 6, 0.15), silicon));
    for (double x : {-5.0, 5.0}) {
        module->add(new GeoTransform(GeoTrf::Translate3D(x, 0, 0)));
        module->add(sensor);
    }
    return nodehammer::fromGeoModel(*module);
}
} // namespace

bool checkGeoModel() {
    // The source graph is gone. Both placements must still share one sensor definition.
    const auto [scene, diagnostics] = importModule();
    if (!diagnostics.empty() || scene.nodeCount() != 3 || scene.logVolCount() != 2 ||
        scene.shapeCount() != 2 || scene.materialCount() != 1) {
        return false;
    }
    const auto bytes = nodehammer::toNhb(scene);
    const auto restored = nodehammer::fromNhb(bytes);
    return restored.diags.empty() && nodehammer::toNhb(restored.scene) == bytes;
}
