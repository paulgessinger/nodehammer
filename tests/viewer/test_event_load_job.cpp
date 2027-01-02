#include <viewer/event_load_job.hpp>
#include <viewer/event_session.hpp>

#include "detail/file_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <future>
#include <random>
#include <span>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace nodehammer;
using namespace nodehammer::viewer;
using namespace std::chrono_literals;

struct TempFile {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("nh_event_load_" + std::to_string(std::random_device{}()));
    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void record() const {
        EventRecordingWriter writer(path);
        const auto source = demoEvents();
        writer.append(source.events.at(0));
        writer.append(source.events.at(1));
        writer.finish();
    }
};

std::optional<EventLoadResult> settle(EventLoadJob &job) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (job.busy() && std::chrono::steady_clock::now() < deadline) {
        if (auto result = job.poll()) {
            REQUIRE_FALSE(job.busy());
            return result;
        }
        std::this_thread::yield();
    }
    REQUIRE_FALSE(job.busy());
    return std::nullopt;
}

TEST_CASE("Native event loading opens an indexed path and prepares only the selected event") {
    const TempFile file;
    file.record();
    EventLoadJob job;
    CHECK_FALSE(job.poll());
    const EventDisplayOptions options{.world_scale = 0.1f, .field_z = 3.f};
    job.start({.request = 4, .input = file.path, .options = options, .key = "demo/2"});
    auto loaded = settle(job);
    REQUIRE(loaded);
    REQUIRE_FALSE(loaded->error);
    CHECK(loaded->request == 4);
    CHECK(loaded->options == options);
    CHECK(loaded->index == 1);
    REQUIRE(loaded->source.recording);
    CHECK(job.needsWorkerSeek(loaded->source));
    CHECK(loaded->source.events.empty());
    CHECK(loaded->data.source.key() == "demo/2");
    CHECK(loaded->data.instance_count > 0);
    CHECK(loaded->data.world_scale == options.world_scale);
    CHECK(loaded->data.field_z == options.field_z);

    job.start({.request = 5, .input = loaded->source, .index = 0, .key = "demo/2"});
    auto failed = settle(job);
    REQUIRE(failed);
    REQUIRE(failed->error);
    CHECK(failed->request == 5);
    CHECK_THROWS_AS(std::rethrow_exception(failed->error), Error);
    CHECK(loaded->data.source.key() == "demo/2");
    job.start({.request = 6, .input = std::move(loaded->source), .index = 0});
    const auto recovered = settle(job);
    REQUIRE(recovered);
    REQUIRE_FALSE(recovered->error);
    CHECK(recovered->data.source.key() == "demo/1");
}

TEST_CASE("Native archive events keep their provenance and selected ordinal across seeks") {
    const TempFile file;
    file.record();
    EventLoadJob job;
    job.start({.request = 1,
               .input = ByteBuffer{detail::file_io::readFile(file.path)},
               .options = {.world_scale = 0.1f},
               .index = 1,
               .project_key = "events/run.nhe"});
    auto loaded = settle(job);
    REQUIRE(loaded);
    REQUIRE_FALSE(loaded->error);
    CHECK(loaded->data.source.key() == "demo/2");
    CHECK(loaded->data.world_scale == 0.1f);
    CHECK(loaded->source.project_key == "events/run.nhe");
    CHECK_FALSE(loaded->source.published);
    CHECK_FALSE(loaded->source.live);
    job.start({.request = 2, .input = std::move(loaded->source), .index = 0});
    auto sought = settle(job);
    REQUIRE(sought);
    REQUIRE_FALSE(sought->error);
    CHECK(sought->data.source.key() == "demo/1");
    CHECK(sought->source.project_key == "events/run.nhe");
}

