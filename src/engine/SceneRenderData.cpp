/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "SceneRenderData.h"
using namespace toyraygun;

#include <iostream>
#include <limits>

static bx::Vec3 transformPoint(const float* mtx, bx::Vec3 point)
{
    return bx::mul(point, mtx);
}

static bx::Vec3 transformDirection(const float* mtx, bx::Vec3 direction)
{
    return bx::mulXyz0(direction, mtx);
}

// Appends a mesh transformed into world space. Vertices aren't shared between triangles: each
// triangle gets its own three so it can carry a flat face normal.
static bool appendMesh(SceneRenderData& data, const Mesh& mesh, const float* mtx, bx::Vec3 color, uint32_t materialID)
{
    const size_t indexCount = mesh.indices.size() - (mesh.indices.size() % 3);
    constexpr uint64_t maxVertexCount = uint64_t{std::numeric_limits<uint32_t>::max()} + 1;
    if (indexCount > maxVertexCount || data.m_vertexBuffer.size() > maxVertexCount - indexCount)
    {
        std::cerr << "Scene geometry exceeds the 32-bit vertex index limit." << std::endl;
        return false;
    }

    for (size_t i = 0; i < indexCount; i += 3)
    {
        const uint32_t idx[] = { mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] };
        if (idx[0] >= mesh.positions.size() || idx[1] >= mesh.positions.size() || idx[2] >= mesh.positions.size())
        {
            std::cerr << "Mesh '" << mesh.name << "' has an out of range index." << std::endl;
            return false;
        }

        const bx::Vec3 normal = bx::calcNormal(mesh.positions[idx[0]], mesh.positions[idx[1]], mesh.positions[idx[2]]);
        const bx::Vec3 worldNormal = bx::normalize(transformDirection(mtx, normal));

        for (int j = 0; j < 3; ++j)
        {
            data.m_vertexBuffer.push_back(transformPoint(mtx, mesh.positions[idx[j]]));
            data.m_indexBuffer.push_back(static_cast<uint32_t>(data.m_vertexBuffer.size() - 1));
            data.m_normalBuffer.push_back(worldNormal);
            data.m_colorBuffer.push_back(color);
        }

        data.m_materialIDBuffer.push_back(materialID);
    }

    return true;
}

void SceneRenderData::clear()
{
    m_vertexBuffer.clear();
    m_indexBuffer.clear();
    m_normalBuffer.clear();
    m_colorBuffer.clear();
    m_materialIDBuffer.clear();
    m_light = {};
}

bool SceneRenderData::build(const Scene& scene)
{
    clear();

    for (const SceneObject& object : scene.objects)
    {
        if (object.mesh >= scene.meshes.size() || object.material >= scene.materials.size())
        {
            std::cerr << "Object '" << object.name << "' references a missing mesh or material, skipping it." << std::endl;
            continue;
        }

        float mtx[16];
        object.transform.toMatrix(mtx);
        if (!appendMesh(*this, scene.meshes[object.mesh], mtx, scene.materials[object.material].albedo, MATERIAL_DEFAULT))
        {
            return false;
        }
    }

    if (scene.lights.empty())
    {
        std::cerr << "The scene has no lights." << std::endl;
    }
    else
    {
        if (scene.lights.size() > 1)
        {
            std::cerr << "The renderer supports one area light, only '" << scene.lights[0].name << "' is used." << std::endl;
        }

        const SceneLight& light = scene.lights[0];
        float mtx[16];
        light.transform.toMatrix(mtx);

        // The light is drawn as an emissive quad, and the shaders sample the same quad: from its
        // center, out to +-right and +-up (half its size along X and Z), emitting along forward (+Y).
        Mesh quad;
        quad.positions = {
            bx::Vec3(-0.5f, 0.0f, -0.5f),
            bx::Vec3( 0.5f, 0.0f, -0.5f),
            bx::Vec3( 0.5f, 0.0f,  0.5f),
            bx::Vec3(-0.5f, 0.0f,  0.5f),
        };
        quad.indices = { 0, 2, 1, 0, 3, 2 };
        if (!appendMesh(*this, quad, mtx, light.color, MATERIAL_EMISSIVE))
        {
            return false;
        }

        m_light.position.set(transformPoint(mtx, bx::Vec3(0.0f, 0.0f, 0.0f)));
        m_light.forward.set(bx::normalize(transformDirection(mtx, bx::Vec3(0.0f, 1.0f, 0.0f))));
        m_light.right.set(transformDirection(mtx, bx::Vec3(0.5f, 0.0f, 0.0f)));
        m_light.up.set(transformDirection(mtx, bx::Vec3(0.0f, 0.0f, 0.5f)));
        m_light.color.set(light.color);
    }

    if (m_indexBuffer.empty())
    {
        std::cerr << "The scene has no geometry." << std::endl;
        return false;
    }

    return true;
}
