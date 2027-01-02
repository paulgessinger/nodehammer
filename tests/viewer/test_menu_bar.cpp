#include <viewer/build_session.hpp>
#include <viewer/scene_build_job.hpp>
#include <viewer/scene_renderer.hpp>
#include <viewer/ui/menu_bar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace nodehammer::viewer;
using namespace nodehammer::viewer::ui;

TEST_CASE("Viewer menus reflect the current frame and dispatch through its actions") {
    Config cfg;
    Camera camera;
    RenderQualitySettings quality;
    PngExportSettings png;
    BuildSession session;
    SceneBuildJob job;
    SceneRenderer renderer;
    platform::PlatformWindowState window;
    std::string config_key, geometry_key, error;
    ViewerUiContext ctx{.cfg = cfg,
                        .quality = quality,
                        .quality_defaults = quality,
                        .export_settings = png,
                        .project = nullptr,
                        .build_session = session,
                        .build_job = job,
                        .scene_renderer = renderer,
                        .camera = camera,
                        .notifications = nullptr,
                        .platform_window_state = window,
                        .root_config_key = config_key,
                        .root_geometry_key = geometry_key,
                        .build_error = error};
    UiState state;
    UiActions actions;
    const auto menu = [&] {
        ViewerMenu items;
        items.refresh(state, ctx, actions);
        return items;
    };
    using Command = MenuCommand;

    SECTION("Explore and Workspace share modes and respect scene availability") {
        CHECK_FALSE(menu().enabled(Command::Present));
        CHECK_FALSE(menu().enabled(Command::Events));
        CHECK(menu().enabled(Command::Workspace));
        state.tab = ExploreTab::Events;
        runMenuCommand(Command::Workspace, state, actions);
        CHECK(state.focus_events);
        CHECK(menu().enabled(Command::Events));
        runMenuCommand(Command::Events, state, actions);
        CHECK_FALSE(state.focus_events);
        const auto workspace = menu();
        const auto events = std::ranges::find(workspace.view, Command::Events, &MenuItem::command);
        REQUIRE(events != workspace.view.end());
        CHECK_FALSE(events->checked);
        ctx.has_scene = true;
        CHECK(menu().enabled(Command::Present));
        runMenuCommand(Command::Present, state, actions);
        CHECK(state.previous_mode == DesktopMode::Advanced);
        ctx.has_scene = false;
        const auto loading = menu();
        REQUIRE_FALSE(loading.modes.empty());
        CHECK(loading.modes.front().command == Command::Present);
        CHECK(loading.modes.front().checked);
        CHECK(loading.view.empty());
    }

    SECTION("A command can become unavailable between menu selection and dispatch") {
        actions.open_archive = [] {};
        const auto before = menu();
        CHECK(before.enabled(Command::OpenArchive));
        ctx.archive_fetch_pending = true;
        CHECK_FALSE(menu().enabled(Command::OpenArchive));
        ctx.archive_fetch_pending = false;
        ctx.viewer_locked = true;
        CHECK_FALSE(menu().enabled(Command::OpenArchive));
        CHECK_FALSE(menu().enabled(Command::None));
        actions.save_archive = [] {};
        ctx.is_archive_mode = true;
        CHECK_FALSE(menu().enabled(Command::SaveArchive));
        ctx.archive_unbound = true;
        CHECK(menu().enabled(Command::SaveArchive));
    }

    SECTION("Native commands are consumed once and never bypass a prompt") {
        NativeMenu native;
        int opens = 0;
        actions.open_archive = [&] { ++opens; };
        native.update = [&](const ViewerMenu &items, bool blocked) {
            CHECK(blocked == ctx.menu_blocked);
            CHECK(items.enabled(Command::OpenArchive) == !ctx.archive_fetch_pending);
        };
        ctx.menu_blocked = true;
        native.pending = Command::OpenArchive;
        native.render(state, ctx, actions);
        ctx.menu_blocked = false;
        native.render(state, ctx, actions);
        CHECK(opens == 0);
        native.pending = Command::OpenArchive;
        ctx.archive_fetch_pending = true;
        native.render(state, ctx, actions);
        CHECK(opens == 0);
        ctx.archive_fetch_pending = false;
        native.pending = Command::OpenArchive;
        native.render(state, ctx, actions);
        native.render(state, ctx, actions);
        CHECK(opens == 1);
    }

    SECTION("Project actions stay deferred and are rebound each frame") {
        using Request = UiActions::ProjectRequest;
        auto old_request = Request::None, request = Request::None;
        actions.bindProjectRequests(old_request);
        ctx.can_close_project = true;
        const auto before = menu();
        REQUIRE(before.enabled(Command::CloseProject));
        actions.bindProjectRequests(request);
        CHECK(before == menu());
        runMenuCommand(Command::CloseProject, state, actions);
        CHECK(request == Request::Close);
        CHECK(old_request == Request::None);
    }
}
