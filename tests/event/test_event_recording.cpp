#include "detail/file_io.hpp"
#include "event/event_crc.hpp"
#include "event/event_record_internal.hpp"
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_recording.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <limits>
#include <random>
#include <utility>

namespace {
using namespace nodehammer;
using detail::file_io::readFile;
using detail::file_io::writeFile;
using Bytes = std::vector<std::byte>;
using View = std::span<const std::byte>;
using Request = std::pair<std::uint64_t, std::size_t>;
namespace fs = std::filesystem;

struct Files {
    const fs::path directory =
        fs::temp_directory_path() / ("nh_recording_" + std::to_string(std::random_device{}()));
    const fs::path input = directory / "input.nhe";
    const fs::path output = directory / "recovered.nhe";
    Files() { REQUIRE(fs::create_directory(directory)); }
    ~Files() {
        std::error_code ec;
        fs::remove_all(directory, ec);
    }
};

struct Source {
    Bytes data;
    std::vector<Request> requests{};
    Bytes operator()(std::uint64_t offset, std::size_t length) {
        requests.emplace_back(offset, length);
        REQUIRE(offset <= data.size());
        REQUIRE(length <= data.size() - offset);
        const auto part = View{data}.subspan(static_cast<std::size_t>(offset), length);
        return {part.begin(), part.end()};
    }
};

template <typename T> void put(Bytes &bytes, std::size_t offset, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes.at(offset + i) = static_cast<std::byte>((value >> (8 * i)) & 255u);
    }
}

void sealIndex(Bytes &tail) {
    put(tail, tail.size() - 4, detail::eventCrc32(View{tail}.first(tail.size() - eventFooterSize)));
}

template <class F> void rejectsRecording(F action) {
    try {
        action();
        FAIL("Invalid recording accepted");
    } catch (const Error &e) {
        CHECK(e.code() == "NH1413");
    }
}

} // namespace

TEST_CASE("A bundled example is a complete single-event NHE recording", "[event][nhe]") {
    EventBuilder builder{"sample", {.runNumber = "04", .eventNumber = "17"}};
    builder.setDetectorRevision("tracker/A");
    const auto hit = builder.hits("hits").add({.position = Vec3{1., 2., 3.}});
    builder.tracks("tracks").add().addHit(hit);
    builder.hits("hidden").add({.element = DetectorElementKey{"strips", 7}});
    const auto scene = builder.finish();
    Source source{detail::encodeEventExample(scene)};
    const EventRecording recording(source.data.size(), std::ref(source));
    REQUIRE(recording.index().size() == 1);
    CHECK(recording.index().front().key == "sample");
    CHECK(recording.index().front().runNumber == "04");
    CHECK(recording.index().front().eventNumber == "17");
    CHECK(encodeEventRecord(recording.read(0), false) == encodeEventRecord(scene, false));
    const Files files;
    EventRecordingWriter writer(files.input);
    writer.append(scene);
    writer.finish();
    CHECK(readFile(files.input) == source.data);
}

