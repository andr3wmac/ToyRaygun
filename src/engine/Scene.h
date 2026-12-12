/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef SCENE_HEADER_GUARD
#define SCENE_HEADER_GUARD

#include <bx/math.h>

#include <cstdint>
#include <string>
#include <vector>

namespace toyraygun
{
    // An object's placement, kept as separate parts rather than a matrix so it can be edited.
    // Rotation is Euler angles in degrees, applied X then Y then Z (bx::mtxRotateXYZ). The matrix is
    // scale, then rotation, then translation.
    struct Transform
    {
        bx::Vec3 position = bx::Vec3(0.0f, 0.0f, 0.0f);
        bx::Vec3 rotation = bx::Vec3(0.0f, 0.0f, 0.0f);
        bx::Vec3 scale = bx::Vec3(1.0f, 1.0f, 1.0f);

        Transform() = default;
        Transform(bx::Vec3 position, bx::Vec3 rotation, bx::Vec3 scale) : position(position), rotation(rotation), scale(scale) {}

        void toMatrix(float* mtxOut) const;
    };

    // Triangle geometry in the mesh's local space. Meshes are shared: any number of objects can use one.
    struct Mesh
    {
        std::string name;
        std::vector<bx::Vec3> positions;
        std::vector<uint32_t> indices;
    };

    struct Material
    {
        std::string name;
        bx::Vec3 albedo = bx::Vec3(0.8f, 0.8f, 0.8f);
    };

    struct SceneObject
    {
        std::string name;
        uint32_t mesh = 0;
        uint32_t material = 0;
        Transform transform;
    };

    // An area light: a 1x1 quad in the XZ plane, centered on the origin and emitting along +Y,
    // placed by its transform (its X and Z scale are the light's size).
    struct SceneLight
    {
        std::string name;
        bx::Vec3 color = bx::Vec3(1.0f, 1.0f, 1.0f);
        Transform transform;
    };

    struct SceneCamera
    {
        bx::Vec3 position = bx::Vec3(0.0f, 1.0f, 3.0f);
        bx::Vec3 lookAt = bx::Vec3(0.0f, 1.0f, 0.0f);
    };

    // The scene as authored: what gets loaded, saved and edited. It holds no GPU data,
    // SceneRenderData::build() turns it into the flat buffers the renderers upload.
    class Scene
    {
        public:
            enum class BuiltinMesh
            {
                Cube,   // Unit cube centered on the origin.
                Plane,  // Unit square in the XZ plane centered on the origin, facing +Y.
            };

            std::vector<Mesh> meshes;
            std::vector<Material> materials;
            std::vector<SceneObject> objects;
            std::vector<SceneLight> lights;
            SceneCamera camera;

            // Replaces the scene with one loaded from a JSON scene file (see runtime/scenes). On failure
            // it prints why and leaves the scene unchanged.
            bool loadFromFile(const std::string& path);
            void clear();

            // Returns the mesh index, adding the mesh the first time it's asked for.
            uint32_t getBuiltinMesh(BuiltinMesh type);

            uint32_t addMaterial(const std::string& name, bx::Vec3 albedo);
            uint32_t addObject(const std::string& name, uint32_t mesh, uint32_t material, const Transform& transform);
            uint32_t addAreaLight(const std::string& name, bx::Vec3 color, const Transform& transform);

            // Lookup by name, returns -1 if there's none.
            int findMesh(const std::string& name) const;
            int findMaterial(const std::string& name) const;
    };
}

#endif // SCENE_HEADER_GUARD
