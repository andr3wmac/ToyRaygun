/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Software raytracing, see Common.hlsl. Finds the nearest hit of every active path's ray. Like
 * the hardware raytracing shaders' camera and bounce rays, back faces are culled.
*/

#include "shaders/common.h"
#include "shaders/hlsl/SoftwareRaytracing/Common.hlsl"
#include "shaders/hlsl/SoftwareRaytracing/TraverseCWBVH.hlsl"

[numthreads(WAVEFRONT_GROUP_SIZE, 1, 1)]
void extend(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= getPathCount())
    {
        return;
    }

    const PathState path = Paths[id.x];
    if (path.depth == 0)
    {
        return;
    }

    const CWBVHHit hit = traceRayCWBVH(path.origin, path.direction, RAY_TMIN, RAY_TMAX, true);
    Hits[id.x] = float4(hit.t, hit.barycentrics, asfloat(hit.primitiveIndex));
}
