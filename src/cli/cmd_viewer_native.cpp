#include "cli_common.hpp"
#include <nodehammer/event_io.hpp>

#include <CLI/CLI.hpp>
#include <detail/file_io.hpp>
#include <viewer/app.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/bag_project_fs.hpp>
#include <viewer/config.hpp>
#include <viewer/event_source.hpp>
#include <viewer/filesystem_project_fs.hpp>
#include <viewer/viewer_connection.hpp>
#include <viewer/watched_filesystem_project_fs.hpp>
#include <web/event_server.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <vector>

namespace {

std::optional<std::string> relativeKeyUnder(std::filesystem::path root,
                                            std::filesystem::path file) {
    root = root.lexically_normal();
    file = file.lexically_normal();

    auto rel = file.lexically_relative(root);
    if (rel.empty() || rel.is_absolute()) {
        return std::nullopt;
    }
    for (const auto &part : rel) {
        if (part == "..") {
            return std::nullopt;
        }
    }
    return rel.generic_string();
}

/// Run the window, and let its exit code be the command's.
///
/// It used to be printed and then dropped on the floor: `main` returned 0 no
/// matter what the viewer reported. Three call sites said so identically, which
/// is why the fix is one function rather than three edits.
void runViewer(nodehammer::viewer::App::Handle &application) {
    const int rc = application->run();
    if (rc != 0) {
        std::println(stderr, "viewer exited with code {}", rc);
        throw nodehammer::cli::detail::CommandFailure{rc};
    }
}

/// Does this path name an archive project?
///
/// `.nhproj` is the extension `project pack` writes and the one the drop
/// handler recognises; `.zip` is what the container actually is, and predates
/// the name. Both open the same `ArchiveProjectFs`, so both are accepted here
/// rather than making the CLI the one place that refuses its own format.
bool isArchivePath(const std::filesystem::path &path) {
    auto ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".nhproj" || ext == ".zip";
}

/// Which of the three window-backed modes is running.
///
/// They were flags on one command: `--screenshot PATH` turned "open a window"
/// into "render and quit", and `--bench PATH` into "measure and quit". A flag
/// that changes what the command *is* reads as an option on the thing it
/// replaces, so they are modes now, and this is what tells the shared body which
/// one it is serving.
enum class NativeMode { Open, Shot, Bench };

/// The window options, and the handles needed to tell whether each was given.
///
/// Declared per mode rather than on `viewer` itself. On the parent they would
/// also parse under `serve`, where a window option means nothing -- which is the
/// state `refuseNativeOnlyOptions` used to paper over with a hand-maintained
/// allowlist. Registering them only where they apply lets the parser refuse
/// them, and the parser cannot fall out of step with the list.
struct WindowOptions {
    CLI::Option *eventFileOpt = nullptr;
    CLI::Option *eventEnergyScaleOpt = nullptr;
    CLI::Option *eventWorldScaleOpt = nullptr;
    CLI::Option *cullModeOpt = nullptr;
    CLI::Option *pauseWhenUnfocusedOpt = nullptr;
    CLI::Option *autoOrbitOpt = nullptr;
    CLI::Option *orbitSpeedOpt = nullptr;
    CLI::Option *angleCutOpt = nullptr;
    CLI::Option *shaderAngleCutOpt = nullptr;
    CLI::Option *cutStartOpt = nullptr;
    CLI::Option *cutEndOpt = nullptr;
    CLI::Option *pbrOpt = nullptr;
    CLI::Option *backgroundOpt = nullptr;
    CLI::Option *cameraTargetXOpt = nullptr;
    CLI::Option *cameraTargetYOpt = nullptr;
    CLI::Option *cameraTargetZOpt = nullptr;
    CLI::Option *cameraDistanceOpt = nullptr;
    CLI::Option *cameraYawOpt = nullptr;
    CLI::Option *cameraPitchOpt = nullptr;
};

/// Add the window and camera options to one mode.
///
/// The bound `cfg`/`camera` are shared across all three, which is safe because
/// exactly one mode ever runs: CLI11 parses at most one subcommand here, so only
/// that mode's options were ever written.
WindowOptions addWindowOptions(CLI::App &sub,
                               const std::shared_ptr<nodehammer::viewer::Config> &cfg,
                               const std::shared_ptr<nodehammer::viewer::Camera> &camera,
                               const std::shared_ptr<float> &yawDeg,
                               const std::shared_ptr<float> &pitchDeg,
                               const std::shared_ptr<std::string> &cullModeStr,
                               const std::shared_ptr<std::string> &backgroundStr) {
    WindowOptions win;
    win.eventFileOpt =
        sub.add_option("--event-file", cfg->event_file, "Native path to an event file")
            ->type_name("PATH");
    sub.add_flag("--event-demo", cfg->event_demo, "Show synthetic ODD collisions and sensor hits")
        ->excludes(win.eventFileOpt);
    std::vector<std::string> eventFormats{"auto", "nhe"};
    for (const auto &format : nodehammer::eventReadFormats()) {
        eventFormats.emplace_back(format.name);
    }
    sub.add_option("--event-format", cfg->event_format, "Input event format")
        ->check(CLI::IsMember(eventFormats))
        ->capture_default_str()
        ->needs(win.eventFileOpt);
    sub.add_option("--event-index", cfg->event_index, "Zero-based event ordinal");
    sub.add_option("--event-key", cfg->event_key, "Select an event by key");
    win.eventEnergyScaleOpt = sub.add_option("--event-energy-scale", cfg->event_energy_scale,
                                             "GeV per Phoenix energy unit (use 0.001 for MeV)")
                                  ->capture_default_str()
                                  ->needs(win.eventFileOpt);
    sub.add_flag("--event-full-azimuth,!--event-follow-cut", cfg->event_full_azimuth,
                 "Keep the full event visible (default) or clip it to the detector cut");
    auto *outlineXray = sub.add_flag("--event-outline-xray", cfg->event_outline_xray,
                                     "Show only sensor outlines through detector material");
    sub.add_option_function<std::string>(
           "--event-xray",
           [cfg](const std::string &mode) {
               using nodehammer::viewer::EventXray;
               cfg->event_xray = mode == "selected" ? EventXray::Selected
                                 : mode == "all"    ? EventXray::All
                                                    : EventXray::Off;
           },
           "Reveal event objects through detector material")
        ->check(CLI::IsMember({"off", "selected", "all"}))
        ->default_str("off")
        ->excludes(outlineXray);
    win.eventWorldScaleOpt = sub.add_option("--event-world-scale", cfg->event_world_scale,
                                            "Detector world units per mm (use 0.1 for ODD)")
                                 ->capture_default_str();
    sub.add_option("--event-cut", cfg->event_cut, "Minimum absolute calorimeter cell energy")
        ->type_name("GEV")
        ->capture_default_str();
    sub.add_option("--width", cfg->width, "Initial window width in pixels")->capture_default_str();
    sub.add_option("--height", cfg->height, "Initial window height in pixels")
        ->capture_default_str();
    sub.add_flag("!--no-vsync", cfg->vsync, "Disable vsync (default: vsync on)");
    win.cullModeOpt =
        sub.add_option("--cull", *cullModeStr,
                       "Backface cull override: auto (per material), force-on, force-off")
            ->capture_default_str();
    win.pauseWhenUnfocusedOpt =
        sub.add_flag("!--no-pause-when-unfocused", cfg->pause_when_unfocused,
                     "Keep rendering when the viewer is unfocused")
            ->capture_default_str();
    win.autoOrbitOpt =
        sub.add_flag("--auto-orbit", cfg->auto_orbit, "Start with camera auto-orbit enabled")
            ->capture_default_str();
    sub.add_flag("--motion-tube-lod", cfg->motion_tube_lod,
                 "Simplify distant groups of solid tubes while the camera moves");
    sub.add_flag_callback(
           "--tube-occlusion", [cfg] { cfg->tube_occlusion = true; },
           "Opt all eligible tube groups into GPU occlusion during motion")
        ->excludes(sub.add_flag_callback(
            "--no-tube-occlusion", [cfg] { cfg->tube_occlusion = false; },
            "Disable GPU tube occlusion even when requested by a rule"));
    win.orbitSpeedOpt =
        sub.add_option("--orbit-speed", cfg->auto_orbit_speed_deg, "Auto-orbit speed in degrees/s")
            ->capture_default_str();
    win.angleCutOpt = sub.add_flag("--angle-cut", cfg->angle_cut, "Start with a capped wedge cut")
                          ->capture_default_str();
    win.shaderAngleCutOpt =
        sub.add_flag("--shader-angle-cut,!--no-shader-angle-cut", cfg->shader_angle_cut,
                     "With --angle-cut, use shader clipping or whole instances without caps");
    win.cutStartOpt =
        sub.add_option("--cut-start", cfg->angle_cut_start_deg, "Angle cut start in degrees")
            ->capture_default_str();
    win.cutEndOpt = sub.add_option("--cut-end", cfg->angle_cut_end_deg, "Angle cut end in degrees")
                        ->capture_default_str();
    win.pbrOpt = sub.add_flag("!--no-pbr", cfg->enable_pbr, "Disable PBR/IBL shading")
                     ->capture_default_str();
    win.backgroundOpt = sub.add_option("--background", *backgroundStr,
                                       "Background: sky, white, black, dark, or #RRGGBB")
                            ->capture_default_str();
    win.cameraTargetXOpt =
        sub.add_option("--camera-target-x", camera->target.x, "Initial camera target X coordinate");
    win.cameraTargetYOpt =
        sub.add_option("--camera-target-y", camera->target.y, "Initial camera target Y coordinate");
    win.cameraTargetZOpt =
        sub.add_option("--camera-target-z", camera->target.z, "Initial camera target Z coordinate");
    win.cameraDistanceOpt =
        sub.add_option("--camera-distance", camera->distance, "Initial camera orbit distance");
    win.cameraYawOpt = sub.add_option("--camera-yaw", *yawDeg, "Initial camera yaw in degrees");
    win.cameraPitchOpt =
        sub.add_option("--camera-pitch", *pitchDeg, "Initial camera pitch in degrees");
    return win;
}

} // namespace

