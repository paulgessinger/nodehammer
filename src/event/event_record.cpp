#include <nodehammer/event_record.hpp>

#include "diagnostic_codes.hpp"
#include "event_crc.hpp"
#include "event_flatbuffer.hpp"
#include "event_record_internal.hpp"
#include "event_record_validation.hpp"

#include <zstd.h>

#include <cstring>

namespace nodehammer {
namespace {

using namespace detail;
using Bytes = std::span<const std::byte>;
constexpr auto maxPayload = maxEventRecordSize - eventRecordHeaderSize;
constexpr std::string_view magic = "NHE1";
constexpr std::uint8_t flatBufferPayload = 2;

// The fixed envelope can start at any byte in a range response.
template <class T> T integer(Bytes header, std::size_t offset) {
    T value{};
    unsigned shift{};
    for (const auto b : header.subspan(offset, sizeof(T))) {
        value |= std::to_integer<T>(b) << shift;
        shift += 8;
    }
    return value;
}

template <class T> void put(std::vector<std::byte> &out, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        out.push_back(static_cast<std::byte>(value & 255u));
        value >>= 8;
    }
}

struct Header {
    bool compressed{};
    std::size_t stored{}, decoded{};
    std::uint32_t crc{};
};

Header parseHeader(Bytes bytes) {
    if (bytes.size() < eventRecordHeaderSize) {
        malformed("Truncated event record");
    }
    if (std::memcmp(bytes.data(), magic.data(), magic.size()) != 0) {
        if (std::memcmp(bytes.data(), "NHE", 3) == 0) {
            unsupported("Unsupported event record version");
        }
        malformed("Missing event record signature");
    }
    const auto codec = std::to_integer<unsigned>(bytes[4]);
    const auto format = std::to_integer<unsigned>(bytes[5]);
    if (codec > 1 || format != flatBufferPayload || bytes[6] != std::byte{} ||
        bytes[7] != std::byte{}) {
        unsupported("Unsupported event record encoding or flags");
    }
    const auto stored = integer<std::uint64_t>(bytes, 8);
    const auto decoded = integer<std::uint64_t>(bytes, 16);
    if (!stored || !decoded || stored > maxPayload || decoded > maxPayload ||
        (!codec && stored != decoded)) {
        malformed("Invalid event record lengths");
    }
    return {codec == 1, static_cast<std::size_t>(stored), static_cast<std::size_t>(decoded),
            integer<std::uint32_t>(bytes, 24)};
}

} // namespace

std::size_t eventRecordSize(std::span<const std::byte> header) {
    return eventRecordHeaderSize + parseHeader(header).stored;
}

std::vector<std::byte> encodeEventRecord(const EventScene &scene, bool compress) {
    if (!scene.valid()) {
        throw Error(codes::kFatalEmptyEventScene, "Cannot encode an empty EventScene", "NHE1");
    }
    const auto &event = EventAccess::get(scene);
    const auto required_features = validateEvent(event);
    auto payload = encodeEventFlatBuffer(event, required_features);
    Bytes data = std::as_bytes(std::span{payload.data(), payload.size()});
    if (data.size() > maxPayload) {
        malformed("Event payload exceeds the size limit");
    }
    const auto decoded = static_cast<std::uint64_t>(data.size());
    std::vector<std::byte> compressed;
    if (compress) {
        compressed.resize(std::min(maxPayload, ZSTD_compressBound(data.size())));
        const auto n =
            ZSTD_compress(compressed.data(), compressed.size(), data.data(), data.size(), 3);
        if (ZSTD_isError(n)) {
            malformed("Cannot compress event record within the size limit");
        }
        data = std::span{compressed}.first(n);
        payload = {};
    }
    std::vector<std::byte> record;
    record.reserve(eventRecordHeaderSize + data.size());
    for (const auto c : magic) {
        record.push_back(static_cast<std::byte>(c));
    }
    record.push_back(static_cast<std::byte>(compress));
    record.push_back(static_cast<std::byte>(flatBufferPayload));
    put(record, std::uint16_t{0});
    put(record, static_cast<std::uint64_t>(data.size()));
    put(record, decoded);
    put(record, eventCrc32(data));
    record.insert(record.end(), data.begin(), data.end());
    return record;
}

Bytes detail::unpackEventRecord(Bytes record, std::vector<std::byte> &scratch) {
    const auto h = parseHeader(record);
    auto bytes = record.subspan(eventRecordHeaderSize);
    if (bytes.size() != h.stored || eventCrc32(bytes) != h.crc) {
        malformed("Event record length or checksum mismatch");
    }
    if (h.compressed) {
        if (ZSTD_getFrameContentSize(bytes.data(), bytes.size()) != h.decoded ||
            ZSTD_findFrameCompressedSize(bytes.data(), bytes.size()) != bytes.size()) {
            malformed("Expected a single zstd frame of the declared size");
        }
        scratch.resize(h.decoded);
        const auto n = ZSTD_decompress(scratch.data(), scratch.size(), bytes.data(), bytes.size());
        if (ZSTD_isError(n) || n != scratch.size()) {
            malformed("Cannot decompress event record");
        }
        bytes = scratch;
    } else if (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(std::uint64_t)) {
        // Raw records can start at any byte in a range response. The generated
        // FlatBuffer accessors require an aligned base.
        scratch.assign(bytes.begin(), bytes.end());
        bytes = scratch;
    }
    verifyEventFlatBuffer(bytes);
    return bytes;
}

EventScene detail::decodeBudgetedEvent(Bytes record, std::size_t &remaining) {
    std::vector<std::byte> scratch;
    return materializeEvent(unpackEventRecord(record, scratch), remaining);
}

EventScene decodeEventRecord(std::span<const std::byte> record) {
    auto remaining = sceneBudget;
    return detail::decodeBudgetedEvent(record, remaining);
}

} // namespace nodehammer
