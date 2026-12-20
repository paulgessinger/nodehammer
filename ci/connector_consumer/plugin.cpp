#include <nodehammer/nhb.hpp>
#include <nodehammer/version.hpp>

#include <exception>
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
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            std::cerr << "Cannot open " << path << '\n';
            return 1;
        }
        const std::vector<char> input{std::istreambuf_iterator<char>{file}, {}};
        const auto original = nodehammer::fromNhb(std::as_bytes(std::span{input}));
        const auto compressed = nodehammer::toNhbZstd(original.scene);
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
