#include "web/event_routes.hpp"
#include "web/static_server.hpp"

#include <nodehammer/diagnostics.hpp>

#include <httplib.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <future>
#include <string>
#include <thread>

namespace {

namespace web = nodehammer::web;
using namespace std::chrono_literals;

constexpr auto sample = R"({"A":{"Hits":{"Tracker":[[1,2,3]]}}})";
constexpr auto firstSequence = "9007199254740993";
constexpr auto secondSequence = "9007199254740994";

httplib::Client clientAt(int port) {
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(2s);
    client.set_read_timeout(7s);
    return client;
}

httplib::Headers producer(const std::string &sequence, const std::string &session = "debug") {
    return {{"X-NH-Session", session}, {"X-NH-Sequence", sequence}, {"X-NH-Format", "phoenix"}};
}

struct Receipt {
    std::string sequence;
    std::string request;
    std::string session{"debug"};
    std::string tab{"tab-1"};
};

httplib::Headers viewer(const Receipt &receipt = {}, const std::string &action = {}) {
    httplib::Headers headers{{"X-NH-Viewer", receipt.tab}};
    if (!receipt.sequence.empty()) {
        headers.emplace("X-NH-Session", receipt.session);
        headers.emplace("X-NH-Sequence", receipt.sequence);
        headers.emplace("X-NH-Request", receipt.request);
    }
    if (!action.empty()) {
        headers.emplace("X-NH-Action", action);
    }
    return headers;
}

void status(const httplib::Result &reply, int expected) {
    REQUIRE(reply);
    REQUIRE(reply->status == expected);
}

auto send(const web::ServerHandle &server, const std::string &sequence,
          const std::string &body = sample, const std::string &session = "debug") {
    return std::async(std::launch::async, [port = server.port(), sequence, body, session] {
        return clientAt(port).Post("/event", producer(sequence, session), body, "application/json");
    });
}

Receipt pollEvent(httplib::Client &tab, const std::string &sequence,
                  const std::string &expected = sample, const std::string &session = "debug",
                  const std::string &controller = "tab-1") {
    const auto reply = tab.Get("/wait-event", httplib::Headers{{"X-NH-Viewer", controller}});
    status(reply, 200);
    CHECK(reply->get_header_value("X-NH-Session") == session);
    CHECK(reply->get_header_value("X-NH-Sequence") == sequence);
    CHECK(reply->get_header_value("X-NH-Format") == "phoenix");
    CHECK(reply->body == expected);
    const auto request = reply->get_header_value("X-NH-Request");
    REQUIRE_FALSE(request.empty());
    return {sequence, request, session, controller};
}

struct TimedServer {
    httplib::Server server;
    std::promise<void> ended;
    web::EventRoutes routes;
    int port;
    std::thread listener;

    explicit TimedServer(std::chrono::milliseconds lease = 5s)
        : routes(
              server, {}, lease, [this](const std::string &) { ended.set_value(); }, 500ms, 150ms),
          port(server.bind_to_any_port("127.0.0.1")) {
        if (port > 0) {
            listener = std::thread([this] { server.listen_after_bind(); });
            server.wait_until_ready();
        }
    }

    ~TimedServer() {
        routes.shutdown();
        server.stop();
        if (listener.joinable()) {
            listener.join();
        }
    }
};

} // namespace

TEST_CASE("Live routes require explicit loopback service", "[web][event]") {
    const auto plain = web::serve({.root = NODEHAMMER_FIXTURES_DIR});
    auto http = clientAt(plain.port());
    status(http.Get("/wait-event", viewer()), 404);
    status(http.Post("/event", producer(firstSequence), sample, "application/json"), 404);
    status(http.Post("/publish", producer(firstSequence), sample, "application/json"), 404);
    status(http.Post("/heartbeat", viewer()), 404);
    CHECK_THROWS_AS(
        web::serve({.root = NODEHAMMER_FIXTURES_DIR, .host = "0.0.0.0", .live_events = true}),
        nodehammer::Error);
}

