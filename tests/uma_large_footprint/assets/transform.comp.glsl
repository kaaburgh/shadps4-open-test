#version 450

// In place: region[w] = transform(region[w], w, region_id, round). One invocation per word;
// invocations past the end repeat the last word's identical write. Must match transform() in
// main.c.

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(std430, set = 0, binding = 0) buffer Region {
    uint region[];
};

layout(std430, set = 0, binding = 1) readonly buffer Params {
    uint words;
    uint region_id;
    uint round_id;
};

void main() {
    uint w = min(gl_GlobalInvocationID.x, words - 1u);
    uint x = region[w] ^ (w * 0x9E3779B1u + region_id * 0x85EBCA6Bu + round_id * 0xC2B2AE35u);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    region[w] = x;
}
