#pragma once

#include <nodehammer/diagnostics.hpp>

#include <filesystem>
#include <random>
#include <string>
#include <string_view>

#ifdef __EMSCRIPTEN__
#include <unistd.h>
#endif

namespace nodehammer::detail {

/// Stage a complete file next to the destination. Linking the closed file
/// atomically refuses a destination created while the producer was running.
/// A filesystem without hard links must fail before publishing any bytes.
template <typename Write>
void writeNewFile(const std::filesystem::path &output, std::string_view code, Write write) {
    namespace fs = std::filesystem;
    try {
        if (output.empty() || fs::exists(fs::symlink_status(output))) {
            throw Error{code, "Expected a new output file", output.string()};
        }
        const auto directory =
            output.parent_path() / (".nh-write-" + std::to_string(std::random_device{}()));
        const auto temporary = directory / "output";
        if (!fs::create_directory(directory)) {
            throw Error{code, "Could not stage output file", output.string()};
        }
        struct Cleanup {
            const fs::path &file;
            const fs::path &directory;
            ~Cleanup() {
                std::error_code ignored;
                fs::remove(file, ignored);
#ifdef __EMSCRIPTEN__
                // NODERAWFS on macOS reports EPERM for unlink(directory).
                // musl remove() only retries with rmdir() on EISDIR.
                ::rmdir(directory.c_str());
#else
                fs::remove(directory, ignored);
#endif
            }
        } cleanup{temporary, directory};
        write(temporary);
        fs::create_hard_link(temporary, output);
    } catch (const Error &) {
        throw;
    } catch (const std::exception &e) {
        throw Error{code, e.what(), output.string()};
    }
}

} // namespace nodehammer::detail