TEST_CASE("NHE recording flushes each append and retains exact bytes and repeated keys",
          "[event][nhe]") {
    const Files files;
    const auto first =
        EventBuilder("run/3", {.runNumber = "0009", .eventNumber = "18446744073709551615"})
            .finish();
    const auto second = EventBuilder("run/3", {.eventNumber = ""}).finish();
    const auto raw = encodeEventRecord(first, false);
    const auto compressed = encodeEventRecord(second);
    EventRecordingWriter writer(files.input, false);
    writer.append(first);
    CHECK(readFile(files.input) == raw);
    CHECK_THROWS_AS(EventRecording{files.input}, Error);
    CHECK_THROWS_AS(writer.appendRecord(View{compressed}.first(compressed.size() - 1)), Error);
    writer.appendRecord(compressed);
    auto prefix = raw;
    prefix.insert(prefix.end(), compressed.begin(), compressed.end());
    CHECK(readFile(files.input) == prefix);
    writer.finish();
    rejectsRecording([&] { writer.finish(); });
    rejectsRecording([&] { writer.append(first); });
    rejectsRecording([&] { writer.appendRecord(compressed); });

    const EventRecording recording(files.input);
    const auto &index = recording.index();
    REQUIRE(index.size() == 2);
    CHECK(index.front().offset == 0);
    CHECK(index.front().length == raw.size());
    CHECK(index.front().checksum == detail::eventCrc32(raw));
    CHECK(index.front().key == index.back().key);
    CHECK(index.front().runNumber == "0009");
    CHECK(index.front().eventNumber == "18446744073709551615");
    CHECK(index.back().offset == raw.size());
    CHECK(index.back().length == compressed.size());
    CHECK_FALSE(index.back().runNumber);
    CHECK(index.back().eventNumber == "");
    CHECK(recording.record(1) == compressed);
    CHECK(recording.record(0) == raw);
    CHECK(recording.read(1).eventNumber() == "");
    const auto data = readFile(files.input);
    const auto fetched = decodeEventIndex(View{data}.subspan(prefix.size()), data.size());
    REQUIRE(fetched.size() == 2);
    CHECK(decodeIndexedEvent(fetched.front(), raw).key() == first.key());
}

TEST_CASE("NHE recording permits empty indexes and empty end ranges", "[event][nhe]") {
    const Files files;
    EventRecordingWriter(files.input).finish();
    const EventRecording recording(files.input);
    CHECK(recording.index().empty());
    CHECK(recording.readRange(0, 0, 0).empty());
    rejectsRecording([&] { (void)recording.read(0); });
    rejectsRecording([&] { (void)recording.record(0); });
    rejectsRecording([&] { (void)recording.readRange(1, 0); });
    rejectsRecording([&] { (void)recording.readRange(0, 1); });
    rejectsRecording([&] { (void)recoverEventRecording(files.input, files.output); });
    CHECK_FALSE(fs::exists(files.output));
}

TEST_CASE("NHE recording fetches only the footer, index and requested contiguous records",
          "[event][nhe]") {
    const Files files;
    EventRecordingWriter writer(files.input);
    const auto a = encodeEventRecord(EventBuilder{"a"}.finish());
    const auto b = encodeEventRecord(EventBuilder{"b"}.finish(), false);
    const auto c = encodeEventRecord(EventBuilder{"c"}.finish());
    for (const auto *bytes : {&a, &b, &c}) {
        writer.appendRecord(*bytes);
    }
    writer.finish();

    Source source{readFile(files.input)};
    const auto footer = source.data.size() - eventFooterSize;
    const auto index = a.size() + b.size() + c.size();
    const EventRecording recording(source.data.size(), std::ref(source));
    CHECK(source.requests ==
          std::vector<Request>{{footer, eventFooterSize}, {index, footer - index}});
    source.requests.clear();
    CHECK(recording.read(2).key() == "c");
    CHECK(recording.record(0) == a);
    const auto range = recording.readRange(1, 2);
    REQUIRE(range.size() == 2);
    CHECK(range.front().key() == "b");
    CHECK(range.back().key() == "c");
    CHECK(source.requests == std::vector<Request>{{a.size() + b.size(), c.size()},
                                                  {0, a.size()},
                                                  {a.size(), b.size() + c.size()}});
    source.requests.clear();
    CHECK(recording.readRange(3, 0).empty());
    rejectsRecording(
        [&] { (void)recording.readRange(1, std::numeric_limits<std::size_t>::max()); });
    rejectsRecording([&] { (void)recording.readRange(1, 2, b.size() + c.size() - 1); });
    CHECK(source.requests.empty());

    // Both records fit the transfer and decoded payload budgets. Only one
    // expanded scene fits, so the retained allocation budget must be shared.
    CHECK(recording.readRange(1, 1, 1500).size() == 1);
    CHECK_THROWS_AS(recording.readRange(1, 2, 1500), Error);
    source.data.at(a.size() + b.size() - 1) ^= std::byte{1};
    rejectsRecording([&] { (void)recording.read(1); });
    rejectsRecording([&] { (void)recording.record(1); });
    rejectsRecording([&] { (void)recording.readRange(0, 3); });
    CHECK(recording.record(2) == c);
}

