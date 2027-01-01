#include <viewer/app_state.hpp>
#include <viewer/lighting.hpp>
#include <viewer/web_project_persistence.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <glm/gtc/constants.hpp>

#include <string_view>

using namespace nodehammer::viewer;

TEST_CASE("A delayed or failed browser restore protects the previous project") {
    using namespace std::chrono_literals;
    WebProjectPersistence state;
    const auto now = WebProjectPersistence::Clock::now();
    state.beginRestore(1);
    CHECK_FALSE(state.confirmReplacement());
    CHECK_FALSE(state.unsaved(1));
    CHECK_FALSE(state.due(2, now));
    CHECK_FALSE(state.due(2, now + 5s));
    CHECK(state.beginWrite(2) == 0);
    SECTION("A miss lets a new edit save after the debounce") {
        state.finishRestore(true);
        CHECK_FALSE(state.due(2, now + 1s));
        CHECK(state.due(2, now + 2s));
    }
    SECTION("A skipped restore remains protected across a project swap") {
        state.finishRestore(false);
        state.reset();
        CHECK(state.unsaved(1));
        CHECK(state.beginWrite(1) == 0);
    }
    SECTION("A failed restore requires confirmation before replacing the saved copy") {
        state.finishRestore(false);
        REQUIRE(state.canReplaceSavedCopy());
        CHECK(state.beginWrite(2) == 0);
        REQUIRE(state.confirmReplacement());
        CHECK_FALSE(state.confirmReplacement());
        const auto request = state.beginWrite(2);
        REQUIRE(request != 0);
        CHECK(state.unsaved(2));
        CHECK(state.complete(request, true));
        CHECK_FALSE(state.unsaved(2));
    }
}

TEST_CASE("Unloading while browser recovery is blocked preserves the saved build roots") {
    WebProjectPersistence slot;
    const ProjectManifest saved{"detector.toml", "detector.nhb"};
    slot.beginRestore(1);
    CHECK(slot.rootsForSave(saved, {}).config_key == saved.config_key);
    slot.finishRestore(false);
    const ProjectManifest other{"other.toml", "other.nhb"};
    const auto kept = slot.rootsForSave(saved, other);
    ViewerConfigState state;
    state.root_config_key = kept.config_key;
    state.root_geometry_key = kept.geometry_key;
    const auto restored = viewerConfigStateFromToml(viewerConfigStateToToml(state));
    REQUIRE(restored);
    CHECK(restored->root_config_key == saved.config_key);
    CHECK(restored->root_geometry_key == saved.geometry_key);
    slot.beginRestore(1);
    slot.finishRestore(true);
    CHECK(slot.rootsForSave(saved, other).config_key == other.config_key);
}

TEST_CASE("Browser autosave waits for a successful commit of the current project") {
    using namespace std::chrono_literals;
    WebProjectPersistence state;
    const auto now = WebProjectPersistence::Clock::now();
    const auto first = state.beginWrite(3);
    REQUIRE(first != 0);
    CHECK(state.unsaved(3));
    CHECK(state.beginWrite(3) == 0);
    CHECK(state.complete(first, false));
    CHECK(state.unsaved(3));
    CHECK_FALSE(state.due(3, now + 5s)); // avoid a quota-error loop
    const auto retry = state.beginWrite(3);
    REQUIRE(retry != 0);
    CHECK_FALSE(state.due(4, now));
    CHECK(state.complete(retry, true));
    CHECK_FALSE(state.unsaved(3));
    CHECK(state.due(4, now + 2s));
    const auto late = state.beginWrite(4);
    state.reset();
    const auto replacement = state.beginWrite(4);
    REQUIRE(replacement != 0);
    CHECK_FALSE(state.complete(late, true));
    CHECK(state.unsaved(4));
    CHECK(state.complete(replacement, true));
    CHECK_FALSE(state.unsaved(4));
}

