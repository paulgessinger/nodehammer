#include "launch.hpp"

#include <viewer/app.hpp>

#include <utility>

namespace nodehammer::desktop {

int run(std::vector<std::filesystem::path> files) {
    viewer::Config config;
    config.title = "Nodehammer";
    config.desktop_app = true;
    viewer::App::Handle app(std::move(config));
    app->queueOpenFiles(std::move(files));
    return app->run();
}

} // namespace nodehammer::desktop
