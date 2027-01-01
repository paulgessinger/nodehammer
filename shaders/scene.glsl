// Scene shader for the sokol viewer. Annotated GLSL — sokol-shdc parses the
// @vs / @fs / @program blocks below and emits a generated C header with
// shader source / bytecode for every requested target language plus
// reflection structs (sg_shader_desc, attribute slots, uniform-block sizes).
//
// One uniform block per stage — sokol_gfx wants vs and fs uniforms in
// separate blocks. The vs block carries the camera matrix; the fs block
// carries the per-draw material colour, global light direction, and optional
// azimuthal cut parameters.
//
// Per-instance world matrix lives in vertex attributes inst0..inst3 with
// step rate "instance". scene_renderer.cpp populates a second vertex buffer
// of mat4s and binds it to slot 1.

@module scene

@vs scene_vs
layout(binding=0) uniform vs_params {
    mat4 view_proj;
    // x = log_depth_enable (0.0 or 1.0), y = far_plane (only read when
    // log depth is on), zw = studio and wedge shadow maps present.
    vec4 depth_params;
    mat4 world_to_studio;
    mat4 world_to_wedge;
};

in vec3 a_position;
in vec3 a_normal;
in vec4 inst0;
in vec4 inst1;
in vec4 inst2;
in vec4 inst3;
// Per-instance flags uploaded alongside the world matrix. x = LOD cross-fade
// (0 = full detail, 1 = full hull proxy), y = wire disappearance fade,
// z = selection strength for this placement, w reserved.
in vec4 inst_lod;

out vec3 v_normal_world;
out vec3 v_world_pos;
out vec3 v_studio_shadow;
out vec3 v_wedge_shadow;
out float v_lod_fade;
out float v_wire_fade;
out float v_selected;

void main() {
    v_lod_fade = inst_lod.x;
    v_wire_fade = inst_lod.y;
    v_selected = inst_lod.z;
    vec4 world_pos =
          a_position.x * inst0
        + a_position.y * inst1
        + a_position.z * inst2
        +                inst3;
    v_world_pos = world_pos.xyz;
    v_studio_shadow = depth_params.z > 0.5 ? (world_to_studio * world_pos).xyz : vec3(0.0);
    v_wedge_shadow = depth_params.w > 0.5 ? (world_to_wedge * world_pos).xyz : vec3(0.0);
    gl_Position = view_proj * world_pos;

    // Logarithmic depth (used on GLES3 — see useLogDepth in C++). Replaces
    // the standard perspective-divide depth with a log distribution that
    // gives near-uniform precision across the entire near→far range,
    // regardless of clip-space depth convention. We compute z in NDC
    // (`[-1, 1]` for GL/GLES, `[0, 1]` for D3D/Metal/WGPU/Vulkan would
    // need a different remap, but log depth is GLES3-only today). The
    // multiply by w is undone by the perspective divide so depth ends up
    // log-distributed in `[-1, 1]`.
    if (depth_params.x > 0.5) {
        float w = gl_Position.w;
        float fc = 2.0 / log2(depth_params.y + 1.0);
        gl_Position.z = (log2(max(1e-6, 1.0 + w)) * fc - 1.0) * w;
    }

    v_normal_world =
          a_normal.x * inst0.xyz
        + a_normal.y * inst1.xyz
        + a_normal.z * inst2.xyz;
}
@end