TEST_CASE("published archives keep independent viewer settings on a shared origin") {
    const std::string cld = "https://example.org/cld/scene.nhproj?token=private";
    const std::string idea = "https://example.org/idea/scene.nhproj?token=private";
    const auto key = viewerConfigStateKey(cld);
    CHECK(viewerConfigStateKey("") == "viewer-state.toml");
    CHECK(key != viewerConfigStateKey(""));
    CHECK(key != viewerConfigStateKey(idea));
    CHECK(key == viewerConfigStateKey(cld));
    CHECK(key.find("private") == std::string::npos);
    CHECK(publishedArchiveName({}) == "project.cbf29ce484222325.nhproj");
}

TEST_CASE("a publication only saves a view once its camera is framed") {
    Config cfg;
    CHECK(canSaveViewerState(cfg, false)); // app can save selection before a build
    cfg.web_archive_url = "https://example.org/cld/scene.nhproj";
    CHECK_FALSE(canSaveViewerState(cfg, false));
    CHECK(canSaveViewerState(cfg, true));
    cfg.presentation = PresentationMode::Surface;
    CHECK_FALSE(canSaveViewerState(cfg, true));
}

TEST_CASE("Event input stays live while a detector is pending but captures wait for it") {
    ViewerContent content;
    CHECK_FALSE(content.interactive());
    CHECK_FALSE(content.captureReady(false));

    content.has_event = true;
    CHECK(content.interactive());
    CHECK(content.eventOnly());
    CHECK(content.captureReady(false));

    // One root selected, a failed build and a slow first build all have
    // drawable event data and no resident detector.
    content.has_roots = true;
    CHECK(content.interactive());
    CHECK_FALSE(content.eventOnly());
    CHECK_FALSE(content.captureReady(false));

    content.has_detector = true;
    CHECK(content.interactive());
    CHECK_FALSE(content.captureReady(false));
    CHECK(content.captureReady(true));

    content.has_event = false;
    CHECK(content.interactive());
    CHECK(content.captureReady(true));
}

TEST_CASE("Event sessions keep the saved detector pose and cuts while updating other settings") {
    ViewerConfigState before;
    before.camera.emplace();
    before.camera->distance = 42.f;
    before.angle_cut = true;
    before.boolean_cut = true;
    before.shader_angle_cut = false;
    before.angle_cut_start_deg = 34.f;
    before.angle_cut_end_deg = 207.f;
    Config cfg;
    cfg.cull = CullOverride::ForceNoCull;
    Camera camera;
    camera.distance = 4200.f;
    const auto saved = viewerConfigStateFrom(cfg, camera, &before);
    REQUIRE(saved.camera.has_value());
    CHECK(saved.camera->distance == 42.f);
    CHECK(saved.angle_cut);
    CHECK(saved.boolean_cut);
    CHECK_FALSE(saved.shader_angle_cut);
    CHECK(saved.angle_cut_start_deg == 34.f);
    CHECK(saved.angle_cut_end_deg == 207.f);
    CHECK(saved.cull == cfg.cull);
    before.camera.reset();
    CHECK_FALSE(viewerConfigStateFrom(cfg, camera, &before).camera.has_value());
    CHECK(viewerConfigStateFrom(cfg, camera).camera->distance == 4200.f);
}

