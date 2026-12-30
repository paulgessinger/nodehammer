#pragma once

#include <viewer/byte_buffer.hpp>

#include <nodehammer/event_recording.hpp>

#include <stdexcept>
#include <utility>

namespace nodehammer::viewer {

/// Pin one immutable snapshot of an indexed archive member across a project
/// edit or seek. Only the requested record is copied out of the byte buffer.
inline EventRecording projectRecording(ByteBuffer bytes) {
    const auto size = bytes.size();
    return EventRecording(size, [bytes = std::move(bytes)](std::uint64_t offset, std::size_t n) {
        if (offset > bytes.size() || n > bytes.size() - offset) {
            throw std::runtime_error("Invalid project recording range");
        }
        auto slice = bytes.span().subspan(static_cast<std::size_t>(offset), n);
        return std::vector<std::byte>(slice.begin(), slice.end());
    });
}

} // namespace nodehammer::viewer
