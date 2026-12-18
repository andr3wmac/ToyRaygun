/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing, see Common.hlsl. Traces the shadow rays shade made and adds the light of
 * those that reach the light. Like the hardware raytracing shaders' shadow rays (shadowHit() and
 * shadowMiss() in Raytracing.hlsl), the ray isn't stopped at the light: its nearest hit decides.
 * Nothing hit, or the light, means it's not in shadow. Faces aren't culled.
*/

#include "shaders/common.h"
#include "shaders/hlsl/SceneTypes.hlsl"
#include "shaders/hlsl/SoftwareRaytracing/Common.hlsl"
#include "shaders/hlsl/SceneSurface.hlsl"
#include "shaders/hlsl/SoftwareRaytracing/TraverseCWBVH.hlsl"

[numthreads(WAVEFRONT_GROUP_SIZE, 1, 1)]
void connect(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= getPathCount())
    {
        return;
    }

    const ShadowRay shadowRay = ShadowRays[id.x];
    if (shadowRay.active == 0)
    {
        return;
    }

    const Hit hit = traceRayCWBVH(Paths[id.x].origin, shadowRay.direction, RAY_TMIN, RAY_TMAX, false);
    const bool reachesLight = !isHit(hit) || (MaterialIDs[hit.primitiveIndex] == MATERIAL_EMISSIVE);
    if (reachesLight)
    {
        const uint2 pixel = getPixel(id.x);
        RenderTarget[pixel] += float4(shadowRay.contribution, 0.0f);
    }
}
