/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "Scene.h"
#include "ObjLoader.h"
using namespace toyraygun;

#include <nlohmann/json.hpp>

#include <cctype>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>

static const char* kBuiltinCubeName = "builtin:cube";
static const char* kBuiltinPlaneName = "builtin:plane";

void Transform::toMatrix(float* mtxOut) const
{
    bx::mtxSRT(mtxOut,
        scale.x, scale.y, scale.z,
        bx::toRad(rotation.x), bx::toRad(rotation.y), bx::toRad(rotation.z),
        position.x, position.y, position.z);
}

int Mesh::findMaterialSlot(const std::string& slotName) const
{
    for (size_t i = 0; i < materials.size(); ++i)
    {
        if (materials[i].name == slotName)
        {
            return (int)i;
        }
    }
    return -1;
}

// One submesh and a default material covering the whole mesh.
static void setSingleMaterial(Mesh& mesh)
{
    Submesh submesh;
    submesh.indexCount = (uint32_t)mesh.indices.size();
    mesh.submeshes = { submesh };

    Material material;
    material.name = "Default";
    mesh.materials = { material };
}

static Mesh createCubeMesh()
{
    Mesh mesh;
    mesh.name = kBuiltinCubeName;

    const bx::Vec3 corners[] = {
        bx::Vec3(-0.5f, -0.5f, -0.5f),
        bx::Vec3( 0.5f, -0.5f, -0.5f),
        bx::Vec3(-0.5f,  0.5f, -0.5f),
        bx::Vec3( 0.5f,  0.5f, -0.5f),
        bx::Vec3(-0.5f, -0.5f,  0.5f),
        bx::Vec3( 0.5f, -0.5f,  0.5f),
        bx::Vec3(-0.5f,  0.5f,  0.5f),
        bx::Vec3( 0.5f,  0.5f,  0.5f),
    };

    // Each face has its own four vertices, as the faces sharing a corner need different texture
    // coordinates there. Listed as seen from outside: bottom left, bottom right, top right, top left.
    const int faces[6][4] = {
        { 0, 4, 6, 2 }, // -X
        { 5, 1, 3, 7 }, // +X
        { 0, 1, 5, 4 }, // -Y
        { 6, 7, 3, 2 }, // +Y
        { 1, 0, 2, 3 }, // -Z
        { 4, 5, 7, 6 }, // +Z
    };

    for (const int (&face)[4] : faces)
    {
        const uint32_t first = (uint32_t)mesh.positions.size();
        for (int corner : face)
        {
            mesh.positions.push_back(corners[corner]);
        }
        mesh.texCoords.insert(mesh.texCoords.end(), { { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 0.0f, 0.0f } });
        mesh.indices.insert(mesh.indices.end(), { first, first + 1, first + 2, first, first + 2, first + 3 });
    }

    setSingleMaterial(mesh);
    return mesh;
}

static Mesh createPlaneMesh()
{
    Mesh mesh;
    mesh.name = kBuiltinPlaneName;
    mesh.positions = {
        bx::Vec3(-0.5f, 0.0f, -0.5f),
        bx::Vec3( 0.5f, 0.0f, -0.5f),
        bx::Vec3( 0.5f, 0.0f,  0.5f),
        bx::Vec3(-0.5f, 0.0f,  0.5f),
    };
    mesh.texCoords = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    mesh.indices = {
        0, 2, 1,
        0, 3, 2,
    };
    setSingleMaterial(mesh);
    return mesh;
}

uint32_t Scene::getBuiltinMesh(BuiltinMesh type)
{
    const char* name = (type == BuiltinMesh::Cube) ? kBuiltinCubeName : kBuiltinPlaneName;
    int existing = findMesh(name);
    if (existing >= 0)
    {
        return (uint32_t)existing;
    }

    meshes.push_back(type == BuiltinMesh::Cube ? createCubeMesh() : createPlaneMesh());
    return (uint32_t)(meshes.size() - 1);
}

int Scene::loadMesh(const std::string& path, std::string& errorOut)
{
    const int existing = findMesh(path);
    if (existing >= 0)
    {
        return existing;
    }

    std::string extension = path.size() >= 4 ? path.substr(path.size() - 4) : std::string();
    for (char& c : extension)
    {
        c = (char)std::tolower((unsigned char)c);
    }
    if (extension != ".obj")
    {
        errorOut = "unsupported mesh type (use a .obj file, builtin:cube or builtin:plane)";
        return -1;
    }

    Mesh mesh;
    if (!loadObjMesh(path, mesh, errorOut))
    {
        return -1;
    }

    meshes.push_back(std::move(mesh));
    return (int)(meshes.size() - 1);
}

uint32_t Scene::addMaterial(const std::string& name, bx::Vec3 albedo)
{
    Material material;
    material.name = name;
    material.albedo = albedo;
    materials.push_back(material);
    return (uint32_t)(materials.size() - 1);
}