TEST_CASE("NHE recording charges calorimeter contributions at their own row size", "[event][nhe]") {
    const Files files;
    EventBuilder builder{"sample"};
    auto steps = builder.caloContributions("steps");
    for (int i = 0; i < 8; ++i) {
        steps.add({.energy = 1.5, .stepPosition = Vec3{1, 2, 3}, .pdg = 11});
    }
    EventRecordingWriter writer(files.input);
    writer.append(builder.finish());
    writer.finish();
    const EventRecording recording(files.input);
    // Root, key, collection, collection name and eight contribution rows.
    constexpr std::size_t budget = 1024 + 6 + 96 + 5 + 8 * 192;
    CHECK(recording.readRange(0, 1, budget).front().key() == "sample");
    CHECK_THROWS_AS(recording.readRange(0, 1, budget - 1), Error);
}

TEST_CASE("NHE recording bounds decoded payload size even for highly compressed records",
          "[event][nhe]") {
    const Files files;
    EventBuilder builder{"sample"};
    builder.setAttributes({{"label", {std::string(8192, 'x')}}});
    EventRecordingWriter writer(files.input);
    writer.append(builder.finish());
    writer.finish();
    const EventRecording recording(files.input);
    REQUIRE(recording.record(0).size() < 4096);
    rejectsRecording([&] { (void)recording.readRange(0, 1, 4096); });
    CHECK(recording.readRange(0, 1, 16384).front().key() == "sample");
}

TEST_CASE("NHE recording rejects short reads and oversized indexes before fetching data",
          "[event][nhe]") {
    const Files files;
    EventRecordingWriter writer(files.input);
    writer.append(EventBuilder{"x"}.finish());
    writer.finish();
    Source source{readFile(files.input)};
    const auto size = source.data.size();
    const auto footer = size - eventFooterSize;
    const auto index = eventRecordSize(source.data);
    for (const auto offset : {footer, index, std::size_t{0}}) {
        CAPTURE(offset);
        auto shortRead = [&](std::uint64_t at, std::size_t length) {
            return source(at, at == offset ? length - 1 : length);
        };
        if (offset > 0) {
            rejectsRecording([&] { (void)EventRecording{size, shortRead}; });
        } else {
            const EventRecording recording(size, shortRead);
            rejectsRecording([&] { (void)recording.readRange(0, 1); });
            rejectsRecording([&] { (void)recording.record(0); });
            rejectsRecording([&] { (void)recording.read(0); });
        }
    }

    constexpr auto tooLarge = std::uint64_t{maxEventIndexSize} + 1;
    put(source.data, footer + 16, tooLarge);
    unsigned calls{};
    const auto read = [&](std::uint64_t offset, std::size_t length) {
        ++calls;
        REQUIRE(offset == index + tooLarge);
        REQUIRE(length == eventFooterSize);
        return source(footer, length);
    };
    rejectsRecording([&] { (void)EventRecording{index + tooLarge + eventFooterSize, read}; });
    CHECK(calls == 1);
}

