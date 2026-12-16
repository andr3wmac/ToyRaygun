/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef CWBVH_HEADER_GUARD
#define CWBVH_HEADER_GUARD

#include <cstdint>
#include <vector>

namespace toyraygun
{
    struct SceneRenderData;

    // A compressed wide BVH (CWBVH: 8 children per node with quantized bounds, Ylitie et al. 2017)
    // over the scene's triangles, built on the CPU by TinyBVH for the software raytracing path.
    // Both arrays are uploaded as they are and read by TraverseCWBVH.hlsl, the HLSL port of
    // TinyBVH's GPU traversal kernel. The BVH lives only in these arrays, so it's independent of
    // the graphics API and the same data works for every backend.
    class CWBVH
    {
        public:
            struct Float4
            {
                float x, y, z, w;
            };

            // Nodes: 5 float4s each. Node 0 is the root.
            std::vector<Float4> nodes;

            // Triangles in leaf order, 3 float4s each: v2 - v0, v1 - v0, v0. v0.w holds the
            // triangle's index in the scene (the bits of a uint), the same index as
            // PrimitiveIndex() in the hardware raytracing shaders.
            std::vector<Float4> triangles;

            // Builds from the scene's indexed triangles. Returns false if the scene has none.
            bool build(const SceneRenderData& scene);
    };
}

#endif // CWBVH_HEADER_GUARD
