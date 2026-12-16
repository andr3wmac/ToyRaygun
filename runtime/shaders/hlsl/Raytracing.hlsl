/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * This shader is based on D3D12 Raytracing Sample from:
     https://github.com/microsoft/DirectX-Graphics-Samples/
 * By Microsoft
*/

#include "shaders/common.h"

#define MAX_BOUNCES 3

struct Vertex
{
    float3 position;
    float3 normal;
    float3 color;
    float2 texCoord;
};

// register() is used by D3D12, [[vk::binding(binding, set)]] by Vulkan (D3D12 ignores it).
// Vulkan has a single binding namespace per descriptor set, unlike D3D12's separate t/u/b/s
// registers, so each resource needs its own binding number.
[[vk::binding(0, 0)]] RaytracingAccelerationStructure Scene : register(t0);
[[vk::binding(1, 0)]] RWTexture2D<float4> RenderTarget : register(u0);
[[vk::binding(2, 0)]] RWTexture2D<uint> RandomTexture : register(u2);

[[vk::binding(3, 0)]] ByteAddressBuffer Indices : register(t3);
[[vk::binding(4, 0)]] StructuredBuffer<Vertex> Vertices : register(t4);
[[vk::binding(5, 0)]] StructuredBuffer<uint> MaterialIDs : register(t5);

[[vk::binding(6, 0)]] ConstantBuffer<Uniforms> uniforms : register(b0);

// Bindless textures: all of the scene's textures in an array with no fixed size, and the index of
// each triangle's texture in it. The array has its own register space as it takes up all of its registers.
[[vk::binding(7, 0)]] StructuredBuffer<uint> TextureIndices : register(t6);
[[vk::binding(8, 0)]] Texture2D<float4> SceneTextures[] : register(t0, space1);
[[vk::binding(9, 0)]] SamplerState SceneSampler : register(s0);

// Load the three 32 bit indices of a triangle from a byte addressed buffer.
uint3 LoadTriangleIndices(uint triangleIndex)
{
    const uint indexSizeInBytes = 4;
    const uint indicesPerTriangle = 3;
    return Indices.Load3(triangleIndex * indicesPerTriangle * indexSizeInBytes);
}

typedef BuiltInTriangleIntersectionAttributes MyAttributes;

struct RayPayload
{
    float4 color;
    uint recursionDepth;
};

struct ShadowPayload
{
    bool hit;
};

// Retrieve hit world position.
float3 HitWorldPosition()
{
    return WorldRayOrigin() + RayTCurrent() * WorldRayDirection();
}

// Retrieve attribute at a hit position interpolated from vertex attributes using the hit's barycentrics.
float3 HitAttribute(float3 vertexAttribute[3], BuiltInTriangleIntersectionAttributes attr)
{
    return vertexAttribute[0] +
        attr.barycentrics.x * (vertexAttribute[1] - vertexAttribute[0]) +
        attr.barycentrics.y * (vertexAttribute[2] - vertexAttribute[0]);
}

float2 HitAttribute(float2 vertexAttribute[3], BuiltInTriangleIntersectionAttributes attr)
{
    return vertexAttribute[0] +
        attr.barycentrics.x * (vertexAttribute[1] - vertexAttribute[0]) +
        attr.barycentrics.y * (vertexAttribute[2] - vertexAttribute[0]);
}

// Generate a ray in world space for a camera pixel corresponding to an index from the dispatched 2D grid.
inline void GenerateCameraRay(uint2 index, out float3 origin, out float3 direction)
{
    float2 pixel = (float2)index;

    // Apply a random offset to random number index to decorrelate pixels
    uint offset = RandomTexture[DispatchRaysIndex().xy].x;

    // Add a random offset to the pixel coordinates for antialiasing
    float2 r = float2(halton(offset + uniforms.frameIndex, 0),
                      halton(offset + uniforms.frameIndex, 1));

    pixel += r;

    float2 uv = pixel / DispatchRaysDimensions().xy;
    uv = uv * 2.0f - 1.0f;

    // Invert Y for DirectX-style coordinates.
    uv.y = -uv.y;

    // Unproject the pixel coordinate into a ray.
    float4 world = mul(float4(uv, 0, 1), uniforms.camera.invViewProjMtx);

    world.xyz /= world.w;
    origin = uniforms.camera.position.xyz;
    direction = normalize(world.xyz - origin);
}

float4 tracePrimaryRay(RayDesc ray, uint currentRayRecursionDepth)
{
    if (currentRayRecursionDepth >= MAX_BOUNCES)
    {
        return float4(0, 0, 0, 0);
    }

    RayPayload payload = { float4(0, 0, 0, 0), currentRayRecursionDepth + 1 };

    TraceRay(Scene,
        RAY_FLAG_CULL_BACK_FACING_TRIANGLES,    // RayFlags
        0xFF,                                   // InstanceInclusionMask
        0,                                      // RayContributionToHitGroupIndex
        1,                                      // MultiplierForGeometryContributionToHitGroupIndex
        0,                                      // MissShaderIndex
        ray,
        payload);

    return payload.color;
}

bool traceShadowRay(RayDesc ray, uint currentRayRecursionDepth)
{
    if (currentRayRecursionDepth >= MAX_BOUNCES)
    {
        return true;
    }

    ShadowPayload shadowPayload;
    shadowPayload.hit = false;

    TraceRay(Scene,
        0,              // RayFlags
        0xFF,           // InstanceInclusionMask
        1,              // RayContributionToHitGroupIndex
        0,              // MultiplierForGeometryContributionToHitGroupIndex
        1,              // MissShaderIndex
        ray,
        shadowPayload
    );

    return shadowPayload.hit;
}

