#pragma once

#include <nodehammer/event_record.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nodehammer {

/// Experimental indexed NHE recording. Offsets and lengths refer to stored
/// bytes. The ordinal is the position in the index, even for repeated keys.
struct EventIndexEntry {
    std::uint64_t offset{};
    std::uint64_t length{};
    std::uint32_t checksum{};
    std::string key;
    std::optional<std::string> runNumber, eventNumber;
};
using EventIndex = std::vector<EventIndexEntry>;
inline constexpr std::size_t eventFooterSize = 32;
inline constexpr std::size_t maxEventIndexSize = 64u << 20;

/// For asynchronous readers, pass just the index and footer, plus the total
/// recording size. The selected record is then checked against its entry.
[[nodiscard]] NH_API EventIndex decodeEventIndex(std::span<const std::byte> tail,
                                                 std::uint64_t fileSize);
[[nodiscard]] NH_API EventScene decodeIndexedEvent(const EventIndexEntry &entry,
                                                   std::span<const std::byte> record);

/// Immutable source. ReadAt must return exactly the requested bytes or throw.
class EventRecording {
  public:
    using ReadAt = std::function<std::vector<std::byte>(std::uint64_t, std::size_t)>;
    NH_API explicit EventRecording(const std::filesystem::path &path);
    NH_API EventRecording(std::uint64_t size, ReadAt readAt);
    [[nodiscard]] const EventIndex &index() const noexcept { return index_; }
    [[nodiscard]] NH_API std::vector<std::byte> record(std::size_t ordinal) const;
    [[nodiscard]] NH_API EventScene read(std::size_t ordinal) const;
    /// One contiguous read. Limits apply to both stored and decoded payloads.
    [[nodiscard]] NH_API std::vector<EventScene> readRange(std::size_t first, std::size_t count,
                                                           std::size_t budget = 128u << 20) const;

  private:
    ReadAt read_;
    EventIndex index_;
    void load(std::uint64_t size);
};

/// Opens a new recording, truncating path. Call finish() explicitly to
/// append the index and footer. Interrupted files retain complete records.
class EventRecordingWriter {
  public:
    NH_API explicit EventRecordingWriter(const std::filesystem::path &path, bool compress = true);
    NH_API ~EventRecordingWriter();
    EventRecordingWriter(const EventRecordingWriter &) = delete;
    EventRecordingWriter &operator=(const EventRecordingWriter &) = delete;
    NH_API void append(const EventScene &scene);
    /// Validate and write an existing record without recompression.
    NH_API void appendRecord(std::span<const std::byte> record);
    NH_API void finish();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct EventRecovery {
    enum class Stop { EndOfFile, Index, PartialHeader, PartialPayload };
    std::size_t recovered;
    std::uint64_t stopOffset;
    std::uint64_t discardedBytes;
    Stop reason{Stop::EndOfFile};
};

/// Rebuild an index in a new file from complete records, ignoring a
/// truncated last record. Corrupt complete records are errors.
[[nodiscard]] NH_API EventRecovery recoverEventRecording(const std::filesystem::path &input,
                                                         const std::filesystem::path &output);

} // namespace nodehammer
