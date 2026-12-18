/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * The scene's vertex format and the contract between finding what a ray hit and shading it.
 * However a hit is found (hardware raytracing, the software raytracing CWBVH traversal, or later a
 * rasterized visibility buffer), it's described by a Hit. SceneSurface.hlsl turns a Hit into the
 * Surface the shading code needs by reading the scene's own buffers, so only the step that finds
 * hits differs between the paths.

 * Included before the shader's bindings, which use these types. Shader includes aren't recursive,
 * so this file can't include anything itself.
*/

struct Vertex
{
    float3 position;
    float3 normal;
    float3 color;
    float2 texCoord;
};

// instanceIndex of a Hit that found nothing.
#define HIT_NONE 0xFFFFFFFFu

// What a ray hit. 20 bytes, as kWavefrontHitStride in src/engine/SoftwareRT/Wavefront.h.
struct Hit
{
    float t;              // Distance along the ray. The ray's tmax when nothing was hit.
    float2 barycentrics;  // Weights of the triangle's second and third vertex, as DXR's barycentrics.
    uint primitiveIndex;  // The triangle's index in the scene, as PrimitiveIndex().
    uint instanceIndex;   // As InstanceIndex(). The scene is a single instance for now, so 0, or HIT_NONE for a miss.
};

Hit makeMiss(float tmax)
{
    Hit hit;
    hit.t = tmax;
    hit.barycentrics = float2(0.0f, 0.0f);
    hit.primitiveIndex = 0;
    hit.instanceIndex = HIT_NONE;
    return hit;
}

bool isHit(Hit hit)
{
    return hit.instanceIndex != HIT_NONE;
}

// The hit surface as the shading code sees it.
struct Surface
{
    uint materialID;
    float3 normal;  // Interpolated vertex normal, normalized.
    float3 color;   // Interpolated vertex color, times the texture for MATERIAL_DEFAULT surfaces.
};