// A shader containing even conditional discard can force late depth writes.
// Keep the same lighting and selection code for both coverage paths.
@block scene_fragment
layout(binding=1) uniform fs_params {
    vec4 base_color;   // rgb = albedo, a = opacity
    vec4 light_dir;    // xyz = direction TO light, world space; w = intensity (PBR only)
    // x = angle-cut enabled, y = large cut flag,
    // z = LOD cross-fade dither role (0 = off, 1 = detail half, 2 = hull half)
    //     -- see the screen-door discard in main(),
    // w = material-stack prefilter band width, in feature-size widths (see
    //     stack_prefilter below) -- RenderQualitySettings::material_prefilter_band.
    vec4 cut_params;
    vec4 cut_start;    // xy = unit vector at start phi
    vec4 cut_end;      // xy = unit vector at end phi
    vec4 material_mr;  // x = metallic, y = roughness, z = stack metallic filter strength
    // x = pbr_enable, y = prefilter_max_lod,
    // z = overdraw_increment (0 = off; >0 = emit this constant per fragment
    //     for the overdraw debug view, which runs this shader under an
    //     additive-blend / no-depth pipeline),
    // w = material_stack_prefilter enable (0/1) -- runtime toggle for the
    //     sampling-stack AA blend (see stack_prefilter below).
    vec4 mode_flags;
    vec4 camera_pos;   // xyz = world-space camera position
    vec4 emissive;     // xyz = emissive factor (linear, can be > 1.0), w = unused
    vec4 alpha_params; // x = alpha_mode (0 = OPAQUE, 1 = MASK), y = alpha_cutoff, z/w = unused
    // AO is applied current-frame in the composite pass (see composite.glsl),
    // not inside the scene shader — a forward renderer can't sample this
    // frame's AO before it shades, and the frame-late variant this shader used
    // to run dragged occlusion behind the geometry during camera motion.
    // Material-stack prefilter (viewer AA for sampling stacks). Populated per
    // merged-stack mesh from MeshAsset::stackAverage.
    //   xyz = area-weighted average base color (linear)
    //   w   = characteristic band width (world units); 0 = mesh not tagged,
    //         prefilter skipped. Enable gate is mode_flags.w.
    vec4 stack_prefilter;
    // Columns of the world-to-environment rotation. studio_x.w is the gain.
    vec4 studio_x;
    vec4 studio_y;
    vec4 studio_z;
    vec4 wedge_light; // xyz toward the opening, w intensity (zero disables)
    // x map width, y texture Y sign, zw depth per texel for the studio
    // and wedge projections respectively. Zero disables that light's shadows.
    vec4 shadow_params;
};

layout(binding=0) uniform textureCube tex_irradiance;
layout(binding=1) uniform textureCube tex_prefilter;
layout(binding=2) uniform texture2D   tex_brdf_lut;
@image_sample_type tex_studio_shadow unfilterable_float
layout(binding=3) uniform texture2D tex_studio_shadow;
@image_sample_type tex_wedge_shadow unfilterable_float
layout(binding=4) uniform texture2D tex_wedge_shadow;
@sampler_type smp_shadow nonfiltering
layout(binding=2) uniform sampler smp_shadow;
layout(binding=0) uniform sampler     smp_cube;
layout(binding=1) uniform sampler     smp_lut;

in vec3 v_normal_world;
in vec3 v_world_pos;
in vec3 v_studio_shadow;
in vec3 v_wedge_shadow;
in float v_lod_fade;
in float v_wire_fade;
in float v_selected;
out vec4 frag_color;

const float PI = 3.14159265358979323846;

// Blue-noise-style dither threshold in [0,1) from screen pixel coords, via
// interleaved gradient noise (IGN, Jimenez). Its energy sits in high spatial
// frequencies with no repeating structure, so the LOD cross-fade stipple reads
// as fine even grain that AA erases readily -- unlike a 4x4 ordered (Bayer)
// matrix, whose regular checkerboard survives into the visible frame at the
// lower effective resolution web backends settle to. Still a stable, purely
// spatial pattern for a given pixel (no temporal component), so it holds steady
// under the viewer's pause_when_static settle.
float ignDither(vec2 frag) {
    return fract(52.9829189 * fract(dot(frag, vec2(0.06711056, 0.00583715))));
}

float D_GGX(float NdotH, float a2) {
    float d = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float G_SmithSchlickGGX(float NdotV, float NdotL, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    float gv = NdotV / (NdotV * (1.0 - k) + k);
    float gl = NdotL / (NdotL * (1.0 - k) + k);
    return gv * gl;
}

vec3 F_Schlick(float VdotH, vec3 F0) {
    float f = pow(1.0 - VdotH, 5.0);
    return F0 + (1.0 - F0) * f;
}

@include wedge.glsl.h

// Weighted 3x3 percentage-closer filter in light space. Shift each comparison
// onto the receiver plane so thin layers need only a small depth bias.
float lightVisibility(texture2D shadow_map, vec3 projected, float depth_per_texel,
                      vec3 n, vec3 l, float nl) {
    if (depth_per_texel <= 0.0 || nl <= 0.0) {
        return 1.0;
    }
    float width = shadow_params.x;
    vec2 flip = vec2(1.0, shadow_params.y);
    vec2 pixel = (projected.xy * flip * 0.5 + 0.5) * width;
    vec2 center = floor(pixel) + 0.5;
    vec3 right = normalize(vec3(-l.y, l.x, 0.0));
    vec3 up = cross(l, right);
    vec2 slope = -vec2(dot(n, right), dot(n, up)) * flip / max(nl, 0.08);
    float sum = 0.0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec2 tap = center + vec2(float(i), float(j));
            vec2 delta = tap - pixel;
            vec2 weight = min(vec2(1.0), 1.5 - abs(delta));
            float z = textureLod(sampler2D(shadow_map, smp_shadow), tap / width, 0.0).r;
            float receiver = projected.z + (dot(delta, slope) + 0.18) * depth_per_texel;
            sum += weight.x * weight.y * step(z, receiver);
        }
    }
    return 0.25 * sum;
}