TEST_CASE("viewer config state round-trips through TOML") {
    Config cfg;
    cfg.cull = CullOverride::ForceNoCull;
    cfg.pause_when_unfocused = false;
    cfg.auto_orbit = true;
    cfg.auto_orbit_speed_deg = 22.5f;
    cfg.angle_cut = true;
    cfg.shader_angle_cut = false;
    cfg.angle_cut_start_deg = 12.0f;
    cfg.angle_cut_end_deg = 123.0f;
    cfg.enable_pbr = false;

    Camera camera;
    camera.target = {1.f, 2.f, 3.f};
    camera.distance = 42.f;
    camera.yaw = glm::half_pi<float>();
    camera.pitch = -0.25f;
    camera.projection = ProjectionMode::Orthographic;
    camera.fov_deg = 45.f;
    camera.near_plane = 0.1f;
    camera.far_plane = 500.f;

    auto state = viewerConfigStateFrom(cfg, camera);
    state.show_project = false;
    state.show_geometry = false;
    state.show_status = true;
    state.show_debug = false;

    auto parsed = viewerConfigStateFromToml(viewerConfigStateToToml(state));
    REQUIRE(parsed.has_value());

    Config restored_cfg;
    Camera restored_camera;
    applyViewerConfigState(*parsed, restored_cfg, &restored_camera);

    CHECK(parsed->show_project == false);
    CHECK_FALSE(parsed->show_geometry);
    CHECK(parsed->show_status == true);
    CHECK(parsed->show_view == true);
    CHECK(parsed->show_debug == false);
    CHECK(restored_cfg.cull == CullOverride::ForceNoCull);
    CHECK(restored_cfg.pause_when_unfocused == false);
    CHECK(restored_cfg.auto_orbit == true);
    CHECK(restored_cfg.auto_orbit_speed_deg == 22.5f);
    CHECK(restored_cfg.angle_cut == true);
    CHECK(restored_cfg.shader_angle_cut == false);
    CHECK(restored_cfg.angle_cut_start_deg == 12.0f);
    CHECK(restored_cfg.angle_cut_end_deg == 123.0f);
    CHECK(restored_cfg.enable_pbr == false);
    CHECK(restored_camera.target == camera.target);
    CHECK(restored_camera.distance == camera.distance);
    CHECK(restored_camera.yaw == Catch::Approx(camera.yaw));
    CHECK(restored_camera.pitch == Catch::Approx(camera.pitch));
    CHECK(restored_camera.projection == camera.projection);
    CHECK(restored_camera.fov_deg == camera.fov_deg);
    CHECK(restored_camera.near_plane == camera.near_plane);
    CHECK(restored_camera.far_plane == camera.far_plane);
}

TEST_CASE("viewer settings saved before the Geometry panel still show it by default") {
    const auto parsed = viewerConfigStateFromToml("[ui]\nshow_project = false\n");
    REQUIRE(parsed.has_value());
    CHECK_FALSE(parsed->show_project);
    CHECK(parsed->show_geometry);
}

TEST_CASE("invalid viewer config state TOML is rejected") {
    CHECK_FALSE(viewerConfigStateFromToml("[view").has_value());
}

TEST_CASE("active build-root keys round-trip through TOML") {
    ViewerConfigState state;
    state.root_config_key = "detector/full.toml";
    state.root_geometry_key = "geo/odd.nhb.zst";

    auto parsed = viewerConfigStateFromToml(viewerConfigStateToToml(state));
    REQUIRE(parsed.has_value());
    CHECK(parsed->root_config_key == "detector/full.toml");
    CHECK(parsed->root_geometry_key == "geo/odd.nhb.zst");
}

TEST_CASE("unset build-root keys stay empty (fall back to archive manifest)") {
    ViewerConfigState state;
    auto parsed = viewerConfigStateFromToml(viewerConfigStateToToml(state));
    REQUIRE(parsed.has_value());
    CHECK(parsed->root_config_key.empty());
    CHECK(parsed->root_geometry_key.empty());
}

