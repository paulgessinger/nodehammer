#include <nodehammer/nhb.hpp>
#include <nodehammer/tgeo.hpp>
#pragma once

// Both programs compile this body against the public API, linking either the
// connector shared library or the full library. Compare their .nhb output;
// computed world transforms are checked separately in core.cpp.

#include "geometry.hpp"

#include <cstdio>
#include <cstdlib>

inline int goldenMain(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <out.nhb>\n", argv[0]);
        return EXIT_FAILURE;
    }

    TGeoManager *mgr = makeGoldenGeometry();
    const auto result = nodehammer::fromTGeo(*mgr);

    if (!result.scene.valid()) {
        std::fprintf(stderr, "import produced no scene\n");
        return EXIT_FAILURE;
    }
    if (result.diags.hasErrors()) {
        std::fprintf(stderr, "import reported errors\n");
        return EXIT_FAILURE;
    }

    try {
        nodehammer::writeNhb(result.scene, argv[1]);
    } catch (const nodehammer::Error &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
