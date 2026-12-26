#include <nodehammer/nhb.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace {
void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
void reject(std::span<const std::byte> input) {
    try {
        (void)nodehammer::fromNhb(input);
    } catch (const nodehammer::Error &) {
        return;
    }
    throw std::runtime_error("invalid input was accepted");
}
} // namespace

int main(int argc, char **argv) {
    try {
        require(argc == 3, "expected raw and legacy fixture paths");
        std::ifstream file(argv[1], std::ios::binary);
        require(file.good(), "open fixture");
        const std::vector<char> contents{std::istreambuf_iterator<char>{file}, {}};
        const auto input = std::as_bytes(std::span{contents});
        const auto original = nodehammer::fromNhb(input);
        require(original.scene.nodeCount() == 3, "raw scene count");
        const auto loaded = nodehammer::readNhb(argv[1]);
        require(loaded.diags.empty(), "unexpected raw file diagnostics");
        require(std::ranges::equal(input, nodehammer::toNhb(loaded.scene)), "raw file bytes");

        const auto annotated = nodehammer::withDetectorCatalog(
            loaded.scene, {.alignment = "A",
                           .elements = {{"Si", 9007199254740993ULL, 2}},
                           .idSpecs = {{"Si", "module:48,region:16"}}});
        const auto annotatedRaw = nodehammer::toNhb(annotated);
        const auto annotatedZstd = nodehammer::toNhbZstd(annotated);
        require(nodehammer::detectorRevision(annotatedRaw) ==
                    nodehammer::detectorRevision(annotatedZstd),
                "compressed detector revision");
        const auto readout = nodehammer::detectorCatalog(nodehammer::fromNhb(annotatedZstd).scene);
        require(readout.alignment == "A" && readout.elements.size() == 1 &&
                    readout.elements.front().readout == "Si" &&
                    readout.elements.front().id == 9007199254740993ULL &&
                    readout.elements.front().ordinal == 2 &&
                    readout.idSpecs.at("Si") == "module:48,region:16",
                "annotated sensor placement");

        const auto legacy = nodehammer::readNhb(argv[2]);
        require(legacy.scene.nodeCount() == 99, "legacy scene count");
        require(legacy.diags.size() == 1 && legacy.diags.items().front().code == "NH0107" &&
                    legacy.diags.items().front().context == argv[2],
                "missing legacy file diagnostic or path");
#ifdef __linux__
        // This device opens successfully but rejects writes, including on flush.
        if (std::filesystem::exists("/dev/full")) {
            try {
                nodehammer::writeNhb(original.scene, "/dev/full");
                throw std::runtime_error("write failure was ignored");
            } catch (const nodehammer::Error &error) {
                require(error.code() == "NH0600" && error.context() == "/dev/full",
                        "write failure diagnostic");
            }
        }
#endif
        for (int level : {-1, 3, 9}) {
            const auto compressed = nodehammer::toNhbZstd(original.scene, level);
            require(compressed.size() >= 4 && compressed[0] == std::byte{0x28} &&
                        compressed[1] == std::byte{0xb5} && compressed[2] == std::byte{0x2f} &&
                        compressed[3] == std::byte{0xfd},
                    "zstd frame magic");
            const auto restored = nodehammer::fromNhb(compressed);
            require(restored.scene.nodeCount() == 3, "compressed scene count");
            require(nodehammer::toNhb(restored.scene) == nodehammer::toNhb(original.scene),
                    "roundtrip bytes");
            reject(std::span{compressed}.first(compressed.size() / 2));
        }
        reject({});
        reject(input.first(4));
        const std::byte invalid[] = {std::byte{0x28}, std::byte{0xb5}, std::byte{0x2f},
                                     std::byte{0xfd}};
        reject(invalid);
        try {
            (void)nodehammer::toNhbZstd(nodehammer::SemanticScene{});
            throw std::runtime_error("empty handle accepted");
        } catch (const nodehammer::Error &) {
        }
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