[shader("raygeneration")]
void raygen()
{
    float3 rayDir;
    float3 origin;

    // Generate a ray for a camera pixel corresponding to an index from the dispatched 2D grid.
    GenerateCameraRay(DispatchRaysIndex().xy, origin, rayDir);

    // Trace the ray.
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = rayDir;
    ray.TMin = 0.001;
    ray.TMax = 10000.0;

    uint currentRecursionDepth = 0;
    float4 color = tracePrimaryRay(ray, currentRecursionDepth);

    // Write the raytraced color to the output texture.
    RenderTarget[DispatchRaysIndex().xy] = color;
}

[shader("closesthit")]
void primaryHit(inout RayPayload payload, in MyAttributes attr)
{
    float3 hitPosition = HitWorldPosition();

    // Load up the 3 vertex indices for the triangle.
    uint triangleIndex = PrimitiveIndex();
    const uint3 indices = LoadTriangleIndices(triangleIndex);

    // Retrieve corresponding vertex normals for the triangle vertices.
    float3 vertexNormals[3] = {
        Vertices[indices[0]].normal,
        Vertices[indices[1]].normal,
        Vertices[indices[2]].normal
    };
    float3 vertexNormal = normalize(HitAttribute(vertexNormals, attr));

    // Retrieve corresponding vertex colors for the triangle vertices.
    float3 vertexColors[3] = {
        Vertices[indices[0]].color,
        Vertices[indices[1]].color,
        Vertices[indices[2]].color
    };
    float3 vertexColor = HitAttribute(vertexColors, attr);

    uint materialID = MaterialIDs[triangleIndex];

    // Error
    payload.color = float4(1.0, 0.0, 1.0, 1.0);

    // Default
    if (materialID == MATERIAL_DEFAULT)
    {
        // Multiply in the triangle's texture, which is plain white for untextured materials. The
        // sRGB texture format converts to linear color when sampled. Rays have no derivatives to
        // pick a mip level with, so this samples the full size image and leaves antialiasing to
        // accumulating jittered frames. Neighbouring rays can hit different textures, which
        // NonUniformResourceIndex tells the compiler.
        float2 vertexTexCoords[3] = {
            Vertices[indices[0]].texCoord,
            Vertices[indices[1]].texCoord,
            Vertices[indices[2]].texCoord
        };
        float2 texCoord = HitAttribute(vertexTexCoords, attr);
        uint textureIndex = TextureIndices[triangleIndex];
        vertexColor *= SceneTextures[NonUniformResourceIndex(textureIndex)].SampleLevel(SceneSampler, texCoord, 0).rgb;

        // Per pixel offset into the sample sequence, so neighbouring pixels sample different
        // points on the light rather than all sharing one per frame.
        uint offset = RandomTexture[DispatchRaysIndex().xy].x;

        // Each bounce has 4 Halton dimensions after the 2 used for the camera ray's jitter: 2 for
        // the light sample and 2 for the secondary ray. Same layout as the Metal shader.
        float2 r = float2(halton(offset + uniforms.frameIndex, 2 + payload.recursionDepth * 4 + 0),
                          halton(offset + uniforms.frameIndex, 2 + payload.recursionDepth * 4 + 1));

        LightSample light;
        light = sampleAreaLight(uniforms.light, r, hitPosition, vertexNormal);

        float3 primaryLightColor = light.color;

        // Trace Shadow Ray
        RayDesc shadowRay;
        shadowRay.Origin = hitPosition;
        shadowRay.Direction = light.direction;
        shadowRay.TMin = 0.001;
        shadowRay.TMax = 10000.0;
        bool shadowRayHit = traceShadowRay(shadowRay, payload.recursionDepth);
        float shadowFactor = shadowRayHit ? 0.0 : 1.0;

        // Only sample a secondary ray if it can be traced. At the depth limit,
        // the secondary ray's Halton dimensions are outside the prime table.
        float3 secondaryLightColor = 0.0f;
        if (payload.recursionDepth < MAX_BOUNCES)
        {
            float2 bounceSample = float2(halton(offset + uniforms.frameIndex, 2 + payload.recursionDepth * 4 + 2),
                                         halton(offset + uniforms.frameIndex, 2 + payload.recursionDepth * 4 + 3));

            // Trace Secondary Ray
            float3 sampleDirection = sampleCosineWeightedHemisphere(bounceSample);
            sampleDirection = alignHemisphereWithNormal(sampleDirection, vertexNormal);
            sampleDirection = normalize(sampleDirection);

            RayDesc secondaryRay;
            secondaryRay.Origin = hitPosition;
            secondaryRay.Direction = normalize(sampleDirection);
            secondaryRay.TMin = 0.001;
            secondaryRay.TMax = 10000.0;

            secondaryLightColor = tracePrimaryRay(secondaryRay, payload.recursionDepth).rgb;
        }

        // Final Color
        payload.color = float4((primaryLightColor * vertexColor * shadowFactor) + (secondaryLightColor * vertexColor), 1.0);
    }

    // Emissive
    if (materialID == MATERIAL_EMISSIVE)
    {
        payload.color = float4(uniforms.light.color, 1.0);
    }
}

[shader("miss")]
void primaryMiss(inout RayPayload payload)
{
    payload.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
}

[shader("closesthit")]
void shadowHit(inout ShadowPayload payload, in MyAttributes attribs)
{
    payload.hit = true;

    uint triangleIndex = PrimitiveIndex();
    uint materialID = MaterialIDs[triangleIndex];

    // Emissive
    if (materialID == MATERIAL_EMISSIVE)
    {
        // Hitting a light means we're not in shadow.
        payload.hit = false;
    }
}

[shader("miss")]
void shadowMiss(inout ShadowPayload payload)
{
    payload.hit = false;
}