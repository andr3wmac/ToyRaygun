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

    struct TexCoord
    {
        float u = 0.0f;
        float v = 0.0f;
    };

    struct Material
    {
        std::string name;
        bx::Vec3 albedo = bx::Vec3(0.8f, 0.8f, 0.8f);

        // Path of an sRGB image that's multiplied with albedo, relative to the runtime folder. Empty for none.
        std::string albedoTexture;

        // Imported from mesh files, but not rendered yet: the shaders only support light from the
        // scene's area light. Surfaces with an emissive material are left out of the render.
        bx::Vec3 emission = bx::Vec3(0.0f, 0.0f, 0.0f);

        bool isEmissive() const { return emission.x > 0.0f || emission.y > 0.0f || emission.z > 0.0f; }
    };

    // The part of a mesh that uses one material: a range of the mesh's indices and the material slot
    // (index into Mesh::materials) it's drawn with.
    struct Submesh
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        uint32_t materialSlot = 0;
    };

    // Triangle geometry in the mesh's local space. Meshes are shared: any number of objects can use one.
    struct Mesh
    {
        std::string name; // The file's path, or "builtin:..."
        std::vector<bx::Vec3> positions;

        // Per vertex. Empty, or zero for a vertex, means there's none and the face normal is used.
        std::vector<bx::Vec3> normals;

        // Per vertex, empty if the mesh has none. (0, 0) is the top left corner of the image.
        std::vector<TexCoord> texCoords;

        std::vector<uint32_t> indices;
        std::vector<Submesh> submeshes;

        // The mesh's own materials, one per slot. Objects can replace them.
        std::vector<Material> materials;

        // Returns the material slot with this name, -1 if there's none.
        int findMaterialSlot(const std::string& slotName) const;
    };

    // Replaces one of a mesh's material slots with a scene material.
    struct MaterialOverride
    {
        uint32_t slot = 0;     // Index into Mesh::materials.
        uint32_t material = 0; // Index into Scene::materials.
    };

    struct SceneObject
    {
        std::string name;
        uint32_t mesh = 0;
        Transform transform;

        // Index into Scene::materials, used for the whole mesh. -1 uses the mesh's own materials.
        int material = -1;

        // Replacements for single slots, these take priority over material.
        std::vector<MaterialOverride> materialOverrides;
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

            // Returns the index of the mesh loaded from this file, loading it the first time it's asked
            // for. Only .obj is supported. Returns -1 and sets errorOut on failure.
            int loadMesh(const std::string& path, std::string& errorOut);

            uint32_t addMaterial(const std::string& name, bx::Vec3 albedo);
            uint32_t addObject(const std::string& name, uint32_t mesh, int material, const Transform& transform);
            uint32_t addAreaLight(const std::string& name, bx::Vec3 color, const Transform& transform);

            // Lookup by name, returns -1 if there's none.
            int findMesh(const std::string& name) const;
            int findMaterial(const std::string& name) const;

            // The material an object's slot ends up with after its overrides.
            const Material& resolveMaterial(const SceneObject& object, uint32_t slot) const;
    };
}

#endif // SCENE_HEADER_GUARD