uint32_t Scene::addObject(const std::string& name, uint32_t mesh, int material, const Transform& transform)
{
    SceneObject object;
    object.name = name;
    object.mesh = mesh;
    object.material = material;
    object.transform = transform;
    objects.push_back(object);
    return (uint32_t)(objects.size() - 1);
}

uint32_t Scene::addAreaLight(const std::string& name, bx::Vec3 color, const Transform& transform)
{
    SceneLight light;
    light.name = name;
    light.color = color;
    light.transform = transform;
    lights.push_back(light);
    return (uint32_t)(lights.size() - 1);
}

int Scene::findMesh(const std::string& name) const
{
    for (size_t i = 0; i < meshes.size(); ++i)
    {
        if (meshes[i].name == name)
        {
            return (int)i;
        }
    }
    return -1;
}

int Scene::findMaterial(const std::string& name) const
{
    for (size_t i = 0; i < materials.size(); ++i)
    {
        if (materials[i].name == name)
        {
            return (int)i;
        }
    }
    return -1;
}

const Material& Scene::resolveMaterial(const SceneObject& object, uint32_t slot) const
{
    for (const MaterialOverride& materialOverride : object.materialOverrides)
    {
        if (materialOverride.slot == slot)
        {
            return materials[materialOverride.material];
        }
    }
    return (object.material >= 0) ? materials[(size_t)object.material] : meshes[object.mesh].materials[slot];
}

void Scene::clear()
{
    *this = Scene();
}

// Scene file loading. Errors are thrown as std::runtime_error naming where in the file they are
// (e.g. "objects[2].position") and caught in loadFromFile().
namespace
{
    using json = nlohmann::json;

    const int kSceneFileVersion = 1;

    std::runtime_error loadError(const std::string& where, const std::string& message)
    {
        return std::runtime_error(where + ": " + message);
    }

    const json& requireField(const json& object, const char* key, const std::string& where)
    {
        auto it = object.find(key);
        if (it == object.end())
        {
            throw loadError(where, std::string("missing \"") + key + "\"");
        }
        return *it;
    }

    std::string readString(const json& value, const std::string& where)
    {
        if (!value.is_string())
        {
            throw loadError(where, "expected a string");
        }
        return value.get<std::string>();
    }

    bx::Vec3 readVec3(const json& value, const std::string& where)
    {
        if (!value.is_array() || value.size() != 3 || !value[0].is_number() || !value[1].is_number() || !value[2].is_number())
        {
            throw loadError(where, "expected an array of 3 numbers");
        }
        return bx::Vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
    }

    bx::Vec3 readOptionalVec3(const json& object, const char* key, bx::Vec3 defaultValue, const std::string& where)
    {
        auto it = object.find(key);
        return (it == object.end()) ? defaultValue : readVec3(*it, where + "." + key);
    }

    const json& readArray(const json& root, const char* key)
    {
        static const json empty = json::array();
        auto it = root.find(key);
        if (it == root.end())
        {
            return empty;
        }
        if (!it->is_array())
        {
            throw loadError(key, "expected an array");
        }
        return *it;
    }

    void requireObject(const json& value, const std::string& where)
    {
        if (!value.is_object())
        {
            throw loadError(where, "expected an object");
        }
    }

    // Unknown keys are most likely typos ("postion"), which would otherwise silently fall back to defaults.
    void warnUnknownKeys(const json& object, std::initializer_list<const char*> known, const std::string& where)
    {
        for (auto it = object.begin(); it != object.end(); ++it)
        {
            bool isKnown = false;
            for (const char* key : known)
            {
                isKnown |= (it.key() == key);
            }
            if (!isKnown)
            {
                std::cerr << "Warning: " << where << ": unknown key \"" << it.key() << "\" ignored." << std::endl;
            }
        }
    }

    Transform readTransform(const json& object, const std::string& where)
    {
        Transform transform;
        transform.position = readOptionalVec3(object, "position", transform.position, where);
        transform.rotation = readOptionalVec3(object, "rotation", transform.rotation, where);
        transform.scale = readOptionalVec3(object, "scale", transform.scale, where);
        return transform;
    }

    uint32_t readMaterialReference(const Scene& scene, const json& value, const std::string& where)
    {
        const std::string name = readString(value, where);
        const int material = scene.findMaterial(name);
        if (material < 0)
        {
            throw loadError(where, "unknown material \"" + name + "\"");
        }
        return (uint32_t)material;
    }

