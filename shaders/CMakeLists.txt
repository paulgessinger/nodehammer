# Shader build for the sokol viewer.
#
# nh_compile_shader (defined in cmake/Sokol.cmake) drives sokol-shdc on
# scene.glsl, producing a single C header that contains every requested
# backend's shader blob wrapped in #if defined(SOKOL_*) guards. Each viewer
# executable's backend define then selects exactly one variant at compile
# time — same .glsl input, no runtime cost, no per-target re-invocation.
#
# Slang choice:
#   Emscripten → glsl300es (WebGL2) + wgsl (WebGPU). The runtime-detect
#                shell loads whichever bundle the browser supports.
#   Apple      → metal_macos (primary) + glsl430 (fallback if Metal absent).
#   Linux      → glsl430.
#   Windows    → hlsl5 (primary) + glsl430.

if(EMSCRIPTEN)
    set(NH_SCENE_SLANGS "glsl300es;wgsl")
elseif(APPLE)
    set(NH_SCENE_SLANGS "metal_macos;glsl430")
elseif(WIN32)
    set(NH_SCENE_SLANGS "hlsl5;glsl430")
else()
    set(NH_SCENE_SLANGS "glsl430")
endif()

# Shared GLSL snippets pulled in by depth-aware shaders via sokol-shdc's
# `@include`. Listed here so edits to any helper retrigger every consumer.
set(NH_SHADER_DEPTH_HELPERS depth_helpers.glsl.h)

nh_compile_shader(scene.glsl
    OUT_HEADER       NH_SHADER_SCENE_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
    INCLUDES         wedge.glsl.h
)

# The two-pass tube path needs compute, indirect draws and sampled reversed Z.
if(APPLE OR EMSCRIPTEN)
    if(EMSCRIPTEN)
        set(_tube_slang wgsl)
    else()
        set(_tube_slang metal_macos)
    endif()
    nh_compile_shader(tube_occlusion.glsl
        OUT_HEADER NH_SHADER_TUBE_HEADER
        SLANGS ${_tube_slang}
        DEPENDS_TARGET nodehammer_shaders
    )
endif()

nh_compile_shader(shadow.glsl
    OUT_HEADER       NH_SHADER_SHADOW_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
    INCLUDES         wedge.glsl.h
)

nh_compile_shader(event.glsl
    OUT_HEADER       NH_SHADER_EVENT_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
)

nh_compile_shader(outline.glsl
    OUT_HEADER       NH_SHADER_OUTLINE_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
)

nh_compile_shader(ibl_bake.glsl
    OUT_HEADER       NH_SHADER_IBL_BAKE_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
)

nh_compile_shader(composite.glsl
    OUT_HEADER       NH_SHADER_COMPOSITE_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
    INCLUDES         ${NH_SHADER_DEPTH_HELPERS}
)

nh_compile_shader(ao.glsl
    OUT_HEADER       NH_SHADER_AO_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
    INCLUDES         ${NH_SHADER_DEPTH_HELPERS}
)

nh_compile_shader(ao_denoise.glsl
    OUT_HEADER       NH_SHADER_AO_DENOISE_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
    INCLUDES         ${NH_SHADER_DEPTH_HELPERS}
)

nh_compile_shader(blit.glsl
    OUT_HEADER       NH_SHADER_BLIT_HEADER
    SLANGS           ${NH_SCENE_SLANGS}
    DEPENDS_TARGET   nodehammer_shaders
)

# Expose the generated header's directory for consumers (the viewer lib).
set(NH_SHADER_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders"
    CACHE INTERNAL "Directory containing sokol-shdc-generated headers")
