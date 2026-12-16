/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing, see Common.hlsl. Shades every active path's hit, like primaryHit() in
 * Raytracing.hlsl: lights add their colour, other surfaces sample a point on the light (a shadow
 * ray for connect to trace) and continue the path in a cosine weighted direction. The recursion
 * there becomes the throughput here: the light found at each hit is scaled by the colours of the
 * surfaces before it.
*/

#include "shaders/common.h"
#include "shaders/hlsl/SoftwareRaytracing/Common.hlsl"

[numthreads(WAVEFRONT_GROUP_SIZE, 1, 1)]
void shade(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= getPathCount())
    {
        return;
    }

    // Every path's shadow ray is written, inactive unless this hit makes one.
    ShadowRay shadowRay = (ShadowRay)0;

    PathState path = Paths[id.x];
    if (path.depth != 0)
    {
        const float4 hit = Hits[id.x];
        if (hit.x >= RAY_TMAX)
        {
            // Missed everything, the background is black.
            path.depth = 0;
        }
        else
        {
            const uint2 pixel = getPixel(id.x);
            const uint triangleIndex = asuint(hit.w);
            const float2 barycentrics = hit.yz;
            const uint materialID = MaterialIDs[triangleIndex];

            if (materialID == MATERIAL_DEFAULT)
            {
                const uint depth = path.depth;
                const float3 hitPosition = path.origin + hit.x * path.direction;

                const uint3 indices = loadTriangleIndices(triangleIndex);
                const Vertex v0 = Vertices[indices.x];
                const Vertex v1 = Vertices[indices.y];
                const Vertex v2 = Vertices[indices.z];
                const float3 vertexNormal = normalize(interpolate(v0.normal, v1.normal, v2.normal, barycentrics));
                float3 vertexColor = interpolate(v0.color, v1.color, v2.color, barycentrics);

                // Multiply in the triangle's texture, as primaryHit() does.
                const float2 texCoord = interpolate(v0.texCoord, v1.texCoord, v2.texCoord, barycentrics);
                const uint textureIndex = TextureIndices[triangleIndex];
                vertexColor *= SceneTextures[NonUniformResourceIndex(textureIndex)].SampleLevel(SceneSampler, texCoord, 0).rgb;

                // The hardware raytracing shaders stop at MAX_BOUNCES hits: the last hit can only
                // add light if it's a light itself, its shadow ray counts as blocked.
                if (depth < MAX_BOUNCES)
                {
                    // Same Halton dimensions as primaryHit(): 2 for the camera ray's jitter, then
                    // 4 per hit, 2 for the light sample and 2 for the bounce.
                    const uint offset = RandomTexture[pixel].x;
                    const float2 r = float2(halton(offset + uniforms.frameIndex, 2 + depth * 4 + 0),
                                            halton(offset + uniforms.frameIndex, 2 + depth * 4 + 1));

                    const LightSample light = sampleAreaLight(uniforms.light, r, hitPosition, vertexNormal);

                    shadowRay.direction = light.direction;
                    shadowRay.active = 1;
                    shadowRay.contribution = path.throughput * (light.color * vertexColor);

                    const float2 bounceSample = float2(halton(offset + uniforms.frameIndex, 2 + depth * 4 + 2),
                                                       halton(offset + uniforms.frameIndex, 2 + depth * 4 + 3));

                    float3 sampleDirection = sampleCosineWeightedHemisphere(bounceSample);
                    sampleDirection = alignHemisphereWithNormal(sampleDirection, vertexNormal);
                    sampleDirection = normalize(sampleDirection);

                    // The shadow ray starts here too.
                    path.origin = hitPosition;
                    path.direction = normalize(sampleDirection);
                    path.throughput *= vertexColor;
                    path.depth = depth + 1;
                }
                else
                {
                    path.depth = 0;
                }
            }
            else
            {
                // Lights add their colour. Anything else is an unknown material, shown in magenta
                // as in primaryHit().
                const float3 color = (materialID == MATERIAL_EMISSIVE) ? uniforms.light.color : float3(1.0f, 0.0f, 1.0f);
                RenderTarget[pixel] += float4(path.throughput * color, 0.0f);
                path.depth = 0;
            }
        }

        Paths[id.x] = path;
    }

    ShadowRays[id.x] = shadowRay;
}