TEST_CASE("render quality state round-trips through TOML") {
    RenderQualitySettings quality;
    quality.render_scale = 1.5f;
    quality.dynamic_render_scale = true;
    quality.adaptive_render_scale = false;
    quality.render_scale_target_fps = 72.f;
    quality.render_scale_min = 0.4f;
    quality.render_scale_max = 3.0f;
    quality.render_scale_memory_budget_mb = 768.f;
    quality.cap_fps = true;
    quality.pause_when_static = false;
    quality.enable_hdr = false;
    quality.enable_tonemap = false;
    quality.enable_material_prefilter = false;
    quality.material_prefilter_scale = 1.7f;
    quality.material_prefilter_band = 4.2f;
    quality.material_prefilter_metallic = 0.65f;
    quality.lod_hull_enable = true;
    quality.lod_hull_force = true;
    quality.lod_hull_screen_px = 96.f;
    quality.lod_hull_band_px = 12.f;
    quality.progressive_aa_samples = 13;
    quality.enable_fxaa = false;
    quality.fxaa_subpix = 0.5f;
    quality.fxaa_edge_threshold = 0.2f;
    quality.fxaa_edge_threshold_min = 0.05f;
    quality.fxaa_quality = FxaaQualityPreset::Medium;
    quality.enable_ao = false;
    quality.ao_intensity = 0.6f;
    quality.ao_radius = 0.2f;
    quality.ao_thickness = 1.6f;
    quality.ao_quality = AoQualityPreset::High;
    quality.ao_resolution_scale = 0.5f;
    quality.enable_ao_denoise = false;
    quality.debug_view = DebugView::LinearDepth;
    quality.overdraw_range = 48.f;
    quality.exposure_stops = -1.0f;
    quality.tonemap_mode = TonemapMode::Reinhard;
    quality.contrast = 1.3f;
    quality.saturation = 0.8f;
    quality.sky_model = SkyModel::Nishita;
    quality.studio_rotation_deg = -135.f;
    quality.studio_tilt_deg = 30.f;
    quality.studio_intensity = 1.4f;
    quality.wedge_light = true;
    quality.wedge_light_intensity = 2.5f;
    quality.wedge_light_tilt_deg = -25.f;
    quality.cast_shadows = false;
    quality.background.mode = BackgroundMode::Solid;
    quality.background.color = {1.0f, 0.5f, 0.25f};

    auto parsed = renderQualityStateFromToml(renderQualityStateToToml(quality));
    REQUIRE(parsed.has_value());
    CHECK(parsed->render_scale == quality.render_scale);
    CHECK(parsed->dynamic_render_scale == quality.dynamic_render_scale);
    CHECK(parsed->adaptive_render_scale == quality.adaptive_render_scale);
    CHECK(parsed->render_scale_target_fps == quality.render_scale_target_fps);
    CHECK(parsed->render_scale_min == quality.render_scale_min);
    CHECK(parsed->render_scale_max == quality.render_scale_max);
    CHECK(parsed->render_scale_memory_budget_mb == quality.render_scale_memory_budget_mb);
    CHECK(parsed->cap_fps == quality.cap_fps);
    CHECK(parsed->pause_when_static == quality.pause_when_static);
    CHECK(parsed->enable_hdr == quality.enable_hdr);
    CHECK(parsed->enable_tonemap == quality.enable_tonemap);
    CHECK(parsed->enable_material_prefilter == quality.enable_material_prefilter);
    CHECK(parsed->material_prefilter_scale == quality.material_prefilter_scale);
    CHECK(parsed->material_prefilter_band == quality.material_prefilter_band);
    CHECK(parsed->material_prefilter_metallic == quality.material_prefilter_metallic);
    CHECK(parsed->lod_hull_enable == quality.lod_hull_enable);
    CHECK(parsed->lod_hull_force == quality.lod_hull_force);
    CHECK(parsed->lod_hull_screen_px == quality.lod_hull_screen_px);
    CHECK(parsed->lod_hull_band_px == quality.lod_hull_band_px);
    CHECK(parsed->progressive_aa_samples == quality.progressive_aa_samples);
    CHECK(parsed->enable_fxaa == quality.enable_fxaa);
    CHECK(parsed->fxaa_subpix == quality.fxaa_subpix);
    CHECK(parsed->fxaa_edge_threshold == quality.fxaa_edge_threshold);
    CHECK(parsed->fxaa_edge_threshold_min == quality.fxaa_edge_threshold_min);
    CHECK(parsed->fxaa_quality == quality.fxaa_quality);
    CHECK(parsed->enable_ao == quality.enable_ao);
    CHECK(parsed->ao_intensity == quality.ao_intensity);
    CHECK(parsed->ao_radius == quality.ao_radius);
    CHECK(parsed->ao_thickness == quality.ao_thickness);
    CHECK(parsed->ao_quality == quality.ao_quality);
    CHECK(parsed->ao_resolution_scale == quality.ao_resolution_scale);
    CHECK(parsed->enable_ao_denoise == quality.enable_ao_denoise);
    CHECK(parsed->debug_view == quality.debug_view);
    CHECK(parsed->overdraw_range == quality.overdraw_range);
    CHECK(parsed->exposure_stops == quality.exposure_stops);
    CHECK(parsed->tonemap_mode == quality.tonemap_mode);
    CHECK(parsed->contrast == quality.contrast);
    CHECK(parsed->saturation == quality.saturation);
    CHECK(parsed->sky_model == quality.sky_model);
    CHECK(parsed->studio_rotation_deg == quality.studio_rotation_deg);
    CHECK(parsed->studio_tilt_deg == quality.studio_tilt_deg);
    CHECK(parsed->studio_intensity == quality.studio_intensity);
    CHECK(parsed->wedge_light == quality.wedge_light);
    CHECK(parsed->wedge_light_intensity == quality.wedge_light_intensity);
    CHECK(parsed->wedge_light_tilt_deg == quality.wedge_light_tilt_deg);
    CHECK(parsed->cast_shadows == quality.cast_shadows);
    CHECK(parsed->background.mode == quality.background.mode);
    CHECK(parsed->background.color.at(0) == Catch::Approx(quality.background.color.at(0)));
    CHECK(parsed->background.color.at(1) == Catch::Approx(quality.background.color.at(1)));
    CHECK(parsed->background.color.at(2) == Catch::Approx(quality.background.color.at(2)));
}

