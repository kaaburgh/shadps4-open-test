#version 450

// dst[w] = src[w] ^ key(w, region_id, round) for w < words. src and dst are different guest
// allocations, so one dispatch reads one and writes another. Must match mix_key() in main.c.

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(std430, set = 0, binding = 0) readonly buffer Src {
    uint src[];
};

layout(std430, set = 0, binding = 1) writeonly buffer Dst {
    uint dst[];
};

layout(std430, set = 0, binding = 2) readonly buffer Params {
    uint words;
    uint region_id;
    uint round_id;
};

void main() {
    uint w = min(gl_GlobalInvocationID.x, words - 1u);
    uint k = w * 0x27D4EB2Fu + region_id * 0x165667B1u + round_id;
    k ^= k >> 15;
    k *= 0x846CA68Bu;
    dst[w] = src[w] ^ k;
}
