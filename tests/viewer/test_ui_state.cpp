#include <viewer/ui/ui_context.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace nodehammer::viewer;
using namespace nodehammer::viewer::ui;

TEST_CASE("Project controls record a request for the current frame only") {
    using Request = UiActions::ProjectRequest;
    UiActions actions;
    auto first = Request::None;
    actions.bindProjectRequests(first);
    const UiActions &panel = actions;
    CHECK(first == Request::None);
    SECTION("Menu or View panel closes the project") {
        panel.close_project();
        CHECK(first == Request::Close);
    }
    SECTION("Menu converts a folder to an archive") {
        panel.create_archive_from_scene();
        CHECK(first == Request::CreateArchive);
    }
    const auto previous = first;
    auto next = Request::None;
    actions.bindProjectRequests(next);
    CHECK(next == Request::None);
    panel.close_project();
    CHECK(next == Request::Close);
    CHECK(first == previous);
}

TEST_CASE("Viewer starts publications in Present and local and live sessions in Explore") {
    Config cfg;
    CHECK(initialDesktopMode(cfg) == DesktopMode::Basic);
    cfg.event_file = "my-event.nhe";
    CHECK(initialDesktopMode(cfg) == DesktopMode::Basic);
    cfg.event_file.clear();
    cfg.published_events = true;
    CHECK(initialDesktopMode(cfg) == DesktopMode::Kiosk);
    cfg.published_events = false;
    cfg.web_archive_url = "detector.nhproj";
    CHECK(initialDesktopMode(cfg) == DesktopMode::Kiosk);
    cfg.live_events = true;
    CHECK(initialDesktopMode(cfg) == DesktopMode::Basic);
}

TEST_CASE("Local viewers can opt into Present while live sessions stay in Explore") {
    Config cfg;
    cfg.start_in_present = true;
    CHECK(initialDesktopMode(cfg) == DesktopMode::Kiosk);
    cfg.event_file = "my-event.nhe";
    CHECK(initialDesktopMode(cfg) == DesktopMode::Kiosk);
    cfg.event_file.clear();
    cfg.live_events = true;
    CHECK(initialDesktopMode(cfg) == DesktopMode::Basic);
}

TEST_CASE("Present hides its controls only after the scene is ready and wakes on input") {
    UiState state;
    state.setMode(DesktopMode::Kiosk);
    CHECK(state.presentationAlpha(20., false, false) == 1.f);
    CHECK(state.presentationAlpha(40., false, false) == 1.f);
    CHECK(state.presentationAlpha(44., true, false) == 1.f);
    CHECK(state.presentationAlpha(44.125, true, false) == .5f);
    CHECK(state.presentationAlpha(45., true, false) == 0.f);
    CHECK(state.presentationAlpha(46., true, true) == 1.f);
    CHECK(state.presentationAlpha(50., true, false) == 0.f);
    state.setMode(DesktopMode::Basic);
    state.setMode(DesktopMode::Kiosk);
    CHECK(state.presentationAlpha(55., true, false) == 1.f);
}

TEST_CASE("Viewer selections follow the user between Explore and Workspace") {
    UiState state;
    state.show_debug = true;
    state.show_project = false;
    state.tree_style.height = 24;
    state.dockspace_built = true;
    state.focus_geometry = true;
    state.updateExploreTab(true);
    REQUIRE(state.tab == ExploreTab::Detector);
    CHECK_FALSE(state.focus_geometry);
    state.setMode(DesktopMode::Advanced);
    CHECK(state.focus_geometry);
    state.setMode(DesktopMode::Kiosk);
    CHECK(state.previous_mode == DesktopMode::Advanced);
    state.setMode(state.previous_mode);
    CHECK(state.mode == DesktopMode::Advanced);
    state.setMode(DesktopMode::Basic);
    state.updateExploreTab(false);
    CHECK(state.tab == ExploreTab::Project);
    state.focus_events = true;
    state.updateExploreTab(false);
    REQUIRE(state.tab == ExploreTab::Events);
    state.setMode(DesktopMode::Advanced);
    CHECK(state.focus_events);
    CHECK_FALSE(state.focus_geometry);
    CHECK(state.show_debug);
    CHECK_FALSE(state.show_project);
    CHECK(state.dockspace_built);
    CHECK(state.tree_style.height == 24);
}
