#include <nodehammer/diagnostics.hpp>
#include <nodehammer/event_recording.hpp>

#include "detail/write_new_file.hpp"
#include "diagnostic_codes.hpp"
#include "event/event_crc.hpp"
#include "event/event_data.hpp"
#include "event/event_identity.hpp"
#include "event/event_record_internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>

namespace nodehammer {
namespace {

using Bytes = std::span<const std::byte>;
using Buffer = std::vector<std::byte>;
constexpr std::size_t maxEntries = 1'000'000;
constexpr auto absent = std::numeric_limits<std::uint32_t>::max();

[[noreturn]] void fail(const char *message) { throw Error(codes::kFatalEventRecording, message); }

struct Cursor {
    Bytes bytes;
    Bytes take(std::size_t n) {
        if (n > bytes.size()) {
            fail("Truncated NHE index");
        }
        const auto result = bytes.first(n);
        bytes = bytes.subspan(n);
        return result;
    }
    template <typename T> T integer() {
        T result{};
        unsigned shift{};
        for (auto byte : take(sizeof(T))) {
            result |= std::to_integer<T>(byte) << shift;
            shift += 8;
        }
        return result;
    }
    std::optional<std::string> text() {
        const auto length = integer<std::uint32_t>();
        if (length == absent) {
            return std::nullopt;
        }
        auto value = take(length);
        if (!detail::validEventIdentity(
                {reinterpret_cast<const char *>(value.data()), value.size()})) {
            fail("Invalid NHE index string");
        }
        return std::string(reinterpret_cast<const char *>(value.data()), value.size());
    }
};

template <typename T> void put(Buffer &out, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        out.push_back(static_cast<std::byte>(value & 255u));
        value >>= 8;
    }
}

void putText(Buffer &out, const std::optional<std::string> &text) {
    if (!text) {
        put(out, absent);
        return;
    }
    if (text->size() > maxEventIndexSize || !detail::validEventIdentity(*text)) {
        fail("Invalid NHE index string");
    }
    put(out, static_cast<std::uint32_t>(text->size()));
    const auto bytes = std::as_bytes(std::span{*text});
    out.insert(out.end(), bytes.begin(), bytes.end());
}

struct Footer {
    std::uint64_t offset, length;
    std::uint32_t count, checksum;
};

Footer readFooter(Bytes footer, std::uint64_t fileSize) {
    if (footer.size() != eventFooterSize || fileSize < eventFooterSize ||
        std::memcmp(footer.data(), "NHT1", 4) != 0) {
        fail("Missing NHE footer");
    }
    Cursor cur{footer.subspan(4)};
    if (cur.integer<std::uint32_t>() != 0) {
        fail("Unsupported NHE footer flags");
    }
    const Footer result{cur.integer<std::uint64_t>(), cur.integer<std::uint64_t>(),
                        cur.integer<std::uint32_t>(), cur.integer<std::uint32_t>()};
    const auto end = fileSize - eventFooterSize;
    if (result.offset > end || result.length != end - result.offset ||
        result.length > maxEventIndexSize || result.count > maxEntries ||
        result.length < 4 + 32ull * result.count) {
        fail("Invalid NHE footer bounds");
    }
    return result;
}

void verify(const EventIndexEntry &entry, Bytes record) {
    detail::verifyEventRange(record, entry.length, entry.checksum);
}

struct Input {
    std::ifstream stream;
    std::uint64_t size;
    std::mutex mutex;
    explicit Input(const std::filesystem::path &path)
        : stream(path, std::ios::binary | std::ios::ate) {
        const auto end = stream.tellg();
        if (end < 0) {
            fail("Cannot open NHE recording");
        }
        size = static_cast<std::uint64_t>(end);
    }

    Buffer read(std::uint64_t offset, std::size_t length) {
        if (offset > size || length > size - offset) {
            fail("NHE read outside file");
        }
        const std::lock_guard lock{mutex};
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset));
        Buffer out(length);
        if (!stream.read(reinterpret_cast<char *>(out.data()),
                         static_cast<std::streamsize>(length))) {
            fail("Short read from NHE recording");
        }
        return out;
    }
};

} // namespace

