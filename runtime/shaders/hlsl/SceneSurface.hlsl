/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Turns a Hit (SceneTypes.hlsl) into the Surface the shading code needs, by reading the scene's
 * own buffers. The same for every way of finding hits.

 * The including shader declares the scene's buffers under these names (the bindings differ
 * between shaders), then includes this file after them:
 *   ByteAddressBuffer Indices;              3 32 bit indices per triangle.
 *   StructuredBuffer<Vertex> Vertices;
 *   StructuredBuffer<uint> MaterialIDs;     Per triangle.
 *   StructuredBuffer<uint> TextureIndices;  Per triangle, index into SceneTextures.
 *   Texture2D<float4> SceneTextures[];
 *   SamplerState SceneSampler;
 * Shader includes aren't recursive, so this file can't include anything itself.
*/

uint3 loadTriangleIndices(uint triangleIndex)
{
    return Indices.Load3(triangleIndex * 3 * 4);
}

float3 interpolate(float3 a, float3 b, float3 c, float2 barycentrics)
{
    return a + barycentrics.x * (b - a) + barycentrics.y * (c - a);
}

float2 interpolate(float2 a, float2 b, float2 c, float2 barycentrics)
{
    return a + barycentrics.x * (b - a) + barycentrics.y * (c - a);
}

// The surface at a hit, which must have hit something (isHit()).
Surface fetchSurface(Hit hit)
{
    Surface surface;
    surface.materialID = MaterialIDs[hit.primitiveIndex];

    const uint3 indices = loadTriangleIndices(hit.primitiveIndex);
    const Vertex v0 = Vertices[indices.x];
    const Vertex v1 = Vertices[indices.y];
    const Vertex v2 = Vertices[indices.z];
    surface.normal = normalize(interpolate(v0.normal, v1.normal, v2.normal, hit.barycentrics));
    surface.color = interpolate(v0.color, v1.color, v2.color, hit.barycentrics);

    // Multiply in the triangle's texture, which is plain white for untextured materials. Only lit
    // surfaces use their color, so other materials skip the texture read. The sRGB texture format
    // converts to linear color when sampled. Rays have no derivatives to pick a mip level with, so
    // this samples the full size image and leaves antialiasing to accumulating jittered frames.
    // Neighbouring rays can hit different textures, which NonUniformResourceIndex tells the compiler.
    if (surface.materialID == MATERIAL_DEFAULT)
    {
        const float2 texCoord = interpolate(v0.texCoord, v1.texCoord, v2.texCoord, hit.barycentrics);
        const uint textureIndex = TextureIndices[hit.primitiveIndex];
        surface.color *= SceneTextures[NonUniformResourceIndex(textureIndex)].SampleLevel(SceneSampler, texCoord, 0).rgb;
    }

    return surface;
}