TEST_CASE("Temporary backgrounds survive rendering without changing the saved profile") {
    RenderQualitySettings quality;
    quality.sky_model = SkyModel::Studio;
    quality.background = parseBackgroundSpec("#3a7bc8").value();
    quality.background_override = parseBackgroundSpec("white");
    CHECK(quality.visibleBackground() == parseBackgroundSpec("white").value());
    const auto restored = renderQualityStateFromToml(renderQualityStateToToml(quality));
    REQUIRE(restored);
    CHECK(restored->sky_model == SkyModel::Studio);
    CHECK_FALSE(restored->background_override);
    CHECK(restored->visibleBackground() == quality.background);
    quality.background_override = parseBackgroundSpec("sky");
    CHECK(quality.visibleBackground().mode == BackgroundMode::Sky);
    CHECK(quality.sky_model == SkyModel::Studio);
    quality.background_override.reset();
    CHECK(quality.visibleBackground() == restored->visibleBackground());
}

TEST_CASE("legacy enable_background TOML maps to BackgroundMode") {
    auto solid = renderQualityStateFromToml("[render]\nenable_background = false\n");
    REQUIRE(solid.has_value());
    CHECK(solid->background.mode == BackgroundMode::Solid);

    auto sky = renderQualityStateFromToml("[render]\nenable_background = true\n");
    REQUIRE(sky.has_value());
    CHECK(sky->background.mode == BackgroundMode::Sky);
}

