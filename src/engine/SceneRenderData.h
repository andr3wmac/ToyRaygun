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
#include <string>
#include <vector>

#define MATERIAL_DEFAULT  1
#define MATERIAL_EMISSIVE 2

namespace toyraygun
{
    // An image as 8-bit sRGB RGBA, tightly packed with the top row first.
    struct SceneTexture
    {
        std::string path;
        int width = 0;
        int height = 0;
        std::vector<uint8_t> pixels;
    };

    // A Scene flattened into the form the renderers upload: one world space triangle list with
    // per-vertex normals, colors and texture coordinates, a per-triangle material ID and texture,
    // plus the light's shader parameters. Rebuilt from the Scene whenever it changes, the renderers only read it.
    struct SceneRenderData
    {
        std::vector<bx::Vec3> m_vertexBuffer;
        std::vector<uint32_t> m_indexBuffer;
        std::vector<bx::Vec3> m_normalBuffer;
        std::vector<bx::Vec3> m_colorBuffer;
        std::vector<TexCoord> m_texCoordBuffer;
        std::vector<uint32_t> m_materialIDBuffer; // Per triangle.
        std::vector<uint32_t> m_textureIndexBuffer; // Per triangle, index into m_textures.

        // Multiplied with the vertex color. The first is a single white pixel used by everything
        // without a texture, so every triangle has a valid texture to sample.
        // Only the Metal renderer uses textures so far.
        std::vector<SceneTexture> m_textures;

        // The light the shaders sample. The shaders support a single area light.
        AreaLight m_light = {};

        // Replaces the contents with the given scene. Returns false (and prints why) if the scene
        // can't be rendered.
        bool build(const Scene& scene);
        void clear();

        size_t getTriangleCount() const { return m_indexBuffer.size() / 3; }

        private:
            // Returns the index of the texture at this path, loading it the first time it's asked for.
            // If it can't be loaded the result is a white texture.
            uint32_t getTextureIndex(const std::string& path);
    };
}

#endif // SCENE_RENDER_DATA_HEADER_GUARD