TEST_CASE("NHE recording verifies index framing, checksums, ranges and UTF-8 identities",
          "[event][nhe]") {
    const Files files;
    EventRecordingWriter writer(files.input);
    writer.append(EventBuilder{"k", {.runNumber = "r", .eventNumber = "n"}}.finish());
    writer.finish();
    const auto data = readFile(files.input);
    const auto offset = eventRecordSize(data);
    const Bytes original(data.begin() + static_cast<std::ptrdiff_t>(offset), data.end());
    const auto footer = original.size() - eventFooterSize;
    // NHI1, one 20-byte fixed entry prefix, then three length-prefixed bytes.
    constexpr std::size_t key = 4 + 20 + 4;
    constexpr auto run = key + 5;
    constexpr auto event = run + 5;
    REQUIRE(footer == event + 1);
    auto invalid = [&](const Bytes &tail) {
        rejectsRecording([&] { (void)decodeEventIndex(tail, data.size()); });
    };
    for (const auto i : {footer, footer + 4, footer + 8, footer + 16, footer + 24, footer + 28}) {
        CAPTURE(i);
        auto tail = original;
        tail.at(i) ^= std::byte{1};
        invalid(tail);
    }
    // Recompute the checksum to exercise the parser on an otherwise intact index.
    for (const auto i :
         {std::size_t{0}, std::size_t{4}, std::size_t{12}, key - 4, key, run, event}) {
        CAPTURE(i);
        auto tail = original;
        tail.at(i) = (i == key ? std::byte{} : std::byte{0xff});
        sealIndex(tail);
        invalid(tail);
    }
    for (const auto i : {key, run, event}) {
        CAPTURE(i);
        auto tail = original;
        tail.at(i) = std::byte{'z'};
        sealIndex(tail);
        const auto entries = decodeEventIndex(tail, data.size());
        REQUIRE(entries.size() == 1);
        rejectsRecording(
            [&] { (void)decodeIndexedEvent(entries.front(), View{data}.first(offset)); });
        Source source{data};
        std::ranges::copy(tail, source.data.end() - static_cast<std::ptrdiff_t>(tail.size()));
        const EventRecording recording(source.data.size(), std::ref(source));
        rejectsRecording([&] { (void)recording.read(0); });
        rejectsRecording([&] { (void)recording.readRange(0, 1); });
    }
}

TEST_CASE("NHE recording seeks past 4 GiB without downloading earlier events", "[event][nhe]") {
    // Simulate 33 unrequested 128 MiB events, then a small real record. The
    // index is built explicitly so no large allocations or sparse files are needed.
    const auto record = encodeEventRecord(EventBuilder{"k"}.finish());
    constexpr std::uint64_t stride = 128u << 20;
    constexpr std::uint32_t skipped = 33;
    constexpr std::size_t row = 33; // one-byte key and absent run/event numbers
    constexpr std::size_t indexSize = 4 + (skipped + 1) * row;
    constexpr auto start = skipped * stride;
    const auto indexOffset = start + record.size();
    const auto footerOffset = indexOffset + indexSize;
    Bytes tail(indexSize + eventFooterSize);
    put(tail, 0, std::uint32_t{0x3149484e}); // NHI1
    for (std::uint32_t i = 0; i <= skipped; ++i) {
        const auto pos = 4 + row * i;
        put(tail, pos, i * stride);
        put(tail, pos + 8, i == skipped ? record.size() : stride);
        put(tail, pos + 16, i == skipped ? detail::eventCrc32(record) : std::uint32_t{});
        put(tail, pos + 20, std::uint32_t{1});
        tail.at(pos + 24) = std::byte{'k'};
        put(tail, pos + 25, std::numeric_limits<std::uint64_t>::max());
    }
    put(tail, indexSize, std::uint32_t{0x3154484e}); // NHT1
    put(tail, indexSize + 8, indexOffset);
    put(tail, indexSize + 16, std::uint64_t{indexSize});
    put(tail, indexSize + 24, skipped + 1);
    sealIndex(tail);
    std::vector<Request> requests;
    const auto read = [&](std::uint64_t offset, std::size_t length) -> Bytes {
        requests.emplace_back(offset, length);
        if (offset == footerOffset) {
            return {tail.end() - eventFooterSize, tail.end()};
        }
        if (offset == indexOffset) {
            return {tail.begin(), tail.begin() + indexSize};
        }
        REQUIRE(offset == start);
        return record;
    };
    const EventRecording recording(footerOffset + eventFooterSize, read);
    REQUIRE(recording.index().size() == skipped + 1);
    CHECK(recording.index().back().offset == start);
    rejectsRecording([&] { (void)recording.readRange(0, skipped + 1); });
    CHECK(recording.record(skipped) == record);
    CHECK(recording.readRange(skipped, 1).front().key() == "k");
    CHECK(requests == std::vector<Request>{{footerOffset, eventFooterSize},
                                           {indexOffset, indexSize},
                                           {start, record.size()},
                                           {start, record.size()}});
}

