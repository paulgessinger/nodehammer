#include "web/event_server.hpp"

#include <nodehammer/diagnostics.hpp>
#include <viewer/event_step.hpp>
#include <viewer/viewer_connection.hpp>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <variant>

namespace {

using namespace std::chrono_literals;
using namespace nodehammer::viewer;

constexpr auto event = R"({"A":{"Hits":{"Tracker":[[1,2,3]]}}})";
constexpr auto edm =
    R"({"A":{"Tracks":{"collID":17,"collType":"edm4hep::TrackCollection","collection":[]}}})";

httplib::Headers headers(const std::string &sequence, const std::string &format = "phoenix") {
    return {{"X-NH-Session", "run-1"}, {"X-NH-Sequence", sequence}, {"X-NH-Format", format}};
}

httplib::Client makeClient(const nodehammer::web::EventServer &server) {
    httplib::Client client("127.0.0.1", server.port());
    client.set_connection_timeout(2s);
    client.set_read_timeout(6s);
    return client;
}

// Wait only for delivery. The test drives presentation and Next independently.
commands::ShowEvent receive(ViewerConnection &connection) {
    std::shared_ptr<EventStep> step;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        for (auto &command : connection.takeCommands()) {
            if (const auto *begin = std::get_if<commands::BeginEvent>(&command)) {
                REQUIRE_FALSE(step);
                step = begin->step;
            } else {
                auto &show = std::get<commands::ShowEvent>(command);
                REQUIRE(step);
                REQUIRE(show.step == step);
                REQUIRE(show.source.events.size() == 1);
                CHECK(show.source.events.front().key() == "A");
                CHECK(show.data.source.key() == "A");
                return std::move(show);
            }
        }
        std::this_thread::yield();
    }
    FAIL("No event delivered to the viewer");
    return {};
}

void checkReply(const httplib::Result &reply, int status, const std::string &action = {}) {
    REQUIRE(reply);
    CHECK(reply->status == status);
    CHECK(reply->get_header_value("Content-Type") == "application/json");
    const auto json = nlohmann::json::parse(reply->body);
    if (action.empty()) {
        CHECK(json.contains("error"));
    } else {
        CHECK(json.at("action") == action);
    }
}

} // namespace

TEST_CASE("Event server reserves its port for one viewer", "[web][event]") {
    auto connection = std::make_shared<ViewerConnection>();
    auto server = nodehammer::web::serveEvents(connection, 0);
    CHECK_THROWS_AS(nodehammer::web::serveEvents(connection, server.port()), nodehammer::Error);
}

TEST_CASE("Finishing a native job releases its viewer through the mailbox", "[web][event]") {
    auto connection = std::make_shared<ViewerConnection>();
    auto server = nodehammer::web::serveEvents(connection, 0);
    auto client = makeClient(server);
    auto first = std::async(std::launch::async, [&] {
        return client.Post("/event", headers("1"), event, "application/json");
    });
    const auto step = receive(*connection).step;
    REQUIRE(step->presented());
    REQUIRE(step->next());
    checkReply(first.get(), 200, "next");
    const auto end = client.Post("/end", headers("1"), "", "text/plain");
    REQUIRE(end);
    REQUIRE(end->status == 204);
    const auto commands = connection->takeCommands();
    REQUIRE(commands.size() == 1);
    CHECK(std::get<commands::EndEvents>(commands.front()).session == "run-1");
}

