/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * Ray traversal of a CWBVH built by TinyBVH (src/engine/SoftwareRT/CWBVH.cpp). This is an HLSL
 * port of traverse_cwbvh.slang from TinyBVH 1.9.2, https://github.com/jbikker/tinybvh
 * Copyright (c) 2024-2026, Jacco Bikker / Breda University of Applied Sciences. MIT License,
 * see lib/tinybvh/LICENSE. The kernel is based on CUDA code by AlanWBFT, https://github.com/AlanIWBFT

 * Changes from the original: a minimum hit distance (tmin) and optional back face culling, so rays
 * behave like DXR / Vulkan raytracing rays (RayDesc.TMin, RAY_FLAG_CULL_BACK_FACING_TRIANGLES).

 * The including shader declares the two buffers, uploaded exactly as TinyBVH built them:
 *   StructuredBuffer<float4> CWBVHNodes;      5 float4s per node, the root first.
 *   StructuredBuffer<float4> CWBVHTriangles;  3 float4s per triangle (TinyBVH's default format,
 *                                             without CWBVH_COMPRESSED_TRIS).
 * Hits are returned as SceneTypes.hlsl's Hit, which the including shader includes first. Shader
 * includes aren't recursive, so this file can't include anything itself.
*/

// Each stack entry is a node with children left to visit. A full stack drops further entries
// (and so misses their children) rather than overflowing, as in TinyBVH's kernels. 24 is TinyBVH's
// default and plenty for a well built 8 wide tree.
#define CWBVH_STACK_SIZE 24
#define CWBVH_TRIANGLE_STRIDE 3

// The 4 quantized (8 bit) child bounds packed in w, as floats in [1, 2): each byte goes into the
// top of the mantissa of 1.0f. The slab test compensates with a scale of 256 and a bias of 1.
float4 cwbvhUnpackBounds(uint w)
{
    const uint mantissaMask = 0x007F8000u; // Mantissa bits 22..15.
    const uint one = 0x3F800000u;           // 1.0f
    return asfloat((uint4(w << 15, w << 7, w >> 1, w >> 9) & mantissaMask) | one);
}

// Slab test of 4 of a node's 8 children. Returns the bits to set in the hit mask for those hit.
uint cwbvhChildHits(uint meta4, uint octinv4,
                    float4 lox4, float4 hix4, float4 loy4, float4 hiy4, float4 loz4, float4 hiz4,
                    float3 idir, float3 orig, float tmin, float tmax)
{
    const uint isInner4 = (meta4 & (meta4 << 1)) & 0x10101010u;
    // Expand the 0x10 marker in each byte to 0xFF: (x << 4) - (x >> 4) is 0x100 - 0x01 per marked
    // byte, with no carry into the neighbours.
    const uint innerMask4 = (isInner4 << 4) - (isInner4 >> 4);
    const uint bitIndex4 = (meta4 ^ (octinv4 & innerMask4)) & 0x1F1F1F1Fu;
    const uint childBits4 = (meta4 >> 5) & 0x07070707u;

    const float4 tmin4 = max(max(max(mad(lox4, idir.x, orig.x), mad(loy4, idir.y, orig.y)), mad(loz4, idir.z, orig.z)), tmin);
    const float4 tmax4 = min(min(min(mad(hix4, idir.x, orig.x), mad(hiy4, idir.y, orig.y)), mad(hiz4, idir.z, orig.z)), tmax);

    uint hitmask = 0;
    [unroll]
    for (uint i = 0; i < 4; i++)
    {
        if (tmin4[i] <= tmax4[i])
        {
            hitmask |= ((childBits4 >> (i * 8)) & 255u) << ((bitIndex4 >> (i * 8)) & 31u);
        }
    }
    return hitmask;
}

// The Hit for the nearest triangle found, primitiveIndex HIT_NONE if none was.
Hit cwbvhMakeHit(float t, float2 barycentrics, uint primitiveIndex)
{
    if (primitiveIndex == HIT_NONE)
    {
        return makeMiss(t);
    }

    // The BVH is built over the whole scene as one instance.
    Hit hit;
    hit.t = t;
    hit.barycentrics = barycentrics;
    hit.primitiveIndex = primitiveIndex;
    hit.instanceIndex = 0;
    return hit;
}