TEST_CASE("parseBackgroundSpec and formatBackgroundSpec handle named and hex values") {
    const auto sky = parseBackgroundSpec("  SKY ");
    REQUIRE(sky.has_value());
    CHECK(sky->mode == BackgroundMode::Sky);
    CHECK(formatBackgroundSpec(sky->mode, sky->color) == "sky");

    const auto white = parseBackgroundSpec("white");
    REQUIRE(white.has_value());
    CHECK(white->mode == BackgroundMode::Solid);
    CHECK(white->color.at(0) == Catch::Approx(1.0f));
    CHECK(white->color.at(1) == Catch::Approx(1.0f));
    CHECK(white->color.at(2) == Catch::Approx(1.0f));
    CHECK(formatBackgroundSpec(white->mode, white->color) == "#ffffff");

    const auto black = parseBackgroundSpec("BLACK");
    REQUIRE(black.has_value());
    CHECK(black->mode == BackgroundMode::Solid);
    CHECK(formatBackgroundSpec(black->mode, black->color) == "#000000");

    const auto dark = parseBackgroundSpec("dark");
    REQUIRE(dark.has_value());
    CHECK(dark->mode == BackgroundMode::Solid);
    CHECK(formatBackgroundSpec(dark->mode, dark->color) == "#202830");

    const auto hex = parseBackgroundSpec("#3a7bc8");
    REQUIRE(hex.has_value());
    CHECK(hex->mode == BackgroundMode::Solid);
    CHECK(hex->color.at(0) == Catch::Approx(0x3a / 255.0f));
    CHECK(hex->color.at(1) == Catch::Approx(0x7b / 255.0f));
    CHECK(hex->color.at(2) == Catch::Approx(0xc8 / 255.0f));
    CHECK(formatBackgroundSpec(hex->mode, hex->color) == "#3a7bc8");

    const auto bareHex = parseBackgroundSpec("FF8800");
    REQUIRE(bareHex.has_value());
    CHECK(bareHex->mode == BackgroundMode::Solid);
    CHECK(formatBackgroundSpec(bareHex->mode, bareHex->color) == "#ff8800");

    CHECK_FALSE(parseBackgroundSpec("").has_value());
    CHECK_FALSE(parseBackgroundSpec("#fff").has_value());
    CHECK_FALSE(parseBackgroundSpec("#gggggg").has_value());
    CHECK_FALSE(parseBackgroundSpec("chartreuse").has_value());
}

TEST_CASE("Mobile lighting starts in Studio and lights the wedge only when open",
          "[viewer][lighting]") {
    const auto quality = mobileRenderQualityDefaults();
    Config cfg;
    const auto closed = sceneLighting(cfg, quality, false);
    CHECK(closed.studio_key);
    CHECK(closed.wedge.w == 0.f);

    cfg.angle_cut = true;
    CHECK(sceneLighting(cfg, quality, false).wedge.w > 0.f);
    cfg.angle_cut = false;
    cfg.boolean_cut = true;
    CHECK(sceneLighting(cfg, quality, true).wedge.w > 0.f);
}

TEST_CASE("Mobile profiles upgrade only the old default lighting pair", "[viewer][lighting]") {
    RenderQualitySettings previous;
    previous.sky_model = SkyModel::Nishita;
    previous.studio_rotation_deg = 25.f;
    previous.cast_shadows = false;
    const auto mobile = mobileRenderQualityDefaults(previous);
    CHECK(mobile.sky_model == SkyModel::Studio);
    CHECK(mobile.wedge_light);
    CHECK(mobile.studio_rotation_deg == 25.f);
    CHECK_FALSE(mobile.cast_shadows);

    previous.sky_model = SkyModel::Studio;
    CHECK_FALSE(mobileRenderQualityDefaults(previous).wedge_light);
    previous.sky_model = SkyModel::Nishita;
    previous.wedge_light = true;
    CHECK(mobileRenderQualityDefaults(previous).sky_model == SkyModel::Nishita);
}

