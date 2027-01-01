@module outline

@vs outline_vs
layout(binding=0) uniform vs_params {
    mat4 view_proj;
    vec4 eye;          // perspective: eye position, 1. Orthographic: view to eye, 0.
    vec4 viewport;     // xy = render size, z = render pixels per output pixel
    vec4 depth_params; // x = near, y = far, z = log depth, w = signed depth bias
};

// Each quad repeats an edge and its two incident face normals. The spare
// endpoint components select the end (0 or 1) and side (-1 or +1) of the quad.
in vec4 edge_a;
in vec4 edge_b;
in vec3 normal_a;
in vec3 normal_b;
in vec4 inst0;
in vec4 inst1;
in vec4 inst2;
in vec4 inst3;

out vec2 v_world_xy;
out vec4 v_line;
out vec2 v_style;

void main() {
    mat3 linear = mat3(inst0.xyz, inst1.xyz, inst2.xyz);
    vec3 a = linear * edge_a.xyz + inst3.xyz;
    vec3 b = linear * edge_b.xyz + inst3.xyz;
    vec4 ca = view_proj * vec4(a, 1.0);
    vec4 cb = view_proj * vec4(b, 1.0);

    // Pull the viewing direction into local space with the adjugate. The
    // sign test cancels its common determinant, even for mirrored placements.
    vec3 ray = eye.xyz - eye.w * a;
    vec3 local_ray = vec3(dot(ray, cross(inst1.xyz, inst2.xyz)),
                          dot(ray, cross(inst2.xyz, inst0.xyz)),
                          dot(ray, cross(inst0.xyz, inst1.xyz)));
    float facing_a = dot(local_ray, normal_a);
    float facing_b = dot(local_ray, normal_b);
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
    v_world_xy = vec2(0.0);
    v_line = vec4(0.0, 0.0, 0.0, 1.0);
    v_style = vec2(0.0);
    if ((facing_a > 0.0 && facing_b > 0.0) || (facing_a < 0.0 && facing_b < 0.0)) {
        return;
    }

    // Clip the centerline before dividing by w. Otherwise an endpoint behind
    // the eye can invert the expanded quad or send it across the screen.
    if (eye.w > 0.5) {
        float near_w = depth_params.x;
        if (max(ca.w, cb.w) < near_w) {
            return;
        }
        if (ca.w < near_w) {
            float t = (near_w - ca.w) / (cb.w - ca.w);
            a = mix(a, b, t);
            ca = mix(ca, cb, t);
            ca.w = near_w;
        } else if (cb.w < near_w) {
            float t = (near_w - cb.w) / (ca.w - cb.w);
            b = mix(b, a, t);
            cb = mix(cb, ca, t);
            cb.w = near_w;
        }
    }

    vec2 delta = (cb.xy / cb.w - ca.xy / ca.w) * (0.5 * viewport.xy);
    float len = length(delta);
    if (len < 0.001) {
        return;
    }
    vec2 axis = delta / len;
    float selected = inst3.w;
    float radius = max(0.6, mix(1.25, 2.0, selected) * viewport.z);
    vec2 corner = vec2(2.0 * edge_a.w - 1.0, edge_b.w) * (radius + 0.5);
    vec2 offset = axis * corner.x + vec2(-axis.y, axis.x) * corner.y;
    vec4 clip = mix(ca, cb, edge_a.w);
    clip.xy += offset * (2.0 / viewport.xy) * clip.w;
    if (depth_params.z > 0.5) {
        float fc = 2.0 / log2(depth_params.y + 1.0);
        clip.z = (log2(1.0 + clip.w) * fc - 1.0) * clip.w;
    }
    // Reversed perspective depth falls off as near/w. Keep its pull toward
    // the eye proportional to that scale even for very distant sensors.
    float bias_scale = eye.w > 0.5 && depth_params.w > 0.0 ? depth_params.x : clip.w;
    clip.z += depth_params.w * bias_scale;
    gl_Position = clip;
    v_world_xy = mix(a.xy, b.xy, edge_a.w);
    // Cancel perspective interpolation for stroke coordinates on GLES too.
    vec2 pixel = corner + vec2(edge_a.w * len, 0.0);
    v_line = vec4(pixel * clip.w, len, clip.w);
    v_style = vec2(radius, selected);
}
@end

@fs outline_fs
layout(binding=1) uniform fs_params {
    vec4 cut_start; // xy = start direction, z = enabled, w = span > pi
    vec4 cut_end;   // xy = end direction, z = minimum stroke coverage
};

in vec2 v_world_xy;
in vec4 v_line;
in vec2 v_style;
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
    // Round caps close the joins between independent silhouette segments.
    vec2 pixel = v_line.xy / v_line.w;
    pixel.x -= clamp(pixel.x, 0.0, v_line.z);
    float coverage = clamp(v_style.x + 0.5 - length(pixel), 0.0, 1.0);
    if (coverage <= cut_end.z) {
        discard;
    }
    vec3 color = mix(vec3(0.01, 0.95, 0.90), vec3(1.0, 0.65, 0.015), v_style.y);
    frag_color = vec4(color, coverage);
}
@end

@program outline outline_vs outline_fs