TEST_CASE("Event server holds a POST until Next and never replays a step", "[web][event]") {
    auto connection = std::make_shared<ViewerConnection>();
    connection->setEventOptions({.world_scale = 0.5f});
    auto server = nodehammer::web::serveEvents(connection, 0);
    auto client = makeClient(server);
    auto retry = makeClient(server);
    auto first = std::async(std::launch::async, [&] {
        return client.Post("/event", headers("1"), event, "application/json");
    });
    const auto show = receive(*connection);
    const auto &step = show.step;
    CHECK(show.options.world_scale == 0.5f);
    REQUIRE(show.data.instance_count == 1);
    const auto &hit = show.data.layers.at(0).batches.at(0).instances.at(0);
    CHECK(hit.transform[3].z == 1.5f);
    CHECK(step->session == "run-1");
    CHECK(step->sequence == 1);
    CHECK_FALSE(step->next());
    CHECK(step->presented());
    checkReply(retry.Post("/event", headers("1"), event, "application/json"), 409);
    checkReply(retry.Post("/event", headers("2"), "malformed", "application/json"), 409);
    CHECK(first.wait_for(0ms) == std::future_status::timeout);
    CHECK(step->next());
    CHECK_FALSE(step->next());
    checkReply(first.get(), 200, "next");
    checkReply(retry.Post("/event", headers("1"), event, "application/json"), 200, "next");
    auto other = headers("2");
    other.erase("X-NH-Session");
    other.emplace("X-NH-Session", "run-2");
    const auto wrongSession = retry.Post("/event", other, event, "application/json");
    checkReply(wrongSession, 409);
    CHECK(wrongSession->body.find("another session") != std::string::npos);
    CHECK(connection->takeCommands().empty());

    // Same event key, different sequence. Stop is valid even before presentation.
    auto second = std::async(std::launch::async, [&] {
        return client.Post("/event", headers("2", "edm4hep"), edm, "application/json");
    });
    const auto next = receive(*connection).step;
    CHECK(next->sequence == 2);
    CHECK_FALSE(step->stop());
    checkReply(retry.Post("/event", headers("1"), event, "application/json"), 409);
    CHECK(next->stop());
    checkReply(second.get(), 200, "stop");
    checkReply(retry.Post("/event", headers("2", "edm4hep"), edm, "application/json"), 200, "stop");
    checkReply(retry.Post("/event", headers("3"), event, "application/json"), 503);
    CHECK(connection->takeCommands().empty());
}

TEST_CASE("Event server rejects invalid envelopes and malformed events", "[web][event]") {
    auto connection = std::make_shared<ViewerConnection>();
    auto server = nodehammer::web::serveEvents(connection, 0);
    auto client = makeClient(server);
    auto browser = headers("1");
    browser.emplace("Origin", "https://example.org");
    checkReply(client.Post("/event", browser, event, "application/json"), 403);
    checkReply(client.Post("/event", headers("1"), event, "text/plain"), 415);
    checkReply(client.Post("/event", headers("1", "unknown"), event, "application/json"), 400);
    checkReply(client.Post("/event", event, "application/json"), 400);
    for (const auto *invalid : {"0", "-1", "42x", "18446744073709551616"}) {
        checkReply(client.Post("/event", headers(invalid), event, "application/json"), 400);
    }
    CHECK(connection->takeCommands().empty());

    for (const auto *invalid : {"{", "{}", R"({"A":{},"B":{}})"}) {
        checkReply(client.Post("/event", headers("1"), invalid, "application/json"), 422);
        const auto batch = connection->takeCommands();
        REQUIRE(batch.size() == 1);
        CHECK(std::get<commands::BeginEvent>(batch.front()).step->status() == StepStatus::Failed);
    }
    connection->setEventOptions({.world_scale = 0.f});
    checkReply(client.Post("/event", headers("1"), event, "application/json"), 422);
    const auto failed = connection->takeCommands();
    REQUIRE(failed.size() == 1);
    CHECK(std::get<commands::BeginEvent>(failed.front()).step->status() == StepStatus::Failed);

    connection->setEventOptions({});
    auto valid = std::async(std::launch::async, [&] {
        return client.Post("/event", headers("1"), event, "application/json");
    });
    const auto step = receive(*connection).step;
    CHECK(step->fail("upload failed"));
    checkReply(valid.get(), 500);
}

TEST_CASE("Event server cancels a held step on disconnect or shutdown", "[web][event]") {
    auto connection = std::make_shared<ViewerConnection>();
    auto server = nodehammer::web::serveEvents(connection, 0);
    auto client = makeClient(server);
    auto pending = std::async(std::launch::async, [&] {
        return client.Post("/event", headers("1"), event, "application/json");
    });
    const auto step = receive(*connection).step;
    SECTION("producer disconnect") {
        client.stop();
        CHECK_FALSE(pending.get());
        CHECK(step->waitFor(2s) == StepStatus::Cancelled);
    }
    SECTION("viewer shutdown") {
        server.stop();
        server.stop();
        CHECK(step->status() == StepStatus::Cancelled);
        checkReply(pending.get(), 503);
    }
    CHECK_FALSE(step->next());
}