TEST_CASE("Live browser controls only the matching producer step", "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    auto cross = viewer();
    cross.emplace("Origin", "http://localhost:9000");
    status(tab.Post("/heartbeat", cross), 403);
    status(tab.Get("/wait-event"), 400);
    auto same = viewer();
    same.emplace("Origin", server.url());
    same.emplace("Sec-Fetch-Site", "same-origin");
    status(tab.Post("/heartbeat", same), 204);
    const httplib::Headers other{{"X-NH-Viewer", "tab-2"}};
    const auto controlled = tab.Get("/wait-event", other);
    status(controlled, 409);
    CHECK(controlled->get_header_value("X-NH-Controlled") == "1");

    auto result = send(server, firstSequence);
    const auto first = pollEvent(tab, firstSequence);
    CHECK(pollEvent(tab, firstSequence).request == first.request);
    status(tab.Get("/configs/odd.toml"), 200);
    status(tab.Post("/disconnect", other), 409);
    status(tab.Post("/advance", viewer(first, "next")), 409);
    status(tab.Post("/presented", viewer({secondSequence, first.request})), 409);
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/heartbeat", viewer(first)), 204);
    status(tab.Post("/event", producer(firstSequence), sample, "application/json"), 409);
    status(tab.Post("/publish", producer(firstSequence), sample, "application/json"), 409);
    status(tab.Post("/publish", producer(secondSequence, "other"), sample, "application/json"),
           409);
    CHECK(result.wait_for(0ms) == std::future_status::timeout);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    const auto next = result.get();
    status(next, 200);
    CHECK(next->body == R"({"action":"next"})");

    auto another = send(server, secondSequence);
    const auto second = pollEvent(tab, secondSequence);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    status(tab.Post("/advance", viewer(first, "stop")), 409);
    const auto stale = tab.Post("/heartbeat", viewer(first));
    status(stale, 409);
    CHECK(stale->get_header_value("X-NH-Stale") == "1");
    CHECK(another.wait_for(0ms) == std::future_status::timeout);
    status(tab.Post("/advance", viewer(second, "stop")), 204);
    status(tab.Post("/advance", viewer(second, "stop")), 204);
    const auto stop = another.get();
    status(stop, 200);
    CHECK(stop->body == R"({"action":"stop"})");
}

