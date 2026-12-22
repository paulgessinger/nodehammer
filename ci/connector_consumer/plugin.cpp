#include <nodehammer/nhb.hpp>
#include <nodehammer/version.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <vector>

#ifdef _WIN32
#define PLUGIN_EXPORT __declspec(dllexport)
#else
#define PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

extern "C" PLUGIN_EXPORT int run(const char *path) {
    try {
        if (nodehammer::version() != nodehammer::VERSION) {
            std::cerr << "Plugin loaded a different version of the connector\n";
            return 1;
        }
        const auto original = nodehammer::readNhb(path);

        // CTest runs in the consumer's build directory. Leave the input fixture untouched.
        const std::filesystem::path output{"plugin-roundtrip.nhb.zst"};
        constexpr int level = 1;
        nodehammer::writeNhb(original.scene, output, level);
        std::ifstream file(output, std::ios::binary);
        if (!file) {
            std::cerr << "Cannot open " << output << '\n';
            return 1;
        }
        const std::vector<char> contents{std::istreambuf_iterator<char>{file}, {}};
        const auto compressed = std::as_bytes(std::span{contents});
        if (!std::ranges::equal(compressed, nodehammer::toNhbZstd(original.scene, level))) {
            std::cerr << "Connector plugin file and byte encodings differ\n";
            return 1;
        }
        const auto restored = nodehammer::fromNhb(compressed);
        if (original.diags.hasErrors() || restored.diags.hasErrors() ||
            restored.scene.nodeCount() == 0 ||
            nodehammer::toNhb(original.scene) != nodehammer::toNhb(restored.scene)) {
            std::cerr << "Connector plugin failed the NHB round trip\n";
            return 1;
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
