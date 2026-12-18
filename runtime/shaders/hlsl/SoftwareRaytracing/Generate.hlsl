/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing, see Common.hlsl. Starts every pixel's path with its camera ray, and clears
 * the pixel for the light the path finds.
*/

#include "shaders/common.h"
#include "shaders/hlsl/SceneTypes.hlsl"
#include "shaders/hlsl/SoftwareRaytracing/Common.hlsl"
#include "shaders/hlsl/SceneSurface.hlsl"

[numthreads(WAVEFRONT_GROUP_SIZE, 1, 1)]
void generate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= getPathCount())
    {
        return;
    }

    const uint2 pixel = getPixel(id.x);

    PathState path = (PathState)0;
    generateCameraRay(pixel, uint2(uniforms.width, uniforms.height), path.origin, path.direction);
    path.depth = 1;
    path.throughput = float3(1.0f, 1.0f, 1.0f);
    Paths[id.x] = path;

    RenderTarget[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
}