TEST_CASE("Native seeks run off-thread and retain only the newest waiting request") {
    const TempFile file;
    file.record();
    const auto bytes = detail::file_io::readFile(file.path);
    std::vector<std::uint64_t> reads;
    std::promise<std::thread::id> entered;
    std::promise<void> release;
    EventSource source;
    source.recording = std::make_shared<EventRecording>(
        bytes.size(), [&](std::uint64_t offset, std::size_t length) {
            reads.push_back(offset);
            if (offset == 0) {
                entered.set_value(std::this_thread::get_id());
                if (release.get_future().wait_for(5s) != std::future_status::ready) {
                    throw std::runtime_error("Worker release timed out");
                }
                throw std::runtime_error("Superseded read failed");
            }
            const auto part = std::span{bytes}.subspan(static_cast<std::size_t>(offset), length);
            return std::vector<std::byte>{part.begin(), part.end()};
        });
    reads.clear(); // Footer and index reads made by the recording constructor.
    const auto second = source.recording->index().at(1).offset;
    const auto recording = source.recording;
    EventLoadJob job;
    job.start({.request = 1, .input = source, .index = 0});
    auto started = entered.get_future();
    REQUIRE(started.wait_for(5s) == std::future_status::ready);
    CHECK(started.get() != std::this_thread::get_id());
    CHECK_FALSE(job.poll());
    job.start({.request = 2, .input = source, .index = 1});
    job.start({.request = 3, .input = std::move(source), .index = 1});
    release.set_value();
    auto loaded = settle(job);
    REQUIRE(loaded);
    REQUIRE_FALSE(loaded->error);
    CHECK(loaded->request == 3);
    CHECK(loaded->data.source.key() == "demo/2");
    CHECK(loaded->source.recording == recording);
    CHECK(reads == std::vector<std::uint64_t>{0, second});
}

TEST_CASE("Native event cancellation drains active work and releases pending sources") {
    const TempFile file;
    file.record();
    std::weak_ptr<const EventRecording> active;
    std::weak_ptr<const EventRecording> waiting;
    {
        EventLoadJob job;
        auto first = openEventPath(file.path);
        auto second = openEventPath(file.path);
        active = first.recording;
        waiting = second.recording;
        job.start({.request = 10, .input = std::move(first)});
        job.start({.request = 11, .input = std::move(second)});
        CHECK(job.pending());
        job.cancel();
        CHECK(job.busy());
        CHECK_FALSE(job.pending());
        CHECK(waiting.expired());
        SECTION("A new reader choice can be cancelled while the previous read drains") {
            job.start({.request = 12, .input = std::string{R"({"one":{}})"}, .format = "phoenix"});
            CHECK(job.pending());
            job.cancel();
            CHECK_FALSE(job.pending());
            CHECK_FALSE(settle(job));
        }
        SECTION("Polling discards cancelled work and permits another open") {
            CHECK_FALSE(settle(job));
            CHECK(active.expired());
            job.start({.request = 12, .input = file.path});
            const auto loaded = settle(job);
            REQUIRE(loaded);
            CHECK(loaded->request == 12);
            CHECK_FALSE(loaded->error);
        }
        SECTION("Destroying an unpolled job joins its worker") { CHECK(job.busy()); }
    }
    CHECK(active.expired());
}

TEST_CASE("Native replay reuses decoded rows after a rescale and applies styles at upload") {
    const TempFile file;
    file.record();
    const auto bytes = detail::file_io::readFile(file.path);
    std::size_t reads{};
    EventSource source;
    source.recording = std::make_shared<EventRecording>(
        bytes.size(), [&](std::uint64_t offset, std::size_t length) {
            ++reads;
            const auto part = std::span{bytes}.subspan(static_cast<std::size_t>(offset), length);
            return std::vector<std::byte>{part.begin(), part.end()};
        });
    EventSession session;
    const auto ignore = [](const EventRenderData &) {};
    REQUIRE(session.open(session.request(), std::move(source), 0, {}, ignore));
    reads = 0;
    EventLoadJob job;
    job.start({.request = session.request(), .input = session.view.source, .index = 1});
    auto first = settle(job);
    REQUIRE(first);
    REQUIRE_FALSE(first->error);
    REQUIRE(reads == 1);

    // The units changed before the replacement was installed. Neither the
    // resident event nor the waiting event needs another recording read.
    const EventDisplayOptions options{.world_scale = 0.1f};
    session.select(0, options, ignore);
    REQUIRE(session.current(first->request));
    CHECK(session.view.current.world_scale == options.world_scale);
    CHECK(reads == 1);
    job.start({.request = first->request,
               .input = std::move(first->source),
               .options = options,
               .index = first->index,
               .decoded = std::move(first->data.source)});
    auto ready = settle(job);
    REQUIRE(ready);
    REQUIRE_FALSE(ready->error);
    REQUIRE(ready->options == options);
    CHECK(reads == 1);

    session.view.current.layers.at(0).visible = false;
    session.view.current.style.min_hit_pixels = 7.f;
    bool uploaded = false;
    const auto upload = [&](const EventRenderData &data) {
        uploaded = true;
        CHECK(data.source.key() == "demo/2");
        CHECK(data.world_scale == options.world_scale);
        CHECK_FALSE(data.layers.at(0).visible);
        CHECK(data.style.min_hit_pixels == 7.f);
    };
    REQUIRE(session.open(ready->request, std::move(ready->source), ready->index, options, upload,
                         std::move(ready->data)));
    CHECK(uploaded);
    CHECK(reads == 1);
    CHECK(session.view.index == 1);
    CHECK_FALSE(session.view.current.layers.at(0).visible);
}

