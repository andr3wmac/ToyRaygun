/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef SCENE_RENDER_DATA_HEADER_GUARD
#define SCENE_RENDER_DATA_HEADER_GUARD

#include "engine/Scene.h"
#include "engine/Uniforms.h"

#include <bx/math.h>

#include <cstdint>
#include <vector>

#define MATERIAL_DEFAULT  1
#define MATERIAL_EMISSIVE 2

namespace toyraygun
{
    // A Scene flattened into the form the renderers upload: one world space triangle list with
    // per-vertex normals and colors and a per-triangle material ID, plus the light's shader
    // parameters. Rebuilt from the Scene whenever it changes, the renderers only read it.
    struct SceneRenderData
    {
        std::vector<bx::Vec3> m_vertexBuffer;
        std::vector<uint32_t> m_indexBuffer;
        std::vector<bx::Vec3> m_normalBuffer;
        std::vector<bx::Vec3> m_colorBuffer;
        std::vector<uint32_t> m_materialIDBuffer; // Per triangle.

        // The light the shaders sample. The shaders support a single area light.
        AreaLight m_light = {};

        // Replaces the contents with the given scene. Returns false (and prints why) if the scene
        // can't be rendered.
        bool build(const Scene& scene);
        void clear();

        size_t getTriangleCount() const { return m_indexBuffer.size() / 3; }
    };
}

#endif // SCENE_RENDER_DATA_HEADER_GUARD
