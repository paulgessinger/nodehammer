#include "../../examples/event_display/event_client.hpp"

#include <nodehammer/event_builder.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using nodehammer::example::Action;
using nodehammer::example::EventClient;

// Keep the test independent of the viewer, including its protocol decoder.
struct Loopback {
    httplib::Server server;
    std::thread listener;
    int port;

    explicit Loopback(httplib::Server::Handler handler) {
        server.new_task_queue = [] { return new httplib::ThreadPool(1); };
        server.Post("/(event|end)", std::move(handler));
        port = server.bind_to_any_port("127.0.0.1");
        REQUIRE(port > 0);
        listener = std::thread([this] { server.listen_after_bind(); });
        server.wait_until_ready();
    }

    ~Loopback() {
        server.stop();
        listener.join();
    }
};

} // namespace

TEST_CASE("Event client posts one Phoenix scene per step and respects Stop", "[web][event]") {
    struct Post {
        std::string type, format, session, sequence, body;
    };
    std::vector<Post> posts;
    {
        Loopback viewer([&](const httplib::Request &req, httplib::Response &res) {
            posts.push_back({req.get_header_value("Content-Type"),
                             req.get_header_value("X-NH-Format"),
                             req.get_header_value("X-NH-Session"),
                             req.get_header_value("X-NH-Sequence"), req.body});
            res.set_content(posts.size() == 1 ? R"({"action":"next"})" : R"({"action":"stop"})",
                            "application/json");
        });
        EventClient client(viewer.port, 3s, nodehammer::example::Format::Phoenix);
        nodehammer::EventBuilder unsupported{"run/42"};
        unsupported.hits("H").add({.element = nodehammer::DetectorElementKey{"sensor", 1}});
        const auto unrepresentable = unsupported.finish();
        try {
            (void)client.showAndWait(unrepresentable);
            FAIL("Detector references were silently dropped");
        } catch (const nodehammer::Error &error) {
            CHECK(error.code() == "NH1401");
        }

        nodehammer::EventBuilder event{"run/42"};
        event.hits("H").add(
            {.position = nodehammer::Vec3{1, 2, 3}, .channelId = "9007199254740993"});
        const auto scene = event.finish();
        CHECK(client.showAndWait(scene) == Action::Next);
        CHECK(client.showAndWait(scene) == Action::Stop);
        CHECK_THROWS_AS((void)client.showAndWait(scene), std::logic_error);
    }
    REQUIRE(posts.size() == 2);
    CHECK_FALSE(posts.front().session.empty());
    CHECK(posts.front().session == posts.back().session);
    CHECK(posts.front().sequence == "1");
    CHECK(posts.back().sequence == "2");
    for (const auto &post : posts) {
        CHECK(post.type == "application/json");
        CHECK(post.format == "phoenix");
        const auto body = nlohmann::json::parse(post.body);
        REQUIRE(body.size() == 1);
        const auto &hit = body.at("run/42").at("Hits").at("H").at(0);
        CHECK(hit.at("channelID") == "9007199254740993");
        CHECK(hit.at("pos") == nlohmann::json::array({1, 2, 3}));
    }
}

TEST_CASE("Event client cannot advance after a failed or ambiguous reply", "[web][event]") {
    int status = 200;
    std::string reply;
    SECTION("server error") {
        status = 409;
        reply = R"({"error":"busy"})";
    }
    SECTION("unknown action") { reply = R"({"action":"skip"})"; }
    SECTION("malformed response") { reply = "{"; }
    std::vector<std::string> requests;
    {
        Loopback viewer([&](const httplib::Request &req, httplib::Response &res) {
            requests.push_back(req.path);
            if (requests.size() == 1) {
                res.set_content(R"({"action":"next"})", "application/json");
            } else {
                res.status = status;
                res.set_content(reply, "application/json");
            }
        });
        EventClient client(viewer.port, 3s, nodehammer::example::Format::Phoenix);
        const auto scene = nodehammer::EventBuilder{"event"}.finish();
        REQUIRE(client.showAndWait(scene) == Action::Next);
        const auto expected = status == 409 ? "HTTP 409" : "Unexpected";
        CHECK_THROWS_WITH((void)client.showAndWait(scene),
                          Catch::Matchers::ContainsSubstring(expected));
        CHECK_THROWS_AS((void)client.showAndWait(scene), std::logic_error);
        client.finish();
    }
    CHECK(requests == std::vector<std::string>{"/event", "/event"});
}

TEST_CASE("Event client retries rejected input and ends after the final Next", "[web][event]") {
    std::vector<std::string> requests;
    std::vector<std::string> expected{"/event 1"};
    {
        Loopback viewer([&](const httplib::Request &req, httplib::Response &res) {
            requests.push_back(req.path + " " + req.get_header_value("X-NH-Sequence"));
            if (req.path == "/end") {
                res.status = 204;
            } else if (requests.size() == 2) {
                res.status = 422;
            } else {
                res.set_content(R"({"action":"next"})", "application/json");
            }
        });
        EventClient client(viewer.port, 3s, nodehammer::example::Format::Phoenix);
        const auto scene = nodehammer::EventBuilder{"event"}.finish();
        REQUIRE(client.showAndWait(scene) == Action::Next);
        SECTION("abandon an event that cannot be serialized") {
            nodehammer::EventBuilder unsupported{"event"};
            unsupported.hits("H").add({.element = nodehammer::DetectorElementKey{"sensor", 1}});
            CHECK_THROWS_AS((void)client.showAndWait(unsupported.finish()), nodehammer::Error);
            expected.push_back("/end 1");
        }
        SECTION("viewer rejects the second payload") {
            CHECK_THROWS_WITH((void)client.showAndWait(scene),
                              Catch::Matchers::ContainsSubstring("422"));
            expected.push_back("/event 2");
            SECTION("abandon the job") { expected.push_back("/end 1"); }
            SECTION("retry the same step") {
                CHECK(client.showAndWait(scene) == Action::Next);
                expected.push_back("/event 2");
                expected.push_back("/end 2");
            }
        }
        client.finish();
        client.finish();
        CHECK_THROWS_AS((void)client.showAndWait(scene), std::logic_error);
    }
    CHECK(requests == expected);
}

TEST_CASE("Default C++ client sends the same NHE record used for replay", "[web][event]") {
    std::vector<std::string> bodies;
    std::string type, format;
    nodehammer::EventBuilder event{"run/42"};
    event.hits("H").add({.element = nodehammer::DetectorElementKey{"sensor", UINT64_MAX}});
    const auto scene = event.finish();
    const auto bytes = nodehammer::encodeEventRecord(scene);
    {
        Loopback viewer([&](const httplib::Request &req, httplib::Response &res) {
            type = req.get_header_value("Content-Type");
            format = req.get_header_value("X-NH-Format");
            bodies.push_back(req.body);
            res.set_content(bodies.size() == 1 ? R"({"action":"next"})" : R"({"action":"stop"})",
                            "application/json");
        });
        EventClient client(viewer.port, 3s);
        REQUIRE(client.showAndWait(scene) == Action::Next);
        REQUIRE(client.showRecordAndWait(bytes) == Action::Stop);
    }
    REQUIRE(bodies.size() == 2);
    CHECK(bodies.front() == bodies.back());
    CHECK(bodies.front() ==
          std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
    CHECK(type == "application/x-nhe");
    CHECK(format == "nhe");
}
