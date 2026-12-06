/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "CWBVH.h"
#include "engine/Scene.h"

#include <chrono>
#include <iostream>

// The traversal in TraverseCWBVH.hlsl reads the default triangle format (3 float4s per triangle,
// for Moeller-Trumbore). TinyBVH can store a precomputed 4 float4 format instead, but since 1.9.2
// it doesn't by default as that turned out slower. Defining it here would need the same define in
// the shader.
#ifdef CWBVH_COMPRESSED_TRIS
#error "TraverseCWBVH.hlsl expects the uncompressed CWBVH triangle format."
#endif

// Scalar builds only. TinyBVH's SSE/AVX/NEON paths need the compiler to target AVX2 (which would
// make the executable require a CPU from 2013 or later) and mostly speed up CPU traversal, which
// isn't used here. Without them the Cornell box's BVH (36 triangles) builds in about 0.05 ms.
#define TINYBVH_NO_SIMD
#define TINYBVH_IMPLEMENTATION
#include <tiny_bvh.h>

using namespace toyraygun;

static_assert(sizeof(CWBVH::Float4) == sizeof(tinybvh::bvhvec4), "CWBVH::Float4 must match TinyBVH's bvhvec4.");

bool CWBVH::build(const Scene& scene)
{
    nodes.clear();
    triangles.clear();

    const std::vector<bx::Vec3>& positions = scene.m_vertexBuffer;
    const std::vector<uint32_t>& indices = scene.m_indexBuffer;
    const uint32_t triangleCount = (uint32_t)(indices.size() / 3);
    if (triangleCount == 0)
    {
        std::cerr << "Can't build a BVH for a scene without triangles." << std::endl;
        return false;
    }

    // TinyBVH reads vertices as 16 byte bvhvec4s. The scene's are 12 byte bx::Vec3s: a strided
    // slice over them would read 4 bytes past the end of the last one, so they're copied instead.
    std::vector<tinybvh::bvhvec4> vertices(positions.size());
    for (size_t i = 0; i < positions.size(); ++i)
    {
        vertices[i] = tinybvh::bvhvec4(positions[i].x, positions[i].y, positions[i].z, 0.0f);
    }

    // Indexed build: each triangle keeps its index in the scene, which is what lets the shaders
    // look up its vertices and material.
    const auto start = std::chrono::steady_clock::now();
    tinybvh::BVH8_CWBVH bvh;
    bvh.Build(vertices.data(), indices.data(), triangleCount);
    const std::chrono::duration<double, std::milli> buildTime = std::chrono::steady_clock::now() - start;

    const Float4* nodeData = reinterpret_cast<const Float4*>(bvh.bvh8Data);
    const Float4* triangleData = reinterpret_cast<const Float4*>(bvh.bvh8Tris);
    nodes.assign(nodeData, nodeData + bvh.usedBlocks);
    triangles.assign(triangleData, triangleData + bvh.usedTriBlocks);

    // TinyBVH builds on a process wide thread pool that otherwise stays around until exit. Builds
    // only happen when a renderer is created, so let its threads go.
    tinybvh::tinybvh_shutdown_builtin_pool();

    std::cout << "Built the software raytracing BVH: " << triangleCount << " triangles, " << nodes.size() / 5 << " nodes, "
              << buildTime.count() << " ms." << std::endl;
    return true;
}