namespace nodehammer::cli::detail {

// `options` is unnamed: the native modes read every setting they need off the
// parser, and the one front-door property that is not on the command line --
// `webAssets` -- belongs to `serve`, which lives in the library half. The
// parameter stays so both registrars are called the same way from `main`.
void registerCmdViewerNative(CLI::App &app, const CliOptions & /*options*/,
                             ir::ImporterRegistry & /*registry*/) {
    // Fills in, does not create. `registerCmdViewer` in the library owns the
    // `viewer` subcommand, its shared options and `serve`, because those have to
    // exist in builds this file is not compiled into -- a wheel above all. It
    // also declares `open`, `shot` and `bench` as stubs that refuse, so that a
    // wheel answers them with a message naming `serve` instead of CLI11's
    // "unexpected argument". What is left here is the window: the options only a
    // window has, and the bodies that replace those refusals.
    CLI::App *viewer = app.get_subcommand("viewer");
    CLI::App *openSub = viewer->get_subcommand("open");
    CLI::App *shotSub = viewer->get_subcommand("shot");
    CLI::App *benchSub = viewer->get_subcommand("bench");

    auto cfg = std::make_shared<nodehammer::viewer::Config>();
    auto initialCamera = std::make_shared<nodehammer::viewer::Camera>();
    auto cameraYawDeg = std::make_shared<float>(0.f);
    auto cameraPitchDeg = std::make_shared<float>(0.f);
    auto cullModeStr = std::make_shared<std::string>("auto");
    auto backgroundStr = std::make_shared<std::string>("sky");

    const auto openWin = addWindowOptions(*openSub, cfg, initialCamera, cameraYawDeg,
                                          cameraPitchDeg, cullModeStr, backgroundStr);
    openSub->add_flag("--present", cfg->start_in_present,
                      "Open a project or event in Present mode");
    auto *eventPort = openSub
                          ->add_option("--event-port", "Listen for blocking event POSTs on "
                                                       "127.0.0.1 (0 picks a free port)")
                          ->type_name("PORT")
                          ->check(CLI::Range(0, 65535))
                          ->excludes(openWin.eventFileOpt)
                          ->excludes(openSub->get_option("--event-demo"));
    const auto shotWin = addWindowOptions(*shotSub, cfg, initialCamera, cameraYawDeg,
                                          cameraPitchDeg, cullModeStr, backgroundStr);
    const auto benchWin = addWindowOptions(*benchSub, cfg, initialCamera, cameraYawDeg,
                                           cameraPitchDeg, cullModeStr, backgroundStr);

    // ── shot ─────────────────────────────────────────────────────────────────
    //
    // Renders one high-res PNG once the scene settles, then quits. `-o` rather
    // than the old `--screenshot PATH`: the destination is this mode's output,
    // and every other command in the tree spells that `-o`.
    auto screenshot = std::make_shared<nodehammer::viewer::PngExportSettings>();
    auto *shotOutOpt =
        shotSub->add_option("-o,--output", "PNG to write")->required()->type_name("FILE");
    shotSub->add_option("--shot-width", screenshot->out_width, "Screenshot output width")
        ->capture_default_str();
    shotSub->add_option("--shot-height", screenshot->out_height, "Screenshot output height")
        ->capture_default_str();
    shotSub
        ->add_option("--supersample", screenshot->supersample,
                     "Screenshot supersampling factor (1-4)")
        ->capture_default_str();

    // ── bench ────────────────────────────────────────────────────────────────
    //
    // Drives a fixed camera/state sequence (cut-on hold/orbit/zoom, then
    // cut-off), measures per-pass GPU time over each window, grabs a screenshot
    // per segment, writes the results JSON, then quits. D3D11 only for the GPU
    // timings.
    auto *benchOutOpt =
        benchSub->add_option("-o,--output", "Results JSON to write")->required()->type_name("FILE");
    auto benchScale = std::make_shared<float>(1.0f);
    benchSub
        ->add_option("--scale", *benchScale,
                     "Bench SSAA on the scene/AO passes (render_scale, 0.25-4). >1 pushes the "
                     "GPU past the refresh so total/composite timings aren't present-paced")
        ->capture_default_str();

    // The one body all three share. They differ in what they ask the App for
    // before it runs, and in nothing else -- the scene, the project and every
    // window option are resolved the same way whether a person is going to look
    // at the result or a file is.
    const auto runNative = [viewer, cfg, initialCamera, cameraYawDeg, cameraPitchDeg, cullModeStr,
                            backgroundStr, screenshot, eventPort,
                            benchScale](NativeMode mode, const WindowOptions &win,
                                        const std::string &outPath) {
        // The only command that never had one. Every other `cmd_*.cpp` has run
        // its body through this since the error model landed; this one instead
        // validated by hand and called `std::exit`, which meant a
        // `file_io::readFile` throw below had no handler at all and reached
        // `std::terminate`.
        runOrReport("viewer", [&] {
            if (*win.cullModeOpt) {
                using nodehammer::viewer::CullOverride;
                CullOverride cull = CullOverride::Auto;
                if (*cullModeStr == "force-on") {
                    cull = CullOverride::ForceCull;
                } else if (*cullModeStr == "force-off") {
                    cull = CullOverride::ForceNoCull;
                } else if (*cullModeStr != "auto") {
                    throw CLI::ValidationError("--cull",
                                               "must be one of: auto, force-on, force-off");
                }
                cfg->cull = cull;
                cfg->startup_overrides.cull = cull;
            }
            if (*win.pauseWhenUnfocusedOpt) {
                cfg->startup_overrides.pause_when_unfocused = cfg->pause_when_unfocused;
            }
            if (*win.autoOrbitOpt) {
                cfg->startup_overrides.auto_orbit = cfg->auto_orbit;
            }
            if (*win.orbitSpeedOpt) {
                cfg->startup_overrides.auto_orbit_speed_deg = cfg->auto_orbit_speed_deg;
            }
            if (*win.angleCutOpt) {
                cfg->startup_overrides.angle_cut = cfg->angle_cut;
            }
            if (*win.shaderAngleCutOpt) {
                cfg->startup_overrides.shader_angle_cut = cfg->shader_angle_cut;
            }
            if (*win.cutStartOpt) {
                cfg->startup_overrides.angle_cut_start_deg = cfg->angle_cut_start_deg;
            }
            if (*win.cutEndOpt) {
                cfg->startup_overrides.angle_cut_end_deg = cfg->angle_cut_end_deg;
            }
            if (*win.pbrOpt) {
                cfg->startup_overrides.enable_pbr = cfg->enable_pbr;
            }
            if (*win.backgroundOpt) {
                auto parsedBg = nodehammer::viewer::parseBackgroundSpec(*backgroundStr);
                if (!parsedBg) {
                    throw CLI::ValidationError(
                        "--background", "must be sky, white, black, dark, or a #RRGGBB hex color");
                }
                cfg->startup_overrides.background = *parsedBg;
            }

            const bool hasCameraOption = *win.cameraTargetXOpt || *win.cameraTargetYOpt ||
                                         *win.cameraTargetZOpt || *win.cameraDistanceOpt ||
                                         *win.cameraYawOpt || *win.cameraPitchOpt;
            const bool hasAllCameraOptions = *win.cameraTargetXOpt && *win.cameraTargetYOpt &&
                                             *win.cameraTargetZOpt && *win.cameraDistanceOpt &&
                                             *win.cameraYawOpt && *win.cameraPitchOpt;
            if (hasCameraOption && !hasAllCameraOptions) {
                throw nodehammer::Error{
                    nodehammer::codes::kFatalCliUsage,
                    "camera URL restore requires target x/y/z, distance, yaw, and pitch"};
            }
            if (hasAllCameraOptions) {
                if (initialCamera->distance <= 0.f) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                            "--camera-distance must be positive"};
                }
                initialCamera->yaw = glm::radians(*cameraYawDeg);
                initialCamera->pitch = glm::radians(*cameraPitchDeg);
                cfg->initial_camera = *initialCamera;
                cfg->startup_overrides.camera = *initialCamera;
            }

            // Read off the subcommand rather than from Options this file owns:
            // the library declared them, and the parser is where the values are.
            const auto text = [viewer](const char *name) {
                const CLI::Option *opt = viewer->get_option(name);
                return opt->count() > 0 ? opt->as<std::string>() : std::string{};
            };
            const std::string inputPath = text("--input");
            const std::string configPath = text("--config");
            std::string projectPath = text("path");
            if (const std::string title = text("--title"); !title.empty()) {
                cfg->title = title;
            }

            cfg->event_world_scale_explicit = win.eventWorldScaleOpt->count() > 0;
            const bool hasEvents = *win.eventFileOpt || cfg->event_demo;
            // Keep Explore available for choosing files on an ordinary empty launch.
            if (!hasEvents && projectPath.empty() && (inputPath.empty() || configPath.empty())) {
                cfg->start_in_present = false;
            }
            const bool archivePath = isArchivePath(projectPath);
            const bool selectExample = !hasEvents && (!cfg->event_key.empty() || cfg->event_index);
            if (selectExample && (!archivePath || eventPort->count())) {
                throw nodehammer::Error{
                    nodehammer::codes::kFatalCliUsage,
                    "Selecting an event requires --event-file, --event-demo or a project example"};
            }
            if (*win.eventEnergyScaleOpt && cfg->event_format != "auto" &&
                !std::ranges::any_of(nodehammer::eventReadFormats(), [&](const auto &format) {
                    return format.name == cfg->event_format && format.configurableEnergy;
                })) {
                throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                        "--event-energy-scale applies only to Phoenix JSON"};
            }
            if (!std::isfinite(cfg->event_energy_scale) || cfg->event_energy_scale <= 0.) {
                throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                        "--event-energy-scale must be finite and positive"};
            }
            if (!std::isfinite(cfg->event_world_scale) || cfg->event_world_scale <= 0.f) {
                throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                        "--event-world-scale must be finite and positive"};
            }
            if (!std::isfinite(cfg->event_cut) || cfg->event_cut < 0.f) {
                throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                        "--event-cut must be finite and non-negative"};
            }
            if (*win.eventFileOpt) {
                std::error_code ec;
                if (!std::filesystem::is_regular_file(cfg->event_file, ec)) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            "expected a readable event file", cfg->event_file};
                }
            }
            // A partial root selection is useful interactively, but a scripted
            // capture cannot ask the user to complete the detector project.
            if (mode != NativeMode::Open && (inputPath.empty() != configPath.empty())) {
                throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                        "Detector captures require both --input and --config"};
            }
            if (mode != NativeMode::Open && inputPath.empty() && !hasEvents && !archivePath) {
                throw nodehammer::Error{
                    nodehammer::codes::kFatalCliUsage,
                    std::format("`viewer {}` needs --input, --event-file or --event-demo",
                                mode == NativeMode::Shot ? "shot" : "bench")};
            }

            // An event-only session has no implicit detector project.
            cfg->live_events = eventPort->count() != 0;
            const bool implicitProject =
                projectPath.empty() && inputPath.empty() && !hasEvents && !cfg->live_events;
            if (implicitProject) {
                std::error_code cwd_ec;
                const auto cwd = std::filesystem::current_path(cwd_ec);
                if (cwd_ec) {
                    throw nodehammer::Error{
                        nodehammer::codes::kFatalCliPathNotFound,
                        std::format("cannot read current working directory: {}", cwd_ec.message())};
                }
                projectPath = cwd.string();
            }

            nodehammer::web::EventServer eventServer;
            auto windowConfig = *cfg;
            if (cfg->live_events) {
                windowConfig.connection = std::make_shared<nodehammer::viewer::ViewerConnection>();
                windowConfig.connection->setEventOptions(
                    {.world_scale = cfg->event_world_scale, .cell_cut = cfg->event_cut});
                eventServer =
                    nodehammer::web::serveEvents(windowConfig.connection, eventPort->as<int>());
                windowConfig.stop_event_server = [&eventServer] { eventServer.stop(); };
                std::println(stderr, "viewer: listening for events at http://127.0.0.1:{}/event",
                             eventServer.port());
            }
            nodehammer::viewer::App::Handle application(std::move(windowConfig));
            if (implicitProject && configPath.empty() && mode == NativeMode::Open &&
                application->restoreNativeProject()) {
                runViewer(application);
                return;
            }
            if (cfg->event_demo) {
                application->setEvents(nodehammer::viewer::demoEvents());
            } else if (*win.eventFileOpt) {
                const auto scale = *win.eventEnergyScaleOpt ? std::optional{cfg->event_energy_scale}
                                                            : std::nullopt;
                application->startEventFile(scale);
            }
            if (mode == NativeMode::Shot) {
                application->requestScreenshot(outPath, *screenshot);
            } else if (mode == NativeMode::Bench) {
                const std::string eventLabel = cfg->event_demo ? "event-demo" : cfg->event_file;
                application->requestBench(outPath,
                                          !inputPath.empty() ? inputPath
                                          : hasEvents        ? eventLabel
                                                             : projectPath,
                                          *benchScale);
            }

            // Positional project mode. A directory opens as a live
            // FilesystemProjectFs (watched, so edits under the tree reload); a
            // .nhproj opens as a live ArchiveProjectFs. --config / --input, if
            // supplied, name the root keys *inside* the project (used verbatim,
            // not resolved against the filesystem); otherwise the user picks roots
            // from the project panel, like a dragged-in folder or archive.
            if (!projectPath.empty()) {
                const std::filesystem::path path_abs{projectPath};
                if (!std::filesystem::exists(path_abs)) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            std::format("path not found: {}", projectPath),
                                            projectPath};
                }
                if (std::filesystem::is_directory(path_abs)) {
                    if (selectExample ||
                        (mode != NativeMode::Open && inputPath.empty() && !hasEvents)) {
                        throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                                "Expected a detector archive", projectPath};
                    }
                    application->setProject(
                        std::make_unique<nodehammer::viewer::WatchedFilesystemProjectFs>(
                            std::make_unique<nodehammer::viewer::FilesystemProjectFs>(path_abs)));
                } else if (isArchivePath(path_abs)) {
                    auto archive = std::make_unique<nodehammer::viewer::ArchiveProjectFs>(path_abs);
                    if (archive->status() == nodehammer::viewer::ProjectFsStatus::Error) {
                        throw nodehammer::Error{nodehammer::codes::kFatalProjectPack,
                                                "Cannot read detector archive", projectPath};
                    }
                    const auto manifest = archive->manifest();
                    if ((selectExample || (!hasEvents && mode != NativeMode::Open)) &&
                        !manifest.event_error.empty()) {
                        throw nodehammer::Error{nodehammer::codes::kFatalEventRecording,
                                                manifest.event_error, projectPath};
                    }
                    if (selectExample && manifest.event_source.empty()) {
                        throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                                "Project has no default recording", projectPath};
                    }
                    if (mode != NativeMode::Open && inputPath.empty() && !hasEvents &&
                        manifest.geometry_key.empty()) {
                        throw nodehammer::Error{nodehammer::codes::kFatalCliUsage,
                                                "Detector capture needs project entry keys",
                                                projectPath};
                    }
                    application->setProject(std::move(archive));
                } else {
                    throw nodehammer::Error{
                        nodehammer::codes::kFatalCliUsage,
                        std::format("positional path must be a .nhproj archive or a "
                                    "directory: {}",
                                    projectPath),
                        projectPath};
                }
                if (!configPath.empty() && !inputPath.empty()) {
                    application->setRootKeys(configPath, inputPath);
                }
                runViewer(application);
                return;
            }

            // Native CLI flow: if both roots live under the launch CWD, mount that
            // directory as a real filesystem project so the tree can expose
            // neighbouring includes/assets. Roots outside CWD use a lazy filesystem
            // mount at their common ancestor, preserving config dependencies too.
            // Existence checks happen here so typos exit before the window opens;
            // build failures show up as red text in the project panel.
            // The web flow lives in src/web/viewer_main.cpp.
            if (!inputPath.empty()) {
                const std::filesystem::path config_path{configPath};
                const std::filesystem::path geometry_path{inputPath};
                if (!configPath.empty() && !std::filesystem::exists(config_path)) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            std::format("config file not found: {}", configPath),
                                            configPath};
                }
                if (!std::filesystem::exists(geometry_path)) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            std::format("input file not found: {}", inputPath),
                                            inputPath};
                }

                std::error_code path_ec;
                const auto launch_cwd = std::filesystem::current_path(path_ec);
                if (path_ec) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            std::format("cannot read current working directory: {}",
                                                        path_ec.message())};
                }
                const auto cwd = std::filesystem::canonical(launch_cwd, path_ec);
                if (path_ec) {
                    throw nodehammer::Error{
                        nodehammer::codes::kFatalCliPathNotFound,
                        std::format("cannot resolve current working directory: {}",
                                    path_ec.message())};
                }
                const auto geometry_abs = std::filesystem::canonical(geometry_path, path_ec);
                if (path_ec) {
                    throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                            std::format("cannot resolve input file '{}': {}",
                                                        inputPath, path_ec.message()),
                                            inputPath};
                }

                if (!configPath.empty()) {
                    const auto config_abs = std::filesystem::canonical(config_path, path_ec);
                    if (path_ec) {
                        throw nodehammer::Error{nodehammer::codes::kFatalCliPathNotFound,
                                                std::format("cannot resolve config file '{}': {}",
                                                            configPath, path_ec.message()),
                                                configPath};
                    }
                    if (config_abs == geometry_abs) {
                        throw nodehammer::Error{
                            nodehammer::codes::kFatalCliUsage,
                            std::format("--config and --input point at the same file: {}",
                                        configPath),
                            configPath};
                    }

                    auto config_key = relativeKeyUnder(cwd, config_abs);
                    auto geometry_key = relativeKeyUnder(cwd, geometry_abs);
                    if (config_key && geometry_key) {
                        application->setProject(
                            std::make_unique<nodehammer::viewer::WatchedFilesystemProjectFs>(
                                std::make_unique<nodehammer::viewer::FilesystemProjectFs>(cwd)));
                        application->setRootKeys(std::move(*config_key), std::move(*geometry_key));
                        runViewer(application);
                        return;
                    }

                    // A two-file bag loses every Lua use()/include() and TOML
                    // include dependency. Mount a common ancestor instead. The
                    // filesystem backend reads/lists lazily; do not install a
                    // recursive watcher on a potentially very broad root here.
                    auto mount = config_abs.parent_path();
                    while (!relativeKeyUnder(mount, geometry_abs) && mount != mount.parent_path()) {
                        mount = mount.parent_path();
                    }
                    config_key = relativeKeyUnder(mount, config_abs);
                    geometry_key = relativeKeyUnder(mount, geometry_abs);
                    if (config_key && geometry_key) {
                        application->setProject(
                            std::make_unique<nodehammer::viewer::FilesystemProjectFs>(mount));
                        application->setRootKeys(std::move(*config_key), std::move(*geometry_key));
                        runViewer(application);
                        return;
                    }
                }

                auto bag = std::make_unique<nodehammer::viewer::BagProjectFs>();

                std::string config_key;
                if (!configPath.empty()) {
                    auto bytes = nodehammer::detail::file_io::readFile(config_path);
                    config_key = config_path.filename().string();
                    bag->addBytes(config_key, std::span<const std::byte>{bytes});
                }
                std::string geometry_key = geometry_path.filename().string();
                if (geometry_key == config_key) {
                    throw nodehammer::Error{
                        nodehammer::codes::kFatalCliUsage,
                        std::format("--config and --input point at the same file: {}", configPath),
                        configPath};
                }
                {
                    auto bytes = nodehammer::detail::file_io::readFile(geometry_path);
                    bag->addBytes(geometry_key, std::span<const std::byte>{bytes});
                }

                application->setProject(std::move(bag));
                application->setRootKeys(std::move(config_key), std::move(geometry_key));
            }

            runViewer(application);
        });
    };

    openSub->callback([=] { runNative(NativeMode::Open, openWin, {}); });
    shotSub->callback([=] {
        std::string out;
        shotOutOpt->results(out);
        runNative(NativeMode::Shot, shotWin, out);
    });
    benchSub->callback([=] {
        std::string out;
        benchOutOpt->results(out);
        runNative(NativeMode::Bench, benchWin, out);
    });

    // A bare `nodehammer viewer` opens a window, which is what a .desktop
    // `Exec=` or an installer shortcut invokes (#74). It replaces the library's
    // refusal rather than adding to it.
    viewer->callback([=] {
        if (viewer->get_subcommands().empty()) {
            runNative(NativeMode::Open, openWin, {});
        }
    });
}

} // namespace nodehammer::cli::detail