TEST_CASE("Browser monitoring holds the displayed frame and drains just the latest publication",
          "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    const auto publish = [&](const std::string &sequence, const std::string &body = sample) {
        return tab.Post("/publish", producer(sequence), body, "application/json");
    };
    status(publish("1"), 202);
    const auto first = pollEvent(tab, "1");
    const auto retry = tab.Get("/wait-event", viewer());
    status(retry, 200);
    CHECK(retry->get_header_value("X-NH-Monitor") == "1");
    status(tab.Post("/presented", viewer(first)), 204);
    status(publish("2"), 202);
    constexpr auto latest = R"({"A":{"Hits":{"Tracker":[[7,8,9]]}}})";
    status(publish("4", latest), 202);
    status(publish("3"), 409);
    status(publish("4"), 202);
    CHECK(pollEvent(tab, "1").request == first.request);
    status(tab.Post("/event", producer("1"), sample, "application/json"), 409);
    status(tab.Post("/event", producer("2", "other"), sample, "application/json"), 409);
    status(tab.Post("/publish", producer("2", "other"), sample, "application/json"), 409);
    SECTION("End drains the last accepted publication") {
        status(tab.Post("/end", producer("2")), 409);
        status(tab.Post("/end", producer("4")), 202);
        status(tab.Post("/end", producer("4")), 202);
        status(publish("5"), 409);
        status(tab.Post("/advance", viewer(first, "next")), 204);
        const auto last = pollEvent(tab, "4", latest);
        status(tab.Post("/advance", viewer(first, "next")), 204);
        status(tab.Post("/presented", viewer(last)), 204);
        status(tab.Post("/advance", viewer(last, "next")), 204);
        const auto idle = tab.Get("/wait-event", viewer());
        status(idle, 204);
        CHECK(idle->get_header_value("X-NH-Ended") == "debug");
        status(tab.Post("/end", producer("4")), 204);
        auto job = send(server, "1", sample, "other");
        const auto fresh = pollEvent(tab, "1", sample, "other");
        const auto blocking = tab.Get("/wait-event", viewer());
        status(blocking, 200);
        CHECK_FALSE(blocking->has_header("X-NH-Monitor"));
        status(tab.Post("/advance", viewer(fresh, "stop")), 204);
        status(job.get(), 200);
    }
    SECTION("Disconnect cancels both displayed and queued work") {
        status(tab.Post("/disconnect", viewer()), 204);
        status(tab.Post("/end", producer("4")), 204);
        status(tab.Post("/end", producer("1")), 204);
        status(publish("5"), 503);
        status(tab.Post("/publish", producer("1", "other"), sample, "application/json"), 202);
        const auto next = pollEvent(tab, "1", sample, "other", "tab-2");
        status(tab.Post("/advance", viewer(next, "stop")), 204);
    }
    SECTION("Viewer Stop survives a new monitor and delayed end requests") {
        status(tab.Post("/advance", viewer(first, "stop")), 204);
        status(tab.Post("/publish", producer("1", "other"), sample, "application/json"), 202);
        const auto next = pollEvent(tab, "1", sample, "other");
        const auto stopped = publish("5");
        status(stopped, 200);
        CHECK(stopped->body == R"({"action":"stop"})");
        status(tab.Post("/end", producer("4")), 204);
        status(tab.Post("/end", producer("4")), 204);
        status(tab.Post("/heartbeat", viewer(next)), 204);
        status(tab.Post("/advance", viewer(next, "stop")), 204);
    }
    SECTION("Display failure retires the monitor and drops its queue") {
        status(tab.Post("/presented", viewer(first, "failed"), "lost display", "text/plain"), 204);
        status(tab.Post("/end", producer("4")), 204);
        status(publish("5"), 503);
        status(tab.Post("/publish", producer("1", "other"), sample, "application/json"), 202);
        const auto next = pollEvent(tab, "1", sample, "other");
        status(tab.Post("/advance", viewer(next, "stop")), 204);
    }
    SECTION("A new job can claim a draining viewer while the old monitor is paused") {
        status(tab.Post("/end", producer("4")), 202);
        auto job = send(server, "1", sample, "fresh");
        // A paused step remains readable until the server admits the new job.
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (job.wait_for(1ms) == std::future_status::timeout &&
               std::chrono::steady_clock::now() < deadline) {
            const auto response = tab.Post("/heartbeat", viewer(first));
            REQUIRE(response);
            if (response->status == 409) {
                break;
            }
        }
        const auto fresh = pollEvent(tab, "1", sample, "fresh");
        status(tab.Post("/advance", viewer(first, "next")), 409);
        status(tab.Post("/end", producer("4")), 204);
        CHECK(job.wait_for(0ms) == std::future_status::timeout);
        status(tab.Post("/advance", viewer(fresh, "stop")), 204);
        status(job.get(), 200);
    }
}

TEST_CASE("A rejected monitor sample preserves the last frame and newer work", "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    const auto publish = [&](const std::string &sequence, const std::string &body = sample) {
        return tab.Post("/publish", producer(sequence), body, "application/json");
    };
    status(publish("1"), 202);
    const auto first = pollEvent(tab, "1");
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    status(publish("2", "{"), 202);
    const auto bad = pollEvent(tab, "2", "{");
    std::string last = "2";
    SECTION("Newer publication waiting for the viewer") {
        last = "3";
        status(publish(last), 202);
    }
    SECTION("Final publication rejected during drain") {}
    status(tab.Post("/end", producer(last)), 202);
    status(tab.Post("/presented", viewer(bad, "failed"), "not JSON", "text/plain"), 204);
    if (last == "3") {
        const auto fresh = pollEvent(tab, last);
        status(tab.Post("/presented", viewer(fresh)), 204);
        status(tab.Post("/advance", viewer(fresh, "next")), 204);
    }
    const auto idle = tab.Get("/wait-event", viewer());
    status(idle, 204);
    CHECK(idle->get_header_value("X-NH-Ended") == "debug");
    status(tab.Post("/end", producer(last)), 204);
    status(tab.Post("/publish", producer("1", "fresh"), sample, "application/json"), 202);
    const auto fresh = pollEvent(tab, "1", sample, "fresh");
    status(tab.Post("/advance", viewer(fresh, "stop")), 204);
}