EventIndex decodeEventIndex(Bytes tail, std::uint64_t fileSize) {
    if (tail.size() < eventFooterSize) {
        fail("Missing NHE index");
    }
    const auto footer = readFooter(tail.last(eventFooterSize), fileSize);
    const auto data = tail.first(tail.size() - eventFooterSize);
    if (data.size() != footer.length || detail::eventCrc32(data) != footer.checksum) {
        fail("NHE index checksum or length mismatch");
    }
    Cursor cur{data};
    if (std::memcmp(cur.take(4).data(), "NHI1", 4) != 0) {
        fail("Invalid NHE index tag");
    }
    EventIndex index;
    index.reserve(footer.count);
    std::uint64_t next{};
    for (std::size_t i = 0; i < footer.count; ++i) {
        const auto offset = cur.integer<std::uint64_t>();
        const auto length = cur.integer<std::uint64_t>();
        const auto checksum = cur.integer<std::uint32_t>();
        if (offset != next || length < eventRecordHeaderSize || length > maxEventRecordSize ||
            length > footer.offset - next) {
            fail("Invalid NHE record range");
        }
        auto key = cur.text();
        if (!key || key->empty()) {
            fail("Missing NHE event key");
        }
        index.push_back({offset, length, checksum, std::move(*key), cur.text(), cur.text()});
        next += length;
    }
    if (next != footer.offset || !cur.bytes.empty()) {
        fail("Unexpected data in NHE index");
    }
    return index;
}

void detail::verifyEventRange(Bytes record, std::uint64_t length, std::uint32_t checksum) {
    if (length != record.size() || eventRecordSize(record) != length ||
        eventCrc32(record) != checksum) {
        fail("NHE record does not match the index");
    }
}

void detail::verifyEventIdentity(const EventIndexEntry &entry, const EventScene &scene) {
    if (entry.key != scene.key() || entry.runNumber != scene.runNumber() ||
        entry.eventNumber != scene.eventNumber()) {
        fail("NHE event identity mismatch");
    }
}

EventScene decodeIndexedEvent(const EventIndexEntry &entry, Bytes record) {
    verify(entry, record);
    auto scene = decodeEventRecord(record);
    detail::verifyEventIdentity(entry, scene);
    return scene;
}

EventRecording::EventRecording(const std::filesystem::path &path) {
    auto input = std::make_shared<Input>(path);
    read_ = [input](auto offset, auto length) { return input->read(offset, length); };
    load(input->size);
}

EventRecording::EventRecording(std::uint64_t size, ReadAt readAt) : read_(std::move(readAt)) {
    load(size);
}

void EventRecording::load(std::uint64_t size) {
    if (!read_ || size < eventFooterSize) {
        fail("Missing NHE recording");
    }
    const auto bytes = read_(size - eventFooterSize, eventFooterSize);
    const auto footer = readFooter(bytes, size);
    auto tail = read_(footer.offset, static_cast<std::size_t>(footer.length));
    if (tail.size() != footer.length) {
        fail("Short NHE index read");
    }
    tail.insert(tail.end(), bytes.begin(), bytes.end());
    index_ = decodeEventIndex(tail, size);
}

std::vector<std::byte> EventRecording::record(std::size_t ordinal) const {
    if (ordinal >= index_.size()) {
        fail("Invalid NHE ordinal");
    }
    const auto &entry = index_.at(ordinal);
    auto bytes = read_(entry.offset, static_cast<std::size_t>(entry.length));
    verify(entry, bytes);
    return bytes;
}

EventScene EventRecording::read(std::size_t ordinal) const {
    if (ordinal >= index_.size()) {
        fail("Invalid NHE ordinal");
    }
    const auto &entry = index_.at(ordinal);
    return decodeIndexedEvent(entry, read_(entry.offset, static_cast<std::size_t>(entry.length)));
}