TEST_CASE("Missing or invalid sky models use Studio and lighting sliders respect limits") {
    const auto legacy = renderQualityStateFromToml("[render]\nenable_background = false");
    REQUIRE(legacy);
    CHECK(legacy->sky_model == SkyModel::Studio);
    CHECK_FALSE(legacy->wedge_light);

    const auto bounded = renderQualityStateFromToml(R"(
[render]
sky_model = 3
studio_rotation_deg = 270
studio_tilt_deg = -95
studio_intensity = 9.5
wedge_light_intensity = -2
wedge_light_tilt_deg = 85
)");
    REQUIRE(bounded);
    CHECK(bounded->sky_model == SkyModel::Studio);
    CHECK(bounded->studio_rotation_deg == 180.f);
    CHECK(bounded->studio_tilt_deg == -90.f);
    CHECK(bounded->studio_intensity == 4.f);
    CHECK(bounded->wedge_light_intensity == 0.f);
    CHECK(bounded->wedge_light_tilt_deg == 60.f);

    const auto invalid = renderQualityStateFromToml(
        "[render]\nstudio_intensity = nan\nwedge_light_tilt_deg = inf\ncast_shadows = 'off'");
    REQUIRE(invalid);
    CHECK(invalid->studio_intensity == 1.f);
    CHECK(invalid->wedge_light_tilt_deg == 12.f);
    CHECK(invalid->cast_shadows);
}

TEST_CASE("calorimeter filter strength defaults to off and stays within the slider range") {
    const auto check = [](std::string_view toml, float expected) {
        CAPTURE(toml);
        const auto quality = renderQualityStateFromToml(toml);
        REQUIRE(quality.has_value());
        CHECK(quality->material_prefilter_metallic == expected);
    };
    check("[render]\nenable_material_prefilter = true", 0.0f);
    check("[render]\nmaterial_prefilter_metallic = nan", 0.0f);
    check("[render]\nmaterial_prefilter_metallic = -0.25", 0.0f);
    check("[render]\nmaterial_prefilter_metallic = 1.25", 1.0f);
}

TEST_CASE("progressive AA defaults to eight samples and stays within the slider range") {
    const auto check = [](std::string_view toml, int expected) {
        CAPTURE(toml);
        const auto quality = renderQualityStateFromToml(toml);
        REQUIRE(quality.has_value());
        CHECK(quality->progressive_aa_samples == expected);
    };
    check("[render]\nenable_fxaa = false", 8);
    check("[render]\nprogressive_aa_samples = 2.5", 8);
    check("[render]\nprogressive_aa_samples = -1", 1);
    check("[render]\nprogressive_aa_samples = 1", 1);
    check("[render]\nprogressive_aa_samples = 4294967296",
          RenderQualitySettings::kMaxProgressiveSamples);
}

TEST_CASE("invalid render quality state TOML is rejected") {
    CHECK_FALSE(renderQualityStateFromToml("[render").has_value());
}

TEST_CASE("startup overrides apply after persisted viewer config fields") {
    ViewerConfigState persisted;
    persisted.cull = CullOverride::ForceNoCull;
    persisted.auto_orbit = true;
    persisted.angle_cut = true;
    persisted.enable_pbr = false;

    Config cfg;
    cfg.cull = CullOverride::ForceCull;
    cfg.auto_orbit = false;
    cfg.angle_cut = false;
    cfg.enable_pbr = true;

    applyViewerConfigState(persisted, cfg, nullptr);
    ConfigStartupOverrides overrides;
    overrides.cull = CullOverride::ForceCull;
    overrides.enable_pbr = true;
    applyViewerStartupOverrides(overrides, cfg, nullptr);

    CHECK(cfg.cull == CullOverride::ForceCull);
    CHECK(cfg.auto_orbit == true);
    CHECK(cfg.angle_cut == true);
    CHECK(cfg.enable_pbr == true);
}

