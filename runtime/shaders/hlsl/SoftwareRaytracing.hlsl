/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing: rays traced in compute shaders against a CWBVH built on the CPU, for GPUs
 * without hardware raytracing. For now this is only a debug kernel that shows what the primary
 * rays hit, to check the BVH and its traversal. Like the hardware raytracing pass it writes this
 * frame's image into the raytracing output, which the accumulate pass then averages.
*/

#include "shaders/common.h"

struct Vertex
{
    float3 position;
    float3 normal;
    float3 color;
};

// register() is used by D3D12, [[vk::binding(binding, set)]] by Vulkan (D3D12 ignores it).
[[vk::binding(0, 0)]] RWTexture2D<float4> RenderTarget : register(u0);
[[vk::binding(1, 0)]] RWTexture2D<uint> RandomTexture : register(u1);

[[vk::binding(2, 0)]] ByteAddressBuffer Indices : register(t0);
[[vk::binding(3, 0)]] StructuredBuffer<Vertex> Vertices : register(t1);
[[vk::binding(4, 0)]] StructuredBuffer<uint> MaterialIDs : register(t2);

// The BVH, read by TraverseCWBVH.hlsl.
[[vk::binding(5, 0)]] StructuredBuffer<float4> CWBVHNodes : register(t3);
[[vk::binding(6, 0)]] StructuredBuffer<float4> CWBVHTriangles : register(t4);

[[vk::binding(7, 0)]] ConstantBuffer<Uniforms> uniforms : register(b0);

#include "shaders/hlsl/TraverseCWBVH.hlsl"

// What the debug kernel shows. Shaders are compiled when the renderer is created, so after
// changing this, switching raytracing mode (or backend) in the UI picks it up without a restart.
#define DEBUG_VIEW_SHADED        0 // Vertex colour, darker where the surface faces away from the camera. Lights in their colour.
#define DEBUG_VIEW_NORMALS       1 // Interpolated vertex normal.
#define DEBUG_VIEW_PRIMITIVE_ID  2 // A colour per triangle.
#define DEBUG_VIEW_BARYCENTRICS  3 // Weights of the triangle's three vertices.
#define DEBUG_VIEW_DISTANCE      4 // Distance to the hit, lighter is closer.
#define DEBUG_VIEW DEBUG_VIEW_SHADED

// The ray distance limit, as the hardware raytracing shaders' TMax.
#define RAY_TMAX 10000.0f

uint3 loadTriangleIndices(uint triangleIndex)
{
    return Indices.Load3(triangleIndex * 3 * 4);
}

float3 interpolate(float3 a, float3 b, float3 c, float2 barycentrics)
{
    return a + barycentrics.x * (b - a) + barycentrics.y * (c - a);
}

// The same rays as GenerateCameraRay() in Raytracing.hlsl, including the jitter, so both modes
// sample the same points for each pixel and frame. Keep the two in sync.
void generateCameraRay(uint2 index, uint2 dimensions, out float3 origin, out float3 direction)
{
    float2 pixel = (float2)index;

    // Apply a random offset to random number index to decorrelate pixels
    uint offset = RandomTexture[index].x;

    // Add a random offset to the pixel coordinates for antialiasing
    float2 r = float2(halton(offset + uniforms.frameIndex, 0),
                      halton(offset + uniforms.frameIndex, 1));

    pixel += r;

    float2 uv = pixel / dimensions;
    uv = uv * 2.0f - 1.0f;

    // Invert Y for DirectX-style coordinates.
    uv.y = -uv.y;

    // Unproject the pixel coordinate into a ray.
    float4 world = mul(float4(uv, 0, 1), uniforms.camera.invViewProjMtx);

    world.xyz /= world.w;
    origin = uniforms.camera.position.xyz;
    direction = normalize(world.xyz - origin);
}

// A well spread colour for an integer.
float3 hashColor(uint value)
{
    value ^= value >> 16;
    value *= 0x7FEB352Du;
    value ^= value >> 15;
    value *= 0x846CA68Bu;
    value ^= value >> 16;
    return float3(value & 255, (value >> 8) & 255, (value >> 16) & 255) / 255.0f;
}

[numthreads(8, 8, 1)]
void debugTrace(uint3 idx : SV_DispatchThreadID)
{
    const uint2 dimensions = uint2(uniforms.width, uniforms.height);
    if (any(idx.xy >= dimensions))
    {
        return;
    }

    float3 origin;
    float3 direction;
    generateCameraRay(idx.xy, dimensions, origin, direction);

    const CWBVHHit hit = traceRayCWBVH(origin, direction, RAY_TMAX);
    if (hit.t >= RAY_TMAX)
    {
        RenderTarget[idx.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const uint3 indices = loadTriangleIndices(hit.primitiveIndex);
    const Vertex v0 = Vertices[indices.x];
    const Vertex v1 = Vertices[indices.y];
    const Vertex v2 = Vertices[indices.z];
    const float3 normal = normalize(interpolate(v0.normal, v1.normal, v2.normal, hit.barycentrics));

    float3 color;
#if DEBUG_VIEW == DEBUG_VIEW_SHADED
    if (MaterialIDs[hit.primitiveIndex] == MATERIAL_EMISSIVE)
    {
        color = uniforms.light.color;
    }
    else
    {
        const float3 vertexColor = interpolate(v0.color, v1.color, v2.color, hit.barycentrics);
        color = vertexColor * (0.2f + 0.8f * abs(dot(normal, direction)));
    }
#elif DEBUG_VIEW == DEBUG_VIEW_NORMALS
    color = normal * 0.5f + 0.5f;
#elif DEBUG_VIEW == DEBUG_VIEW_PRIMITIVE_ID
    color = hashColor(hit.primitiveIndex);
#elif DEBUG_VIEW == DEBUG_VIEW_BARYCENTRICS
    color = float3(1.0f - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics.x, hit.barycentrics.y);
#elif DEBUG_VIEW == DEBUG_VIEW_DISTANCE
    color = 1.0f / (1.0f + hit.t);
#endif

    RenderTarget[idx.xy] = float4(color, 1.0f);
}
