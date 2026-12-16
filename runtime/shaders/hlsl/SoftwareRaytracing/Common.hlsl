/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing: a wavefront path tracer in compute shaders, tracing rays against a CWBVH
 * built on the CPU (src/engine/SoftwareRT/CWBVH.cpp). It renders the same image as the hardware
 * raytracing shaders (Raytracing.hlsl): the same rays, materials, light sampling and random
 * numbers. Instead of one shader following each path through its bounces recursively, each step
 * is a kernel run for every path at once, with the paths' state kept in buffers in between:
 *
 *   generate                  camera rays
 *   extend, shade, connect    once per bounce: find the hits, shade them (adds emission, makes a
 *                             shadow ray towards the light and the next bounce ray), trace the
 *                             shadow rays and add the light of those that reach it
 *
 * (src/engine/SoftwareRT/Wavefront.h has the order.) There's one path per pixel, path i belongs to
 * pixel (i % width, i / width). Light is added straight into the raytracing output, which the
 * accumulate pass averages afterwards like the hardware raytracing output.
 *
 * Every kernel declares all of the bindings below, so they share one root signature / descriptor
 * set layout. Shader includes aren't recursive: kernels include shaders/common.h before this file,
 * and TraverseCWBVH.hlsl after it if they trace rays.
*/

// Hits per path, as MAX_BOUNCES in Raytracing.hlsl and kWavefrontMaxDepth in Wavefront.h.
#define MAX_BOUNCES 3

// Ray extents, as the hardware raytracing shaders' RayDesc.TMin and TMax.
#define RAY_TMIN 0.001f
#define RAY_TMAX 10000.0f

// Threads per group, as kWavefrontGroupSize in Wavefront.h.
#define WAVEFRONT_GROUP_SIZE 64

struct Vertex
{
    float3 position;
    float3 normal;
    float3 color;
    float2 texCoord;
};

// A path's next ray and how much of the light it finds still reaches the camera. 48 bytes, as
// kWavefrontPathStride in Wavefront.h.
struct PathState
{
    float3 origin;
    uint depth;          // Which hit along the path the ray is looking for, 1 for camera rays. 0 once the path has ended.
    float3 direction;
    float padding0;
    float3 throughput;   // Product of the colours of the surfaces hit so far.
    float padding1;
};

// A ray from a path's last hit towards a point on the light. It starts at the path's origin, which
// shade moves to the hit along with the shadow ray. 32 bytes, as kWavefrontShadowRayStride.
struct ShadowRay
{
    float3 direction;
    uint active;         // 0 when there's no shadow ray to trace.
    float3 contribution; // Light added to the pixel if the ray reaches the light.
    float padding;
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

// Per path state, one element per pixel.
[[vk::binding(8, 0)]] RWStructuredBuffer<PathState> Paths : register(u2);
[[vk::binding(9, 0)]] RWStructuredBuffer<float4> Hits : register(u3); // t, barycentrics, primitive index (asuint).
[[vk::binding(10, 0)]] RWStructuredBuffer<ShadowRay> ShadowRays : register(u4);

// Bindless textures, as in Raytracing.hlsl.
[[vk::binding(11, 0)]] StructuredBuffer<uint> TextureIndices : register(t5);
[[vk::binding(12, 0)]] Texture2D<float4> SceneTextures[] : register(t0, space1);
[[vk::binding(13, 0)]] SamplerState SceneSampler : register(s0);

uint getPathCount()
{
    return uniforms.width * uniforms.height;
}

uint2 getPixel(uint pathIndex)
{
    return uint2(pathIndex % uniforms.width, pathIndex / uniforms.width);
}

uint3 loadTriangleIndices(uint triangleIndex)
{
    return Indices.Load3(triangleIndex * 3 * 4);
}

// As HitAttribute() in Raytracing.hlsl.
float3 interpolate(float3 a, float3 b, float3 c, float2 barycentrics)
{
    return a + barycentrics.x * (b - a) + barycentrics.y * (c - a);
}

float2 interpolate(float2 a, float2 b, float2 c, float2 barycentrics)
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