TEST_CASE("A requested wedge defaults to a capped cut and preserves explicit methods") {
    Config cfg;
    ConfigStartupOverrides launch;
    applyViewerStartupOverrides(launch, cfg, nullptr);
    CHECK_FALSE(cfg.angle_cut);
    CHECK_FALSE(cfg.boolean_cut);

    launch.angle_cut = true;
    SECTION("The launch request supersedes a saved open cut") {
        cfg.angle_cut = true;
        cfg.shader_angle_cut = false;
        applyViewerStartupOverrides(launch, cfg, nullptr);
        CHECK(cfg.boolean_cut);
        launch.angle_cut = false;
        applyViewerStartupOverrides(launch, cfg, nullptr);
        CHECK_FALSE(cfg.angle_cut);
        CHECK_FALSE(cfg.boolean_cut);
    }
    SECTION("Explicit shader and instance cuts remain open") {
        for (const bool shader : {true, false}) {
            cfg.boolean_cut = true;
            launch.shader_angle_cut = shader;
            applyViewerStartupOverrides(launch, cfg, nullptr);
            CHECK(cfg.angle_cut);
            CHECK_FALSE(cfg.boolean_cut);
            CHECK(cfg.shader_angle_cut == shader);
        }
    }
    SECTION("Explicit booleanCut wins over the default and the shader flag") {
        launch.boolean_cut = false;
        applyViewerStartupOverrides(launch, cfg, nullptr);
        CHECK(cfg.angle_cut);
        CHECK_FALSE(cfg.boolean_cut);
        CHECK(cfg.shader_angle_cut);
        launch.boolean_cut = true;
        launch.shader_angle_cut = true;
        applyViewerStartupOverrides(launch, cfg, nullptr);
        CHECK(cfg.boolean_cut);
    }
    SECTION("A saved open cut survives launching without a method request") {
        cfg.angle_cut = true;
        const auto saved = viewerConfigStateFromToml(
            viewerConfigStateToToml(viewerConfigStateFrom(cfg, Camera{})));
        REQUIRE(saved);
        Config restored;
        applyViewerConfigState(*saved, restored, nullptr);
        applyViewerStartupOverrides({}, restored, nullptr);
        CHECK(restored.angle_cut);
        CHECK_FALSE(restored.boolean_cut);
    }
}

TEST_CASE("parseManifestViewSteer reads the archive [view] layer") {
    auto ov = parseManifestViewSteer(
        "[project]\nconfig = \"scene.toml\"\ngeometry = \"scene.nhb.zst\"\n\n"
        "[view]\nangle_cut = true\nangle_cut_start_deg = 15.0\nangle_cut_end_deg = 75.0\n"
        "enable_pbr = false\nbackground = \"white\"\n\n"
        "[view.camera]\ntarget = [1.0, 2.0, 3.0]\ndistance = 20.0\nyaw_deg = 30.0\n"
        "pitch_deg = 10.0\nprojection = \"perspective\"\n");
    REQUIRE(ov.has_value());
    REQUIRE(ov->angle_cut.has_value());
    CHECK(*ov->angle_cut == true);
    Config cfg;
    applyViewerStartupOverrides(*ov, cfg, nullptr);
    CHECK(cfg.boolean_cut);
    REQUIRE(ov->angle_cut_start_deg.has_value());
    CHECK(*ov->angle_cut_start_deg == Catch::Approx(15.0));
    REQUIRE(ov->enable_pbr.has_value());
    CHECK(*ov->enable_pbr == false);
    REQUIRE(ov->background.has_value());
    CHECK(ov->background->mode == BackgroundMode::Solid);
    CHECK(ov->background->color.at(0) == Catch::Approx(1.0f));
    CHECK(ov->background->color.at(1) == Catch::Approx(1.0f));
    CHECK(ov->background->color.at(2) == Catch::Approx(1.0f));
    REQUIRE(ov->camera.has_value());
    CHECK(ov->camera->distance == Catch::Approx(20.0));
    // Keys not present are left unset (so the URL/sidecar layers win).
    CHECK_FALSE(ov->auto_orbit.has_value());
    CHECK_FALSE(ov->cull.has_value());
}

TEST_CASE("parseManifestViewSteer returns nullopt without a [view] table") {
    CHECK_FALSE(
        parseManifestViewSteer("[project]\nconfig = \"a\"\ngeometry = \"b\"\n").has_value());
    CHECK_FALSE(parseManifestViewSteer("not valid toml [[[").has_value());
}