TEST_CASE("Stop on a rejected monitor request applies only to its session", "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    status(tab.Post("/publish", producer("1"), "{", "application/json"), 202);
    const auto bad = pollEvent(tab, "1", "{");
    status(tab.Post("/presented", viewer(bad, "failed"), "invalid JSON", "text/plain"), 204);
    SECTION("Rejected request is still current") {}
    SECTION("A new sample was just promoted in the same session") {
        status(tab.Post("/publish", producer("2"), sample, "application/json"), 202);
        pollEvent(tab, "2");
    }
    status(tab.Post("/advance", viewer(bad, "stop")), 204);
    status(tab.Post("/advance", viewer(bad, "stop")), 204);
    const auto stopped = tab.Post("/publish", producer("3"), sample, "application/json");
    status(stopped, 200);
    CHECK(stopped->body == R"({"action":"stop"})");
    status(tab.Post("/publish", producer("1", "fresh"), sample, "application/json"), 202);
    const auto fresh = pollEvent(tab, "1", sample, "fresh");
    status(tab.Post("/advance", viewer(bad, "stop")), 409);
    status(tab.Post("/end", producer("2")), 204);
    status(tab.Post("/heartbeat", viewer(fresh)), 204);
    status(tab.Post("/advance", viewer(fresh, "stop")), 204);
}

TEST_CASE("Acknowledged Stop between steps survives browser disconnect or expiry", "[web][event]") {
    const bool monitor = GENERATE(false, true);
    TimedServer test{250ms};
    REQUIRE(test.port > 0);
    auto tab = clientAt(test.port);
    std::future<httplib::Result> job;
    if (monitor) {
        status(tab.Post("/publish", producer("1"), sample, "application/json"), 202);
    } else {
        job = std::async(std::launch::async, [port = test.port] {
            return clientAt(port).Post("/event", producer("1"), sample, "application/json");
        });
    }
    const auto first = pollEvent(tab, "1");
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    if (!monitor) {
        status(job.get(), 200);
    }
    status(tab.Post("/advance", viewer(first, "stop-after-next")), 204);
    SECTION("Page closed") { status(tab.Post("/disconnect", viewer()), 204); }
    SECTION("Controller lease elapsed") {
        std::this_thread::sleep_for(350ms);
        status(tab.Post("/heartbeat", viewer()), 409);
    }
    const auto reply =
        tab.Post(monitor ? "/publish" : "/event", producer("2"), sample, "application/json");
    status(reply, 200);
    CHECK(reply->body == R"({"action":"stop"})");
    status(tab.Post("/end", producer("1")), 204);
}

TEST_CASE("Monitor drains are bounded and an idle publisher yields only to a new job",
          "[web][event]") {
    TimedServer test;
    REQUIRE(test.port > 0);
    auto tab = clientAt(test.port);
    status(tab.Post("/publish", producer("1"), sample, "application/json"), 202);
    auto ended = test.ended.get_future();
    SECTION("End before any viewer arrives") {
        status(tab.Post("/end", producer("1")), 202);
        // No incoming requests should be needed to release the server.
        REQUIRE(ended.wait_for(2s) == std::future_status::ready);
    }
    SECTION("Paused viewer outlives the drain") {
        const auto first = pollEvent(tab, "1");
        status(tab.Post("/presented", viewer(first)), 204);
        status(tab.Post("/end", producer("1")), 202);
        REQUIRE(ended.wait_for(2s) == std::future_status::ready);
        status(tab.Post("/heartbeat", viewer(first)), 409);
    }
    SECTION("Publisher goes quiet between samples") {
        const auto first = pollEvent(tab, "1");
        status(tab.Post("/presented", viewer(first)), 204);
        status(tab.Post("/advance", viewer(first, "next")), 204);
        REQUIRE(ended.wait_for(650ms) == std::future_status::timeout);
        SECTION("A slow publisher resumes in the same session") {
            status(tab.Post("/publish", producer("2"), sample, "application/json"), 202);
            const auto next = pollEvent(tab, "2");
            status(tab.Post("/presented", viewer(next)), 204);
            status(tab.Post("/advance", viewer(next, "next")), 204);
            status(tab.Post("/end", producer("2")), 204);
        }
        SECTION("Another job claims the idle viewer") {
            status(tab.Post("/publish", producer("1", "fresh"), sample, "application/json"), 202);
            const auto next = pollEvent(tab, "1", sample, "fresh");
            status(tab.Post("/publish", producer("2"), sample, "application/json"), 503);
            status(tab.Post("/end", producer("2")), 204);
            status(tab.Post("/heartbeat", viewer(next)), 204);
            status(tab.Post("/advance", viewer(next, "stop")), 204);
            return;
        }
    }
    const auto idle = tab.Get("/wait-event", viewer());
    status(idle, 204);
    CHECK(idle->get_header_value("X-NH-Ended") == "debug");
    status(tab.Post("/end", producer("1")), 204);
    status(tab.Post("/publish", producer("1", "fresh"), sample, "application/json"), 202);
    const auto next = pollEvent(tab, "1", sample, "fresh");
    status(tab.Post("/advance", viewer(next, "stop")), 204);
}

TEST_CASE("Live browser decode rejection and cancellation release producers", "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    auto bad = send(server, firstSequence, "{");
    const auto first = pollEvent(tab, firstSequence, "{");
    status(tab.Post("/presented", viewer(first, "failed"), "invalid JSON", "text/plain"), 204);
    const auto failure = bad.get();
    status(failure, 422);
    CHECK(failure->body.find("invalid JSON") != std::string::npos);
    auto corrected = send(server, firstSequence);
    const auto fresh = pollEvent(tab, firstSequence);
    CHECK(fresh.request != first.request);
    status(tab.Post("/presented", viewer(first, "failed"), "late error", "text/plain"), 204);
    status(tab.Post("/advance", viewer(first, "stop")), 409);
    status(tab.Post("/heartbeat", viewer(fresh)), 204);
    CHECK(corrected.wait_for(0ms) == std::future_status::timeout);
    SECTION("page closed") {
        status(tab.Post("/disconnect", viewer()), 204);
        status(tab.Get("/wait-event", viewer()), 409);
        auto restarted = send(server, firstSequence, sample, "fresh");
        const auto next = pollEvent(tab, firstSequence, sample, "fresh", "tab-2");
        status(tab.Post("/disconnect", viewer()), 409);
        status(tab.Post("/presented", viewer(fresh)), 409);
        status(tab.Post("/advance", viewer(next, "stop")), 204);
        status(restarted.get(), 200);
    }
    SECTION("server stopped") { server.stop(); }
    status(corrected.get(), 503);
}

TEST_CASE("Browser Stop after a rejected blocking event matches only that attempt",
          "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    auto job = send(server, firstSequence);
    const auto first = pollEvent(tab, firstSequence);
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    status(job.get(), 200);

    auto bad = send(server, secondSequence, "{");
    const auto attempt = pollEvent(tab, secondSequence, "{");
    status(tab.Post("/presented", viewer(attempt, "failed"), "invalid JSON", "text/plain"), 204);
    status(bad.get(), 422);
    status(tab.Post("/event", producer(firstSequence, "new"), sample, "application/json"), 409);
    SECTION("Stop while the producer is gone") {
        status(tab.Post("/advance", viewer(attempt, "stop")), 204);
        status(tab.Post("/advance", viewer(attempt, "stop")), 204);
        const auto replay = tab.Post("/event", producer(firstSequence), sample, "application/json");
        status(replay, 200);
        CHECK(replay->body == R"({"action":"next"})");
        const auto late = tab.Post("/event", producer(secondSequence), sample, "application/json");
        status(late, 200);
        CHECK(late->body == R"({"action":"stop"})");
    }
    SECTION("A corrected retry has its own controls") {
        auto retry = send(server, secondSequence);
        const auto corrected = pollEvent(tab, secondSequence);
        CHECK(corrected.request != attempt.request);
        status(tab.Post("/advance", viewer(attempt, "stop")), 409);
        CHECK(retry.wait_for(0ms) == std::future_status::timeout);
        status(tab.Post("/advance", viewer(corrected, "stop")), 204);
        status(retry.get(), 200);
    }
    auto next = send(server, firstSequence, sample, "new");
    const auto fresh = pollEvent(tab, firstSequence, sample, "new");
    status(tab.Post("/advance", viewer(attempt, "stop")), 409);
    status(tab.Post("/advance", viewer(fresh, "stop")), 204);
    status(next.get(), 200);
}

TEST_CASE("Live browser handles the end of one job and controls the next", "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    const httplib::Headers end{{"X-NH-Session", "debug"}, {"X-NH-Sequence", firstSequence}};
    status(tab.Post("/end", end), 409);
    auto job = send(server, firstSequence);
    const auto step = pollEvent(tab, firstSequence);
    status(tab.Post("/presented", viewer(step)), 204);
    status(tab.Post("/end", end), 409);
    CHECK(job.wait_for(0ms) == std::future_status::timeout);
    SECTION("Natural completion") {
        status(tab.Post("/advance", viewer(step, "next")), 204);
        status(job.get(), 200);
        status(tab.Post("/end", producer(secondSequence)), 409);
        status(tab.Post("/end", end), 204);
        status(tab.Post("/end", end), 204);
        const auto idle = tab.Get("/wait-event", viewer());
        status(idle, 204);
        CHECK(idle->get_header_value("X-NH-Ended") == "debug");
    }
    SECTION("Failure after presentation") {
        status(tab.Post("/presented", viewer(step, "failed"), "lost display", "text/plain"), 204);
        status(job.get(), 500);
        status(tab.Post("/end", end), 409);
    }
    SECTION("Viewer cancellation") {
        status(tab.Post("/advance", viewer(step, "cancelled")), 204);
        status(job.get(), 503);
    }
    auto next = send(server, firstSequence, sample, "another");
    const auto fresh = pollEvent(tab, firstSequence, sample, "another");
    status(tab.Post("/event", producer(secondSequence), sample, "application/json"), 503);
    status(tab.Post("/advance", viewer(step, "stop")), 409);
    CHECK(next.wait_for(0ms) == std::future_status::timeout);
    status(tab.Post("/advance", viewer(fresh, "stop")), 204);
    status(next.get(), 200);
}

TEST_CASE("Stop between browser steps releases the job and preserves its Next reply",
          "[web][event]") {
    auto server = web::serve({.root = NODEHAMMER_FIXTURES_DIR, .live_events = true});
    auto tab = clientAt(server.port());
    auto job = send(server, firstSequence);
    const auto first = pollEvent(tab, firstSequence);
    status(tab.Post("/presented", viewer(first)), 204);
    status(tab.Post("/advance", viewer(first, "stop-after-next")), 409);
    status(tab.Post("/advance", viewer(first, "next")), 204);
    status(job.get(), 200);
    status(tab.Post("/advance", viewer(first, "stop-after-next")), 204);
    status(tab.Post("/advance", viewer(first, "stop-after-next")), 204);
    auto next = send(server, firstSequence, sample, "fresh");
    const auto fresh = pollEvent(tab, firstSequence, sample, "fresh");
    status(tab.Post("/advance", viewer(first, "stop-after-next")), 409);
    const auto replay = tab.Post("/event", producer(firstSequence), sample, "application/json");
    status(replay, 200);
    CHECK(replay->body == R"({"action":"next"})");
    const auto late = tab.Post("/event", producer(secondSequence), sample, "application/json");
    status(late, 200);
    CHECK(late->body == R"({"action":"stop"})");
    CHECK(next.wait_for(0ms) == std::future_status::timeout);
    status(tab.Post("/advance", viewer(fresh, "stop")), 204);
    status(next.get(), 200);
}

TEST_CASE("Missing browser heartbeat releases a blocked producer", "[web][event]") {
    // Install the same routes with a short lease to exercise a lost tab
    // without waiting the full interactive timeout.
    httplib::Server server;
    web::EventRoutes routes(server, {}, 200ms);
    const auto port = server.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::thread listener([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    auto tab = clientAt(port);
    auto pending = std::async(std::launch::async, [port] {
        return clientAt(port).Post("/event", producer(firstSequence), sample, "application/json");
    });
    const auto beforePage = pending.wait_for(400ms);
    const auto connected = tab.Get("/wait-event", viewer());
    const auto reply = pending.get();
    const auto expired = tab.Post("/heartbeat", viewer());
    const httplib::Headers other{{"X-NH-Viewer", "tab-2"}};
    const auto fresh = tab.Post("/heartbeat", other);
    routes.shutdown();
    server.stop();
    listener.join();
    CHECK(beforePage == std::future_status::timeout);
    status(connected, 200);
    status(reply, 503);
    status(expired, 409);
    status(fresh, 204);
}
