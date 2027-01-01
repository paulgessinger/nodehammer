// Metal and WebGPU only. The scene has single-sample, reversed-Z depth and
// top-left texture coordinates on both. No history depth is sampled.
@module tube

@cs reduce_cs
layout(local_size_x=8, local_size_y=8, local_size_z=1) in;
layout(binding=0) uniform texture2D surface;
@image_sample_type surface unfilterable_float
@sampler_type nearest_depth nonfiltering
layout(binding=0) uniform sampler nearest_depth;
struct Tile { float z; };
layout(binding=1) buffer reduced { Tile tile[]; };
shared float groupDepth[64];

void main() {
    // Every sample matters. A single clear pixel makes the tile depth zero
    // and prevents it from hiding anything. Repeat edge pixels in partial tiles.
    ivec2 size = textureSize(sampler2D(surface, nearest_depth), 0);
    ivec2 xy = ivec2(gl_GlobalInvocationID.xy) * 2;
    float z = 1.0;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 p = min(size - 1, xy + ivec2(i, j));
            z = min(z, texelFetch(sampler2D(surface, nearest_depth), p, 0).r);
        }
    }
    uint lane = gl_LocalInvocationIndex;
    groupDepth[lane] = z;
    barrier();
    for (uint d = 32u; d > 0u; d /= 2u) {
        if (lane < d) {
            groupDepth[lane] = min(groupDepth[lane], groupDepth[lane + d]);
        }
        barrier();
    }
    if (lane == 0u) {
        tile[gl_WorkGroupID.x + gl_WorkGroupID.y * uint((size.x + 15) / 16)].z = groupDepth[0];
    }
}
@end
@program reduce reduce_cs

@cs compact_cs
// One workgroup per indirect draw, one lane per block of 16 placements.
layout(local_size_x=128, local_size_y=1, local_size_z=1) in;
layout(binding=0) uniform occlusion_params {
    mat4 vp;
    vec4 info; // target width, height, tiles per row, retest
};
struct Job {
    uint first;
    uint endIdx;
    uint source;
    uint destination;
    uint bounds;
    uint indexCount;
};
struct Box { vec4 lo; vec4 hi; };
struct Instance { vec4 c0; vec4 c1; vec4 c2; vec4 c3; vec4 extra; };
struct Args { uint count; uint instances; uint index; int base; uint start; };
struct Tile { float z; };
struct Bit { uint flag; };
layout(binding=0) readonly buffer jobs { Job job[]; };
layout(binding=1) readonly buffer boxes { Box box[]; };
layout(binding=2) readonly buffer input_instances { Instance srcInst[]; };
layout(binding=3) readonly buffer depths { Tile depthTile[]; };
layout(binding=4) buffer output_instances { Instance dstInst[]; };
layout(binding=5) buffer arguments { Args args[]; };
layout(binding=6) buffer history { Bit deferred[]; };
shared uint prefix[128];

bool occluded(Box bbox) {
    vec3 lo = vec3(1.0);
    vec3 hi = vec3(-1.0);
    for (int i = 0; i < 8; ++i) {
        bvec3 upper = bvec3((i & 1) != 0, (i & 2) != 0, (i & 4) != 0);
        vec3 p = mix(bbox.lo.xyz, bbox.hi.xyz, upper);
        vec4 q = vp * vec4(p, 1.0);
        // Crossing the eye, near or far plane invalidates this proof.
        if (!(q.w > 0.0 && q.z > 0.0 && q.z < q.w)) {
            return false;
        }
        vec3 ndc = q.xyz / q.w;
        ndc.y = -ndc.y;
        lo = min(lo, ndc);
        hi = max(hi, ndc);
    }
    // Round outward by a pixel and include every overlapping 16x16 tile.
    ivec2 a = ivec2(max(vec2(0.0), floor((lo.xy + 1.0) * 0.5 * info.xy) - 1.0)) / 16;
    ivec2 b = ivec2(min(info.xy - 1.0, ceil((hi.xy + 1.0) * 0.5 * info.xy))) / 16;
    if (a.x > b.x || a.y > b.y || (b.x - a.x + 1) * (b.y - a.y + 1) > 1024) {
        return false;
    }
    // Bias toward the camera. Depth ties, including the block's own visible
    // fragments when predicting the next frame, must never count as occlusion.
    float nearest = hi.z * 1.0001 + 1e-9;
    for (int y = a.y; y <= b.y; ++y) {
        for (int x = a.x; x <= b.x; ++x) {
            if (!(depthTile[y * int(info.z) + x].z > nearest)) {
                return false;
            }
        }
    }
    return true;
}

void main() {
    uint id = gl_WorkGroupID.x;
    uint lane = gl_LocalInvocationIndex;
    Job j = job[id];
    uint blockIdx = j.first / 16u + lane;
    uint a = max(j.first, blockIdx * 16u);
    uint b = min(j.endIdx, blockIdx * 16u + 16u);
    uint take = 0u;
    if (a < b) {
        // Both dispatches use the same disjoint jobs. Stale history can only
        // change which pass draws a block, never whether we test it this frame.
        bool later = deferred[j.source + a].flag != 0u;
        if (info.w < 0.5) {
            if (!later) {
                take = b - a;
            }
        } else {
            bool hidden = occluded(box[j.bounds + blockIdx]);
            deferred[j.source + a].flag = hidden ? 1u : 0u;
            if (later && !hidden) {
                take = b - a;
            }
        }
    }
    // Inclusive scan keeps source order within each draw. Even inactive lanes
    // participate in all workgroup barriers.
    prefix[lane] = take;
    barrier();
    for (uint d = 1u; d < 128u; d *= 2u) {
        uint tmp = 0u;
        if (lane >= d) {
            tmp = prefix[lane - d];
        }
        barrier();
        prefix[lane] += tmp;
        barrier();
    }
    if (lane == 127u) {
        args[id] = Args(j.indexCount, prefix[127], 0u, 0, 0u);
    }
    uint dest = j.destination + prefix[lane] - take;
    for (uint k = 0u; k < take; ++k) {
        dstInst[dest + k] = srcInst[j.source + a + k];
    }
}
@end
@program compact compact_cs