// Finds the nearest triangle hit by the ray within (tmin, tmax), or with anyHit stops at the first
// triangle found. With cullBackFaces, triangles are only hit from the front: the side their
// vertices appear counterclockwise from (the side their (v1 - v0) x (v2 - v0) normal faces), which
// is what DXR and Vulkan raytracing cull for this scene. Pass anyHit and cullBackFaces as literals
// so each use compiles to its own loop.
Hit cwbvhTraverse(float3 origin, float3 direction, float tmin, float tmax, bool anyHit, bool cullBackFaces)
{
    const float3 rD = 1.0f / direction;

    uint stack[CWBVH_STACK_SIZE];
    uint stackPtr = 0;
    uint hitAddr = HIT_NONE;
    float2 uv = float2(0.0f, 0.0f);

    const uint octinv4 = (7 - ((direction.x < 0 ? 4 : 0) | (direction.y < 0 ? 2 : 0) | (direction.z < 0 ? 1 : 0))) * 0x1010101u;
    const float3 rDs = rD * 256.0f; // Per ray, hoisted out of the node loop.

    // A node group is a node's children left to visit: x is the index of the first child node,
    // the top 8 bits of y mark which are left. A triangle group is the same for triangles: x the
    // address of the first, the low 24 bits of y which ones are left. Start at the root as the
    // only child of a virtual node.
    uint2 nodeGroup = uint2(0, 0x80000000u);
    uint2 triangleGroup = uint2(0, 0);
    uint parentNode = 0;

    while (true)
    {
        // Visit the next child in the node group.
        {
            const uint imask = nodeGroup.y;
            const uint childBitIndex = firstbithigh(nodeGroup.y);
            const uint childNodeBaseIndex = nodeGroup.x;
            nodeGroup.y &= ~(1u << childBitIndex);

            // Children left: push the parent with their bits. The parent node gives back the rest.
            if (nodeGroup.y > 0x00FFFFFFu && stackPtr < CWBVH_STACK_SIZE)
            {
                stack[stackPtr++] = (parentNode << 8) | (nodeGroup.y >> 24);
            }

            const uint slotIndex = (childBitIndex - 24) ^ (octinv4 & 255);
            const uint relativeIndex = countbits(imask & ~(0xFFFFFFFFu << slotIndex));
            const uint nodeIndex = childNodeBaseIndex + relativeIndex;
            const uint nodeAddr = nodeIndex * 5;
            const float4 n0 = CWBVHNodes[nodeAddr + 0];
            const float4 n1 = CWBVHNodes[nodeAddr + 1];
            const float4 n2 = CWBVHNodes[nodeAddr + 2];
            const float4 n3 = CWBVHNodes[nodeAddr + 3];
            const float4 n4 = CWBVHNodes[nodeAddr + 4];

            // n0.w packs the three 127-biased quantization exponents plus imask, so each byte is
            // already an IEEE-754 exponent field: (b << 23) is 2^e directly.
            const uint e4 = asuint(n0.w);
            parentNode = nodeIndex;
            nodeGroup.x = asuint(n1.x);
            triangleGroup = uint2(asuint(n1.y), 0);

            const float3 idir = float3(asfloat((e4 & 255) << 23) * rDs.x,
                                       asfloat(((e4 >> 8) & 255) << 23) * rDs.y,
                                       asfloat(((e4 >> 16) & 255) << 23) * rDs.z);
            const float3 orig = (n0.xyz - origin) * rD - idir;

            // Bounds are stored lo/hi per axis. Swapping them for negative directions orders each
            // slab's entry and exit.
            uint hitmask = cwbvhChildHits(asuint(n1.z), octinv4, // First 4 children.
                cwbvhUnpackBounds(asuint(rD.x < 0 ? n3.z : n2.x)), cwbvhUnpackBounds(asuint(rD.x < 0 ? n2.x : n3.z)),
                cwbvhUnpackBounds(asuint(rD.y < 0 ? n4.x : n2.z)), cwbvhUnpackBounds(asuint(rD.y < 0 ? n2.z : n4.x)),
                cwbvhUnpackBounds(asuint(rD.z < 0 ? n4.z : n3.x)), cwbvhUnpackBounds(asuint(rD.z < 0 ? n3.x : n4.z)),
                idir, orig, tmin, tmax);
            hitmask |= cwbvhChildHits(asuint(n1.w), octinv4, // Second 4 children.
                cwbvhUnpackBounds(asuint(rD.x < 0 ? n3.w : n2.y)), cwbvhUnpackBounds(asuint(rD.x < 0 ? n2.y : n3.w)),
                cwbvhUnpackBounds(asuint(rD.y < 0 ? n4.y : n2.w)), cwbvhUnpackBounds(asuint(rD.y < 0 ? n2.w : n4.y)),
                cwbvhUnpackBounds(asuint(rD.z < 0 ? n4.w : n3.y)), cwbvhUnpackBounds(asuint(rD.z < 0 ? n3.y : n4.w)),
                idir, orig, tmin, tmax);

            nodeGroup.y = (hitmask & 0xFF000000u) | (e4 >> 24);
            triangleGroup.y = hitmask & 0x00FFFFFFu;
        }

        // Test the triangles of the hit leaf children: Moeller-Trumbore (iquilezles.org version).
        while (triangleGroup.y != 0)
        {
            const uint triangleIndex = firstbithigh(triangleGroup.y);
            const uint triAddr = triangleGroup.x + triangleIndex * CWBVH_TRIANGLE_STRIDE;
            triangleGroup.y -= 1u << triangleIndex;

            const float3 e1 = CWBVHTriangles[triAddr + 0].xyz; // v2 - v0
            const float3 e2 = CWBVHTriangles[triAddr + 1].xyz; // v1 - v0
            const float4 v0 = CWBVHTriangles[triAddr + 2];     // w: primitive index
            const float3 r = cross(direction, e1);
            const float a = dot(e2, r); // -dot(direction, (v1 - v0) x (v2 - v0)): positive from the front.
            if (cullBackFaces && !(a > 0))
            {
                continue;
            }

            const float f = 1.0f / a;
            const float3 s = origin - v0.xyz;
            const float u = f * dot(s, r);
            const float3 q = cross(s, e2);
            const float v = f * dot(direction, q);
            if (!(u >= 0 && v >= 0 && u + v <= 1))
            {
                continue;
            }

            const float d = f * dot(e1, q);
            if (!(d > tmin && d < tmax))
            {
                continue;
            }

            uv = float2(u, v);
            tmax = d;
            hitAddr = asuint(v0.w);

            if (anyHit)
            {
                return cwbvhMakeHit(tmax, uv, hitAddr);
            }
        }

        // No children left in the group: continue with the most recently pushed one.
        if (nodeGroup.y <= 0x00FFFFFFu)
        {
            if (stackPtr == 0)
            {
                break;
            }

            const uint entry = stack[--stackPtr];
            parentNode = entry >> 8;
            const uint parentAddr = parentNode * 5;
            nodeGroup.x = asuint(CWBVHNodes[parentAddr + 1].x);
            nodeGroup.y = ((entry & 255) << 24) | (asuint(CWBVHNodes[parentAddr].w) >> 24);
        }
    }

    return cwbvhMakeHit(tmax, uv, hitAddr);
}

// Nearest hit along the ray within (tmin, tmax), or a miss (isHit()) with t = tmax.
Hit traceRayCWBVH(float3 origin, float3 direction, float tmin, float tmax, bool cullBackFaces)
{
    return cwbvhTraverse(origin, direction, tmin, tmax, false, cullBackFaces);
}

// Whether anything is hit along the ray within (tmin, tmax), from either side.
bool isOccludedCWBVH(float3 origin, float3 direction, float tmin, float tmax)
{
    return isHit(cwbvhTraverse(origin, direction, tmin, tmax, true, false));
}
