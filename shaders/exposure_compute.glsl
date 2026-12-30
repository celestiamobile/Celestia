// SPDX-License-Identifier: GPL-2.0-or-later
layout(local_size_x = 128) in;
layout(binding = 0) uniform highp sampler2D tex;
layout(binding = 1)
#include "exposureparams.glsl"
layout(binding = 2, rgba16f) writeonly uniform highp image2D strips;
#include "exposuresample.glsl"

// One workgroup per row. Keep the fragment path's RGBA16F rounding
// without writing the 256x256 sample texture to device memory.
shared vec2 tiles[256];
shared vec4 stats[128];
shared vec4 bins[128];

void main()
{
    int lane = int(gl_LocalInvocationIndex);
    int y = int(gl_WorkGroupID.x);
    float whiteEV = log2(whiteRadiance) + cameraEV;
    vec3 sums = vec3(0.0);
    float peak = 0.0;
    for (int x = lane; x < 256; x += 128)
    {
        vec4 tile = sampleTile(ivec2(x, y));
        vec2 sampleRG = unpackHalf2x16(packHalf2x16(tile.rg));
        vec2 sampleBA = unpackHalf2x16(packHalf2x16(tile.ba));
        tiles[x] = vec2(clamp(sampleRG.x - (cameraEV - 24.0), 0.0, 63.0), sampleRG.y);
        peak = max(peak, sampleBA.y);
        if (sampleRG.y > 0.0)
        {
            float light = exp2(min(sampleRG.x - whiteEV, 0.0));
            float visibility = min(light * 64.0, 1.0);
            float weight = sampleRG.y * visibility * visibility;
            sums += vec3(weight, weight * light, exp2(sampleBA.x));
        }
    }
    stats[lane] = vec4(sums, peak);
    barrier();

    // Eight independent partial histograms, each with 16 packed columns.
    int col = lane % 16;
    vec4 centers = float(col * 4) + vec4(0.0, 1.0, 2.0, 3.0);
    vec4 total = vec4(0.0);
    for (int x = lane / 16; x < 256; x += 8)
    {
        vec2 tile = tiles[x];
        total += tile.y * max(1.0 - abs(tile.x - centers), 0.0);
    }
    bins[lane] = total;
    barrier();
    if (lane < 16)
    {
        vec4 row = stats[lane];
        for (int i = lane + 16; i < 128; i += 16)
        {
            total += bins[i];
            row.xyz += stats[i].xyz;
            row.w = max(row.w, stats[i].w);
        }
        imageStore(strips, ivec2(lane, y), total);
        stats[lane] = row;
    }
    barrier();
    if (lane == 0)
    {
        vec4 row = stats[0];
        for (int i = 1; i < 16; ++i)
        {
            row.xyz += stats[i].xyz;
            row.w = max(row.w, stats[i].w);
        }
        imageStore(strips, ivec2(16, y), vec4(log2(max(row.xyz, vec3(exp2(EmptyLogFlux)))), row.w));
    }
}
