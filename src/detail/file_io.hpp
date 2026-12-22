#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace nodehammer::detail::file_io {

/// Read a file into a byte vector (binary mode).
inline std::vector<std::byte> readFile(const std::filesystem::path &path) {
    std::ifstream f{path, std::ios::binary | std::ios::ate};
    if (!f) {
        throw std::runtime_error("failed to open file: " + path.string());
    }
    const std::streamoff size = f.tellg();
    if (!std::in_range<std::size_t>(size) || !std::in_range<std::streamsize>(size)) {
        throw std::runtime_error("invalid file size: " + path.string());
    }
    f.seekg(0);
    std::vector<std::byte> buf(static_cast<std::size_t>(size));
    if (!f.read(reinterpret_cast<char *>(buf.data()), static_cast<std::streamsize>(size))) {
        throw std::runtime_error("failed to read file: " + path.string());
    }
    return buf;
}

/// Write a byte buffer to a file (binary mode).
inline void writeFile(const std::filesystem::path &path, std::span<const std::byte> data) {
    std::ofstream f{path, std::ios::binary};
    if (!f) {
        throw std::runtime_error("failed to open file for writing: " + path.string());
    }
    f.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    // A buffered write failure may surface only when closing the file.
    f.close();
    if (!f) {
        throw std::runtime_error("failed to write file: " + path.string());
    }
}

} // namespace nodehammer::detail::file_io