std::vector<EventScene> EventRecording::readRange(std::size_t first, std::size_t count,
                                                  std::size_t budget) const {
    if (first > index_.size() || count > index_.size() - first) {
        fail("Invalid NHE range");
    }
    if (!count) {
        return {};
    }
    const auto offset = index_.at(first).offset;
    const auto &last = index_.at(first + count - 1);
    const auto length = last.offset + last.length - offset;
    if (length > budget) {
        fail("NHE range exceeds transfer budget");
    }
    const auto bytes = read_(offset, static_cast<std::size_t>(length));
    if (bytes.size() != length) {
        fail("Short NHE range read");
    }
    std::vector<EventScene> scenes;
    auto remaining = budget;
    for (auto i = first; i < first + count; ++i) {
        const auto &entry = index_.at(i);
        const auto data = Bytes{bytes}.subspan(static_cast<std::size_t>(entry.offset - offset),
                                               static_cast<std::size_t>(entry.length));
        Cursor header{data.subspan(16)};
        const auto decoded = header.integer<std::uint64_t>();
        if (decoded > budget) {
            fail("NHE range exceeds decode budget");
        }
        budget -= static_cast<std::size_t>(decoded);
        verify(entry, data);
        auto scene = detail::decodeBudgetedEvent(data, remaining);
        detail::verifyEventIdentity(entry, scene);
        scenes.push_back(std::move(scene));
    }
    return scenes;
}

namespace {

struct RecordingIndex {
    Buffer entries{std::byte{'N'}, std::byte{'H'}, std::byte{'I'}, std::byte{'1'}};
    std::uint64_t offset{};
    std::uint32_t count{};
    void append(const EventScene &scene, Bytes bytes) {
        if (count >= maxEntries) {
            fail("Cannot append to NHE recording");
        }
        Buffer entry;
        put(entry, offset);
        put(entry, static_cast<std::uint64_t>(bytes.size()));
        put(entry, detail::eventCrc32(bytes));
        if (scene.key().empty()) {
            fail("Missing NHE event key");
        }
        putText(entry, scene.key());
        putText(entry, scene.runNumber());
        putText(entry, scene.eventNumber());
        if (entry.size() > maxEventIndexSize - entries.size()) {
            fail("NHE index too large");
        }
        entries.insert(entries.end(), entry.begin(), entry.end());
        offset += bytes.size();
        ++count;
    }
    Buffer footer() const {
        Buffer footer;
        for (char c : std::string_view{"NHT1"}) {
            footer.push_back(static_cast<std::byte>(c));
        }
        put(footer, std::uint32_t{0});
        put(footer, offset);
        put(footer, static_cast<std::uint64_t>(entries.size()));
        put(footer, count);
        put(footer, detail::eventCrc32(entries));
        return footer;
    }
};

} // namespace

std::vector<std::byte> detail::encodeEventExample(const EventScene &scene) {
    auto bytes = encodeEventRecord(scene);
    RecordingIndex index;
    index.append(scene, bytes);
    const auto footer = index.footer();
    bytes.insert(bytes.end(), index.entries.begin(), index.entries.end());
    bytes.insert(bytes.end(), footer.begin(), footer.end());
    return bytes;
}

struct EventRecordingWriter::Impl {
    std::ofstream out;
    RecordingIndex index;
    bool compress;
    bool closed{};
    Impl(const std::filesystem::path &path, bool compressed)
        : out(path, std::ios::binary | std::ios::trunc), compress(compressed) {
        if (!out) {
            fail("Cannot create NHE recording");
        }
    }
    void write(Bytes bytes) {
        if (!out.write(reinterpret_cast<const char *>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()))) {
            fail("NHE write failed");
        }
    }
    void append(const EventScene &scene, Bytes bytes) {
        if (closed || !out) {
            fail("Cannot append to NHE recording");
        }
        index.append(scene, bytes);
        write(bytes);
        if (!out.flush()) {
            fail("NHE record flush failed");
        }
    }
};