TEST_CASE("A stale or failed native upload preserves the inspected event") {
    EventSession session;
    REQUIRE(session.open(session.request(), demoEvents(), 0, {}, [](const auto &) {}));
    session.view.select(EventSelection{0, 0});
    const auto fields = session.view.fields;
    EventLoadJob job;
    job.start({.request = session.request(), .input = session.view.source, .index = 1});
    auto ready = settle(job);
    REQUIRE(ready);
    REQUIRE_FALSE(ready->error);
    const auto install = [&] {
        const auto fail = [](const EventRenderData &) {
            throw std::runtime_error("upload failed");
        };
        return session.open(ready->request, std::move(ready->source), ready->index, ready->options,
                            fail, std::move(ready->data));
    };
    SECTION("A newer request prevents even attempting the upload") {
        const auto newer = session.request();
        CHECK_FALSE(install());
        CHECK(session.current(newer));
    }
    SECTION("A failed upload cannot commit the prepared result") {
        CHECK_THROWS_AS(install(), std::runtime_error);
    }
    CHECK(session.view.index == 0);
    CHECK(session.view.current.source.key() == "demo/1");
    CHECK(session.view.current.selection == EventSelection{0, 0});
    CHECK(session.view.fields == fields);
}

TEST_CASE("Native startup owns queued picker bytes before waiting for the latest event") {
    EventLoadJob job;
    job.start({.request = 1, .input = demoEvents()});
    // The first request stays active until polled. Replace the picker buffer
    // before the second request gets a chance to run.
    std::string bytes = R"({"first":{},"second":{}})";
    CHECK_FALSE(job.start({.request = 2,
                           .input = std::string_view{bytes},
                           .index = 1,
                           .format = "phoenix",
                           .project_key = "run.json"}));
    bytes.front() = '!';
    REQUIRE(job.pending());
    const auto loaded = job.wait();
    REQUIRE(loaded);
    REQUIRE_FALSE(loaded->error);
    CHECK(loaded->request == 2);
    CHECK(loaded->source.project_key == "run.json");
    CHECK(loaded->data.source.key() == "second");
    CHECK_FALSE(job.busy());
}

TEST_CASE("Native format resolution retains the original event bytes from disk or project") {
    const std::string json = R"({"A":{"podioVersion":"1"},"B":{}})";
    const TempFile file;
    EventLoadJob job;
    SECTION("Owned project entry") { job.start({.request = 1, .input = json}); }
    SECTION("Disk file") {
        detail::file_io::writeFile(file.path, std::as_bytes(std::span{json}));
        job.start({.request = 1, .input = file.path});
    }
    auto unknown = settle(job);
    REQUIRE(unknown);
    REQUIRE(unknown->error);
    CHECK(unknown->undecided_json == json);
    job.start({.request = 2,
               .input = std::move(unknown->undecided_json),
               .format = "phoenix",
               .key = "B"});
    const auto resolved = settle(job);
    REQUIRE(resolved);
    REQUIRE_FALSE(resolved->error);
    CHECK(resolved->index == 1);
    CHECK(resolved->data.source.key() == "B");
}

} // namespace
