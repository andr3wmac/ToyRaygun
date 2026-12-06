/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
*/

#include "shaders/common.h"

// register() is used by D3D12, [[vk::binding(binding, set)]] by Vulkan (D3D12 ignores it).
[[vk::binding(0, 0)]] RWTexture2D<float4> InputTexture : register(u0);
[[vk::binding(1, 0)]] RWTexture2D<float4> AccumulateTexture : register(u1);

[[vk::binding(2, 0)]] ConstantBuffer<Uniforms> uniforms : register(b0);

// Accumulates the current frame's image with a running average of all previous frames to
// reduce noise over time.

[numthreads(1, 1, 1)]
void accumulate(uint3 idx : SV_DispatchThreadID)
{
    float3 color = InputTexture[idx.xy].rgb;

    // Compute the average of all frames including the current frame
    if (uniforms.sampleCount > 0)
    {
        float3 prevColor = AccumulateTexture[idx.xy].rgb;
        prevColor *= uniforms.sampleCount;

        color += prevColor;
        color /= (uniforms.sampleCount + 1);
    }

	AccumulateTexture[idx.xy] = float4(color, 1.0f);
}