    void loadScene(Scene& scene, const json& root)
    {
        requireObject(root, "scene");
        warnUnknownKeys(root, { "version", "camera", "materials", "objects", "lights" }, "scene");

        const json& version = requireField(root, "version", "scene");
        if (!version.is_number_integer() || version.get<int>() != kSceneFileVersion)
        {
            throw loadError("version", "unsupported scene file version " + version.dump() + ", expected " + std::to_string(kSceneFileVersion));
        }

        auto camera = root.find("camera");
        if (camera != root.end())
        {
            requireObject(*camera, "camera");
            warnUnknownKeys(*camera, { "position", "lookAt" }, "camera");
            scene.camera.position = readOptionalVec3(*camera, "position", scene.camera.position, "camera");
            scene.camera.lookAt = readOptionalVec3(*camera, "lookAt", scene.camera.lookAt, "camera");
        }

        const json& materials = readArray(root, "materials");
        for (size_t i = 0; i < materials.size(); ++i)
        {
            const std::string where = "materials[" + std::to_string(i) + "]";
            const json& material = materials[i];
            requireObject(material, where);
            warnUnknownKeys(material, { "name", "albedo", "albedoTexture" }, where);

            const std::string name = readString(requireField(material, "name", where), where + ".name");
            if (scene.findMaterial(name) >= 0)
            {
                throw loadError(where, "duplicate material name \"" + name + "\"");
            }

            // With a texture the albedo is a tint, so it defaults to white.
            std::string texture;
            auto textureField = material.find("albedoTexture");
            if (textureField != material.end())
            {
                texture = readString(*textureField, where + ".albedoTexture");
            }
            const bx::Vec3 defaultAlbedo = texture.empty() ? Material().albedo : bx::Vec3(1.0f, 1.0f, 1.0f);

            const uint32_t index = scene.addMaterial(name, readOptionalVec3(material, "albedo", defaultAlbedo, where));
            scene.materials[index].albedoTexture = texture;
        }

        const json& objects = readArray(root, "objects");
        for (size_t i = 0; i < objects.size(); ++i)
        {
            const std::string where = "objects[" + std::to_string(i) + "]";
            const json& object = objects[i];
            requireObject(object, where);
            warnUnknownKeys(object, { "name", "mesh", "material", "materials", "position", "rotation", "scale" }, where);

            const std::string name = readString(requireField(object, "name", where), where + ".name");

            const std::string meshName = readString(requireField(object, "mesh", where), where + ".mesh");
            uint32_t mesh = 0;
            if (meshName == "builtin:cube")
            {
                mesh = scene.getBuiltinMesh(Scene::BuiltinMesh::Cube);
            }
            else if (meshName == "builtin:plane")
            {
                mesh = scene.getBuiltinMesh(Scene::BuiltinMesh::Plane);
            }
            else
            {
                std::string error;
                const int loaded = scene.loadMesh(meshName, error);
                if (loaded < 0)
                {
                    throw loadError(where + ".mesh", "can't load \"" + meshName + "\": " + error);
                }
                mesh = (uint32_t)loaded;
            }

            // "material" replaces every material of the mesh, "materials" single ones by name. Without
            // either, the mesh's own materials are used.
            int material = -1;
            auto materialField = object.find("material");
            if (materialField != object.end())
            {
                material = (int)readMaterialReference(scene, *materialField, where + ".material");
            }

            std::vector<MaterialOverride> overrides;
            auto overridesField = object.find("materials");
            if (overridesField != object.end())
            {
                const std::string overridesWhere = where + ".materials";
                requireObject(*overridesField, overridesWhere);
                for (auto it = overridesField->begin(); it != overridesField->end(); ++it)
                {
                    const int slot = scene.meshes[mesh].findMaterialSlot(it.key());
                    if (slot < 0)
                    {
                        throw loadError(overridesWhere, "\"" + meshName + "\" has no material \"" + it.key() + "\"");
                    }

                    MaterialOverride materialOverride;
                    materialOverride.slot = (uint32_t)slot;
                    materialOverride.material = readMaterialReference(scene, it.value(), overridesWhere + "." + it.key());
                    overrides.push_back(materialOverride);
                }
            }

            const uint32_t index = scene.addObject(name, mesh, material, readTransform(object, where));
            scene.objects[index].materialOverrides = std::move(overrides);
        }

        const json& lights = readArray(root, "lights");
        for (size_t i = 0; i < lights.size(); ++i)
        {
            const std::string where = "lights[" + std::to_string(i) + "]";
            const json& light = lights[i];
            requireObject(light, where);
            warnUnknownKeys(light, { "name", "type", "color", "position", "rotation", "scale" }, where);

            const std::string name = readString(requireField(light, "name", where), where + ".name");
            const std::string type = readString(requireField(light, "type", where), where + ".type");
            if (type != "area")
            {
                throw loadError(where + ".type", "unknown light type \"" + type + "\" (only \"area\" is supported)");
            }

            scene.addAreaLight(name, readOptionalVec3(light, "color", SceneLight().color, where), readTransform(light, where));
        }
    }
}

bool Scene::loadFromFile(const std::string& path)
{
    std::ifstream file(path);
    if (!file)
    {
        std::cerr << "Failed to open scene file " << path << std::endl;
        return false;
    }

    try
    {
        // Comments are allowed, scene files are meant to be edited by hand too.
        const json root = json::parse(file, nullptr, true, true);

        Scene loaded;
        loadScene(loaded, root);
        *this = std::move(loaded);
        return true;
    }
    catch (const std::exception& e)
    {
        std::cerr << "Failed to load scene " << path << ": " << e.what() << std::endl;
        return false;
    }
}
