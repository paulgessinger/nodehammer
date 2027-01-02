#include "launch.hpp"

#include <viewer/app.hpp>
#include <viewer/event_file.hpp>
#include <viewer/platform.hpp>

#include <algorithm>
#include <deque>
#include <memory>
#include <utility>

namespace nodehammer::desktop {

viewer::LaunchHooks makeLaunchHooks(std::vector<std::filesystem::path> files) {
    using Files = viewer::LaunchHooks::Files;
    using InitialProject = viewer::LaunchHooks::InitialProject;

    auto requests = std::make_shared<std::deque<Files>>();
    viewer::LaunchHooks launch;
    launch.queue_files = [requests](Files batch) {
        if (!batch.empty()) {
            requests->push_back(std::move(batch));
        }
    };
    launch.queue_files(std::move(files));
    launch.on_ready = [requests] {
        // Only a plain launch may resume a saved loose-file project. An
        // explicit archive owns its own files and needn't acquire the slot.
        if (requests->empty()) {
            return InitialProject::Restore;
        }
        const bool archive = std::ranges::any_of(requests->front(), [](const auto &path) {
            return viewer::isProjectArchive(path.filename().string());
        });
        return archive ? InitialProject::OpenFiles : InitialProject::Empty;
    };
    launch.poll_files = [requests] {
        if (requests->empty()) {
            return Files{};
        }
        auto batch = std::move(requests->front());
        requests->pop_front();
        return batch;
    };
    launch.choose_export_path = &viewer::platform::Platform::pickPngPath;
    launch.bundled_runtime = viewer::platform::bundledWebRuntime();
    return launch;
}

int run(std::vector<std::filesystem::path> files) {
    viewer::Config config;
    config.title = "Nodehammer";
    viewer::App::Handle app(std::move(config), makeLaunchHooks(std::move(files)));
    return app->run();
}

} // namespace nodehammer::desktop