EventRecordingWriter::EventRecordingWriter(const std::filesystem::path &path, bool compress)
    : impl_(std::make_unique<Impl>(path, compress)) {}
EventRecordingWriter::~EventRecordingWriter() = default;
void EventRecordingWriter::append(const EventScene &scene) {
    impl_->append(scene, encodeEventRecord(scene, impl_->compress));
}
void EventRecordingWriter::appendRecord(Bytes record) {
    impl_->append(decodeEventRecord(record), record);
}
void EventRecordingWriter::finish() {
    auto &file = *impl_;
    if (file.closed || !file.out) {
        fail("Cannot finish NHE recording");
    }
    file.closed = true;
    file.write(file.index.entries);
    file.write(file.index.footer());
    file.out.close();
    if (!file.out) {
        fail("Could not finalize NHE recording");
    }
}

namespace {

// A damaged NHE1 tag or length can look like an index or a torn record.
// Check the boundary against the footer if one survived the interruption.
void verifyRecoveryStop(Input &source, const EventRecovery &result,
                        const std::filesystem::path &temporary) {
    auto offset = result.stopOffset;
    if (source.size >= eventFooterSize) {
        const auto bytes = source.read(source.size - eventFooterSize, eventFooterSize);
        std::optional<Footer> footer;
        try {
            footer = readFooter(bytes, source.size);
        } catch (const Error &) {
            // A missing or torn footer is expected after an interrupted write.
        }
        if (footer) {
            if (footer->offset != offset || result.reason != EventRecovery::Stop::Index) {
                fail("NHE recovery boundary does not match the recorded index offset");
            }
            return;
        }
    }
    if (result.reason != EventRecovery::Stop::Index) {
        return;
    }
    // Without a footer the available index must match the one we built.
    Input rebuilt(temporary);
    if (source.size > rebuilt.size) {
        fail("Unexpected data following NHE index");
    }
    const auto end = std::min(source.size, rebuilt.size - eventFooterSize);
    while (offset < end) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(end - offset, 65536));
        if (source.read(offset, count) != rebuilt.read(offset, count)) {
            fail("Damaged NHE record tag or incomplete index mismatch");
        }
        offset += count;
    }
}

} // namespace

EventRecovery recoverEventRecording(const std::filesystem::path &input,
                                    const std::filesystem::path &output) {
    using Stop = EventRecovery::Stop;
    Input source(input);
    EventRecovery result{};
    detail::writeNewFile(output, codes::kFatalEventRecording, [&](const auto &temporary) {
        EventRecordingWriter writer(temporary);
        while (result.stopOffset < source.size) {
            const auto remaining = source.size - result.stopOffset;
            const auto header =
                source.read(result.stopOffset, static_cast<std::size_t>(std::min<std::uint64_t>(
                                                   remaining, eventRecordHeaderSize)));
            const auto tag = std::min<std::size_t>(header.size(), 4);
            if (tag == 4 && std::memcmp(header.data(), "NHI1", tag) == 0) {
                result.reason = Stop::Index;
                break;
            }
            if (std::memcmp(header.data(), "NHE1", tag) != 0 &&
                std::memcmp(header.data(), "NHI1", tag) != 0) {
                fail("Damaged or unsupported NHE record tag");
            }
            if (header.size() < eventRecordHeaderSize) {
                result.reason = Stop::PartialHeader;
                break;
            }
            const auto length = eventRecordSize(header);
            if (length > remaining) {
                result.reason = Stop::PartialPayload;
                break;
            }
            writer.appendRecord(source.read(result.stopOffset, length));
            result.stopOffset += length;
            ++result.recovered;
        }
        if (!result.recovered) {
            fail("No complete NHE records to recover");
        }
        writer.finish();
        verifyRecoveryStop(source, result, temporary);
    });
    result.discardedBytes = source.size - result.stopOffset;
    return result;
}

} // namespace nodehammer
