@module event

@vs event_vs
layout(binding=0) uniform vs_params {
    mat4 view_proj;
    vec4 depth_params; // x = logarithmic depth enabled, y = far plane
    vec4 color_cut;    // rgb = layer color, w = minimum |energy| or -1 for no energy
    vec4 selection;    // xyz = source row in three exact chunks, or negative if none
};

in vec3 a_position;
in vec3 a_normal;
// Affine world matrix. Its unused bottom row carries the source row and energy.
in vec4 inst0;
in vec4 inst1;
in vec4 inst2;
in vec4 inst3;

out vec3 v_normal;
out vec2 v_world_xy;
out vec3 v_color;

void main() {
    float energy = inst3.w;
    if (abs(energy) < color_cut.w) {
        // All vertices of this instance collapse outside the clip volume.
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_normal = vec3(0.0);
        v_world_xy = vec2(0.0);
        v_color = vec3(0.0);
        return;
    }

    vec3 world = a_position.x * inst0.xyz + a_position.y * inst1.xyz
               + a_position.z * inst2.xyz + inst3.xyz;
    v_world_xy = world.xy;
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
    v_color = color_cut.rgb;
    if (color_cut.w >= 0.0 && energy < 0.0) {
        v_color = vec3(0.045, 0.30, 1.0);
    }
    if (all(equal(vec3(inst0.w, inst1.w, inst2.w), selection.xyz))) {
        // White stays distinct from both yellow tracks and signed deposits.
        v_color = vec3(2.0);
    }
}
@end

@fs event_fs
layout(binding=1) uniform fs_params {
    vec4 cut_start; // xy = start direction, z = enabled, w = span > pi
    vec4 cut_end;   // xy = end direction
};

in vec3 v_normal;
in vec2 v_world_xy;
in vec3 v_color;
out vec4 frag_color;

void main() {
    if (cut_start.z > 0.5) {
        float side_start = cut_start.x * v_world_xy.y - cut_start.y * v_world_xy.x;
        float side_end = cut_end.x * v_world_xy.y - cut_end.y * v_world_xy.x;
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
    frag_color = vec4(v_color * (0.54 + 0.62 * diffuse), 1.0);
}
@end

@program event event_vs event_fs