// A broad fill through the opening. Broaden the specular response of polished
// layers to keep a moving light from producing tiny, very bright highlights.
vec3 wedgeFill(vec3 n, vec3 v, vec3 albedo, vec3 f0, float metal, float rough) {
    vec3 l = wedge_light.xyz;
    float nl = dot(n, l);
    if (wedge_light.w <= 0.0 || nl <= 0.0) {
        return vec3(0.0);
    }
    vec3 h = normalize(l + v);
    float nv = max(dot(n, v), 1e-4);
    float r = max(rough, 0.55);
    vec3 f = F_Schlick(clamp(dot(v, h), 0.0, 1.0), f0);
    float d = D_GGX(max(dot(n, h), 0.0), r*r*r*r);
    float g = G_SmithSchlickGGX(nv, nl, r);
    vec3 spec = d * g * f / max(4.0 * nv * nl, 1e-4);
    vec3 diff = (1.0 - f) * albedo * (1.0 - metal) / PI;
    float visibility = lightVisibility(tex_wedge_shadow, v_wedge_shadow, shadow_params.w, n, l, nl);
    return (diff + spec) * (nl * wedge_light.w * visibility);
}

void main() {
#ifndef SCENE_OPAQUE
    if (cut_params.x > 0.5 && insideWedge(v_world_pos.xy, cut_start.xy, cut_end.xy,
                                          cut_params.y > 0.5)) {
        discard;
    }

    if (alpha_params.x > 0.5 && base_color.a < alpha_params.y) {
        discard;
    }

    if (v_wire_fade > 0.0 && v_wire_fade > ignDither(gl_FragCoord.xy)) {
        discard;
    }

    // LOD cross-fade (screen-door dither). A stack in the transition band draws
    // both its detailed slabs and its hull proxy; each keeps a complementary
    // half of the pixels against a shared ordered-dither threshold, so exactly
    // one representation survives per pixel and the stack dissolves smoothly
    // detail<->hull with no pop. v_lod_fade: 0 = full detail, 1 = full hull.
    // cut_params.z selects the half (1 = detail, 2 = hull); 0 disables (Normal
    // groups and instances outside the band, which the CPU already emits to a
    // single group). Kept before the derivative-based prefilter below, matching
    // the existing cut/alpha discards.
    if (cut_params.z > 0.5) {
        float lod_thr = ignDither(gl_FragCoord.xy);
        if (cut_params.z < 1.5) {
            // Detail half: drop detail pixels as the hull fades in.
            if (v_lod_fade > lod_thr) {
                discard;
            }
        } else {
            // Hull half: the complement of the detail test.
            if (v_lod_fade <= lod_thr) {
                discard;
            }
        }
    }

    // Overdraw debug: the pipeline binds additive blending with the depth
    // test off, so every covered fragment adds `increment` to the color
    // target and the composite recovers a per-pixel draw count. Emit and
    // bail before any lighting. Placed after the cut / alpha-mask discards
    // so cut-away and masked fragments don't inflate the count.
    if (mode_flags.z > 0.0) {
        frag_color = vec4(mode_flags.z, 0.0, 0.0, mode_flags.z);
        return;
    }
#endif

    vec3 n = normalize(v_normal_world);

    // Material-stack prefilter: band-limit the cycling slab colors by blending
    // the albedo toward the stack's area-weighted average (stack_prefilter.xyz)
    // once the pixel footprint on the surface grows past the band width
    // (stack_prefilter.w) -- i.e. when the bands can no longer be resolved and
    // point sampling would alias into moire. The footprint is the world-space
    // size of the pixel projected onto the surface (from position derivatives),
    // so it grows with distance and at grazing angles -- exactly where the
    // moire is worst. Gated by the runtime toggle (mode_flags.w); untagged
    // meshes carry w = 0 and are skipped. Uniform control flow (both guards are
    // per-draw uniforms), so the derivatives are well-defined.
    vec3 albedo = base_color.rgb;
    float prefilter_t = 0.0;
    if (mode_flags.w > 0.5 && stack_prefilter.w > 0.0) {
        vec3 dpdx = dFdx(v_world_pos);
        vec3 dpdy = dFdy(v_world_pos);
        float footprint = sqrt(length(cross(dpdx, dpdy)));
        // >1 guard: smoothstep(lo, hi, x) is undefined for hi <= lo.
        float band_ratio = max(1.001, cut_params.w);
        prefilter_t = smoothstep(stack_prefilter.w, band_ratio * stack_prefilter.w, footprint);
        albedo = mix(albedo, stack_prefilter.xyz, prefilter_t);
    }

    // Tint only this placement, even when other instances share its material.
    // A small emissive component keeps the selection legible in shadow.
    vec3 emission = emissive.xyz;
    if (v_selected > 0.0) {
        albedo = mix(albedo, vec3(1.0, 0.52, 0.04), 0.55 * v_selected);
        emission += vec3(0.32, 0.09, 0.005) * v_selected;
    }

    if (mode_flags.x < 0.5) {
        // Lambert (legacy fast path).
        // Two-sided shading: detector inner/outer faces light regardless of winding.
        float ndl = max(abs(dot(n, -light_dir.xyz)), 0.0);
        vec3 rgb = albedo * (0.20 + 0.80 * ndl) + emission;
        frag_color = vec4(rgb, base_color.a);
        return;
    }

    // ---- PBR (glTF 2.0 metallic-roughness) ----
    vec3 V = normalize(camera_pos.xyz - v_world_pos);

    // Two-sided shading needs *some* notion of "the side facing the
    // viewer," but we deliberately keep two normals around:
    //   * `n_geom` — the unflipped geometric normal. Used for the diffuse
    //     IBL lookup below, where we sample the irradiance cubemap at both
    //     `+lookup_dir` and `-lookup_dir` and blend by the facing weight.
    //     The smooth blend means there's no abrupt color change at the
    //     dot(n, V) = 0 silhouette — fixes the long-standing "AO color
    //     snaps across a curved surface at the silhouette" artifact.
    //   * `n_shade` — flipped to always face the viewer. Used for the
    //     analytical Lo term (so inner detector faces still light) and
    //     for the specular reflection vector (so specular shows on the
    //     visible side). The hard flip in `n_shade` is still discontinuous
    //     at the silhouette, but Lo and specular both vanish there
    //     (NdotL → 0, specular falls off), so the visible artifact in
    //     those terms is much smaller than in diffuse IBL.
    vec3 n_geom = n;
    float face_dot = dot(n_geom, V);
    vec3 n_shade = face_dot < 0.0 ? -n_geom : n_geom;

    vec3 L = normalize(-light_dir.xyz);
    vec3 H = normalize(V + L);

    float NdotV = max(dot(n_shade, V), 1e-4);
    float NdotL = max(dot(n_shade, L), 0.0);
    float NdotH = max(dot(n_shade, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);

    float metallic  = clamp(material_mr.x, 0.0, 1.0);
    float roughness = clamp(material_mr.y, 0.04, 1.0);

    // ---- Specular anti-aliasing: raise roughness where sub-pixel detail
    // makes the specular lobe alias, from two complementary signals ----
    // (1) Stack prefilter: as the cycling bands blur toward their average
    //     (prefilter_t -> 1), roughen toward matte so the highlight broadens
    //     and stops glinting. The footprint-average of a micro-structured
    //     glossy stack is duller, not just color-averaged.
    // Alternating metal and dielectric slabs still shimmer at equal roughness.
    // At full strength, unresolved stacks match their nonmetallic hull proxy.
    metallic *= 1.0 - material_mr.z * prefilter_t;
    roughness = mix(roughness, 1.0, prefilter_t);
    // (2) Geometric specular AA (Kaplanyan/Karis): where the surface normal
    //     varies fast across the pixel (fine facets, edges), widen roughness
    //     to band-limit the BRDF. Distance-independent, so it also kills
    //     close-range highlight moire the distance-based prefilter leaves.
    vec3 dNdx = dFdx(v_normal_world);
    vec3 dNdy = dFdy(v_normal_world);
    float normalVar = dot(dNdx, dNdx) + dot(dNdy, dNdy);
    float kernelRoughness = min(2.0 * normalVar, 0.18);
    roughness = clamp(sqrt(roughness * roughness + kernelRoughness), 0.04, 1.0);

    float a = roughness * roughness;
    float a2 = a * a;

    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    vec3 F  = F_Schlick(VdotH, F0);
    float D = D_GGX(NdotH, a2);
    float G = G_SmithSchlickGGX(NdotV, NdotL, roughness);

    vec3 specular = (D * G) * F / max(4.0 * NdotV * NdotL, 1e-4);
    vec3 kd = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 diffuse = kd * albedo / PI;

    // Each map attenuates only its own direct light. The other light and
    // the environment still illuminate surfaces hidden from this one.
    float visibility = lightVisibility(tex_studio_shadow, v_studio_shadow, shadow_params.z,
                                       n_shade, L, NdotL);
    vec3 Lo = (diffuse + specular) * NdotL * light_dir.w * visibility;
    if (wedge_light.w > 0.0) {
        Lo += wedgeFill(n_shade, V, albedo, F0, metallic, roughness);
    }

    // Image-based lighting (split-sum approximation) — always on in PBR mode.
    // Ambient occlusion is applied later, in the composite pass, as a
    // current-frame scalar multiply on the lit color; the scene shader no
    // longer samples AO (nor the GTAO bent normal), so the irradiance lookup
    // direction is just the geometric normal. `n_geom` is unflipped (may point
    // away from V on backfacing pixels of two-sided geometry); the smooth
    // two-sided IBL blend below absorbs whatever sign it has.
    mat3 lookup = mat3(studio_x.xyz, studio_y.xyz, studio_z.xyz);
    vec3 ibl_lookup_dir = lookup * n_geom;

    vec3 R = lookup * reflect(-V, n_shade);
    float max_lod = mode_flags.y;
    // Smooth two-sided IBL diffuse: sample the irradiance cubemap on both
    // sides of the lookup direction and weight by the facing dot via
    // smoothstep. Pixels well inside the visible hemisphere (face_dot >
    // 0.2) collapse to ~100% irr_pos; pixels at the silhouette get a
    // 50/50 blend; backfacing pixels (face_dot < -0.2) collapse to ~100%
    // irr_neg. Cost: one extra cubemap tap per pixel, which is essentially
    // free on the tiny irradiance cubemaps (32² per face typical). Fixes
    // the "AO color of a surface abruptly changes" artifact that the prior
    // hard `if (dot(n, V) < 0) n = -n` flip produced at silhouettes.
    vec3 irr_pos =
        textureLod(samplerCube(tex_irradiance, smp_cube), ibl_lookup_dir, 0.0).rgb;
    vec3 irr_neg =
        textureLod(samplerCube(tex_irradiance, smp_cube), -ibl_lookup_dir, 0.0).rgb;
    float facing = smoothstep(-0.2, 0.2, face_dot);
    vec3 irradiance = mix(irr_neg, irr_pos, facing);

    vec3 prefiltered =
        textureLod(samplerCube(tex_prefilter, smp_cube), R, roughness * max_lod).rgb;
    vec2 brdf = textureLod(sampler2D(tex_brdf_lut, smp_lut), vec2(NdotV, roughness), 0.0).rg;

    vec3 ambient = irradiance * kd * albedo +
                   prefiltered * (F0 * brdf.x + vec3(brdf.y));

    frag_color = vec4(ambient * studio_x.w + Lo + emission, base_color.a);
}
@end

@fs scene_fs
@include_block scene_fragment
@end

@fs opaque_fs
#define SCENE_OPAQUE
@include_block scene_fragment
@end

@program scene scene_vs scene_fs
@program opaque scene_vs opaque_fs
