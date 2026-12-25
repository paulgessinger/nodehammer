// Orthographic depth in the light's frame. All backends store 1 near
// the light and 0 at the far plane, independent of the viewing camera.
@module shadow

@vs shadow_vs
layout(binding=0) uniform shadow_vs_params {
    mat4 world_to_light;
    vec4 depth_params;
};

in vec3 a_position;
in vec4 inst0;
in vec4 inst1;
in vec4 inst2;
in vec4 inst3;
out vec2 world_xy;

void main() {
    vec4 world = a_position.x * inst0 + a_position.y * inst1 + a_position.z * inst2 + inst3;
    world_xy = world.xy;
    gl_Position = world_to_light * world;
    if (depth_params.x > 0.5) {
        gl_Position.z = gl_Position.z * 2.0 - 1.0;
    }
}
@end

@fs shadow_fs
layout(binding=1) uniform shadow_fs_params {
    vec4 cut_start_end;
    vec4 cut_params;
};
in vec2 world_xy;
out float scratch;

@include wedge.glsl.h

void main() {
    if (cut_params.x > 0.5 && insideWedge(world_xy, cut_start_end.xy, cut_start_end.zw,
                                          cut_params.y > 0.5)) {
        discard;
    }
    // The R8 attachment keeps this stage active on WebGPU. Color writes are masked.
    scratch = 0.0;
}
@end

@program shadow shadow_vs shadow_fs
