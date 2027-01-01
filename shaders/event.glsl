@module event

@vs event_vs
layout(binding=0) uniform vs_params {
    mat4 view_proj;
    vec4 depth_params; // x = logarithmic depth enabled, y = far plane
    vec4 color_cut;    // rgb = layer color, w = minimum |energy| or -1 for no energy
    vec4 selection;    // xyz = source row in three exact chunks, w = opacity
    vec4 style;        // scale, diameter floor per clip w, sphere, track color mode
};

in vec3 a_position;
in vec3 a_normal;
// The bottom row carries the source row and either energy or track color data.
in vec4 inst0;
in vec4 inst1;
in vec4 inst2;
in vec4 inst3;

out vec3 v_normal;
out vec3 v_world;
out vec4 v_color;

void main() {
    float energy = inst3.w;
    if (abs(energy) < color_cut.w) {
        // All vertices of this instance collapse outside the clip volume.
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_normal = vec3(0.0);
        v_world = vec3(0.0);
        v_color = vec4(0.0);
        return;
    }

    float scale = style.x;
    if (style.y > 0.0) {
        // A long tube can span many depths. Size each end independently.
        vec3 axis = inst3.xyz;
        if (style.z < 0.5) {
            axis += a_position.z * inst2.xyz;
        }
        float w = (view_proj * vec4(axis, 1.0)).w;
        scale = max(scale, style.y * w / max(length(inst0.xyz), 1e-18));
    }
    // Scale a sphere uniformly. For a tube, keep its two endpoints fixed.
    vec3 world = scale * (a_position.x * inst0.xyz + a_position.y * inst1.xyz)
               + (style.z > 0.5 ? scale : 1.0) * a_position.z * inst2.xyz + inst3.xyz;
    v_world = world;
    gl_Position = view_proj * vec4(world, 1.0);
    // Match scene.glsl on GLES3, including when the camera is orthographic.
    if (depth_params.x > 0.5) {
        float w = gl_Position.w;
        float fc = 2.0 / log2(depth_params.y + 1.0);
        gl_Position.z = (log2(max(1e-6, 1.0 + w)) * fc - 1.0) * w;
    }

    // Cofactors account for non-uniform scale (long tracks and towers).
    v_normal = a_normal.x * cross(inst1.xyz, inst2.xyz)
             + a_normal.y * cross(inst2.xyz, inst0.xyz)
             + a_normal.z * cross(inst0.xyz, inst1.xyz);
    v_color = vec4(color_cut.rgb, selection.w);
    if (color_cut.w >= 0.0 && energy < 0.0) {
        v_color.rgb = vec3(0.045, 0.30, 1.0);
    }
    if (style.w > 0.5) {
        // Tracks use disjoint intervals about -5, 0, +5 for the charge
        // sign. The residual is log10(|p| in GeV/c), or -2 when absent.
        float charge = round(inst3.w / 5.0);
        float p = inst3.w - 5.0 * charge;
        if (style.w < 1.5 && charge != 0.0) {
            v_color.rgb = charge > 0.0 ? vec3(1.0, 0.27, 0.15) : vec3(0.15, 0.52, 1.0);
        } else if (style.w > 1.5 && p >= -1.0) {
            vec3 teal = vec3(0.02, 0.96, 0.8);
            vec3 gold = vec3(1.0, 0.72, 0.08);
            v_color.rgb = p < 0.0 ? mix(vec3(0.16, 0.3, 1.0), teal, p + 1.0)
                        : p < 1.0 ? mix(teal, gold, p)
                                  : mix(gold, vec3(1.0, 0.15, 0.53), p - 1.0);
        }
    }
    if (all(equal(vec3(inst0.w, inst1.w, inst2.w), selection.xyz))) {
        // White stays distinct from both yellow tracks and signed deposits.
        v_color.rgb = vec3(2.0);
    }
}
@end

@fs event_fs
layout(binding=1) uniform fs_params {
    vec4 cut_start; // xy = start direction, z = enabled, w = span > pi
    vec4 cut_end;   // xy = end direction
    vec4 pulse;     // x = inverse event radius (0 disables), y = elapsed fraction, z = hide unlit
};

in vec3 v_normal;
in vec3 v_world;
in vec4 v_color;
out vec4 frag_color;

void main() {
    if (cut_start.z > 0.5) {
        float side_start = cut_start.x * v_world.y - cut_start.y * v_world.x;
        float side_end = cut_end.x * v_world.y - cut_end.y * v_world.x;
        bool in_cut = cut_start.w > 0.5
            ? (side_start >= 0.0 || side_end <= 0.0)
            : (side_start >= 0.0 && side_end <= 0.0);
        if (in_cut) {
            discard;
        }
    }

    // Keep event colors legible on either side of a cut, independent of IBL.
    vec3 light = normalize(vec3(0.27, 0.51, 0.82));
    float diffuse = abs(dot(normalize(v_normal), light));
    vec3 rgb = v_color.rgb * (0.54 + 0.62 * diffuse);
    if (pulse.x > 0.0) {
        // Sweep across curved tracks, deposits and hits without rebuilding buffers.
        float t = clamp((pulse.y - 0.22) / 0.78, 0.0, 1.0);
        float front = 1.16 * t * (1.7 - 0.7 * t);
        float behind = front - length(v_world) * pulse.x;
        // Discard in both passes so unrevealed fragments cannot occlude
        // anything, even when X-ray is enabled. Finish on the full event.
        if (pulse.z > 0.5 && (pulse.y < 0.22 || behind < 0.0)) {
            discard;
        }
        float onset = smoothstep(0.20, 0.24, pulse.y);
        float wave = 1.0 - smoothstep(0.0, 0.055, abs(behind));
        float trail = 1.0 - smoothstep(0.0, 0.16, abs(behind - 0.025));
        float lit = smoothstep(-0.02, 0.01, behind) * onset;
        rgb *= 0.14 + 0.86 * max(lit, smoothstep(0.91, 1.0, pulse.y));
        rgb += (1.0 - smoothstep(0.85, 1.0, pulse.y)) * onset *
               (trail * 1.4 * v_color.rgb + wave * wave * vec3(1.3, 1.6, 2.0));
    }
    frag_color = vec4(clamp(rgb, 0.0, 1.0), v_color.a);
}
@end

@program event event_vs event_fs