#ifndef __EMSCRIPTEN__
// MEMFS cannot publish the staged output with a hard link.
TEST_CASE("NHE recovery reports precise boundaries and rebuilds the exact complete prefix",
          "[event][nhe]") {
    using Stop = EventRecovery::Stop;
    const Files files;
    const auto first = encodeEventRecord(EventBuilder{"first"}.finish(), false);
    const auto second = encodeEventRecord(EventBuilder{"second"}.finish());
    EventRecordingWriter writer(files.input);
    writer.appendRecord(first);
    writer.appendRecord(second);
    writer.finish();
    auto bytes = readFile(files.input);
    const auto end = first.size() + second.size();
    const auto check = [&](std::size_t size, std::size_t complete, Stop reason) {
        CAPTURE(size, complete);
        writeFile(files.input, View{bytes}.first(size));
        const auto result = recoverEventRecording(files.input, files.output);
        const auto expected = complete == 1 ? first.size() : end;
        CHECK(result.recovered == complete);
        CHECK(result.reason == reason);
        CHECK(result.stopOffset == expected);
        CHECK(result.discardedBytes == size - expected);
        {
            const EventRecording recovered(files.output);
            REQUIRE(recovered.index().size() == complete);
            CHECK(recovered.record(0) == first);
            if (complete == 2) {
                CHECK(recovered.record(1) == second);
            }
        }
        REQUIRE(fs::remove(files.output));
    };
    check(first.size(), 1, Stop::EndOfFile);
    for (std::size_t n = 1; n < eventRecordHeaderSize; ++n) {
        check(first.size() + n, 1, Stop::PartialHeader);
    }
    check(first.size() + eventRecordHeaderSize, 1, Stop::PartialPayload);
    check(end - 1, 1, Stop::PartialPayload);
    check(end, 2, Stop::EndOfFile);
    for (std::size_t n = 1; n <= 8; ++n) {
        check(end + n, 2, n < 4 ? Stop::PartialHeader : Stop::Index);
    }
    check(bytes.size() - 1, 2, Stop::Index);
    check(bytes.size(), 2, Stop::Index);
    // The intact footer identifies the old index even when its CRC is bad.
    bytes.at(end + 4) ^= std::byte{1};
    check(bytes.size(), 2, Stop::Index);
}
#endif

TEST_CASE("NHE recovery aborts on corrupt records and leaves no output or staging directory",
          "[event][nhe]") {
    const Files files;
    const auto record = encodeEventRecord(EventBuilder{"record"}.finish());
    EventRecordingWriter writer(files.input);
    for (int i = 0; i < 3; ++i) {
        writer.appendRecord(record);
    }
    writer.finish();
    const auto original = readFile(files.input);
    const auto fail = [&](View data) {
        writeFile(files.input, data);
        CHECK_THROWS_AS(recoverEventRecording(files.input, files.output), Error);
        CHECK(std::ranges::equal(readFile(files.input), data));
        CHECK_FALSE(fs::exists(files.output));
        for (const auto &entry : fs::directory_iterator(files.directory)) {
            CHECK(entry.path() == files.input);
        }
    };
    fail(View{original}.first(eventRecordHeaderSize));
    for (const auto pos : {std::size_t{0}, std::size_t{5}, std::size_t{8}, record.size() - 1}) {
        CAPTURE(pos);
        auto bytes = original;
        bytes.at(record.size() + pos) ^= std::byte{1};
        fail(bytes);
    }
    auto collision = original;
    collision.at(record.size() + 2) = std::byte{'I'}; // NHE1 -> NHI1
    fail(collision);
    fail(View{collision}.first(3 * record.size()));
    auto oversized = original;
    put(oversized, record.size() + 8, std::uint64_t{original.size()} + 1);
    fail(oversized);
    writeFile(files.input, original);
    writeFile(files.output, record);
    rejectsRecording([&] { (void)recoverEventRecording(files.input, files.output); });
    rejectsRecording([&] { (void)recoverEventRecording(files.input, files.input); });
    CHECK(readFile(files.input) == original);
    CHECK(readFile(files.output) == record);
}
