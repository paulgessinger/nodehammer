#include "web/event_routes.hpp"
#include "web/static_server.hpp"

#include <nodehammer/diagnostics.hpp>

#include <httplib.h>

#include <catch2/catch_test_macros.hpp>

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
    const auto reply = tab.Get("/wait-event", {{"X-NH-Viewer", controller}});
    status(reply, 200);
    CHECK(reply->get_header_value("X-NH-Session") == session);
    CHECK(reply->get_header_value("X-NH-Sequence") == sequence);
    CHECK(reply->get_header_value("X-NH-Format") == "phoenix");
    CHECK(reply->body == expected);
    const auto request = reply->get_header_value("X-NH-Request");
    REQUIRE_FALSE(request.empty());
    return {sequence, request, session, controller};
}

} // namespace

TEST_CASE("Live routes require explicit loopback service", "[web][event]") {
    const auto plain = web::serve({.root = NODEHAMMER_FIXTURES_DIR});
    auto http = clientAt(plain.port());
    status(http.Get("/wait-event", viewer()), 404);
    status(http.Post("/event", producer(firstSequence), sample, "application/json"), 404);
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
