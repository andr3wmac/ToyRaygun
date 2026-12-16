/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "SceneRenderData.h"
#include "Texture.h"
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

// Transforms a surface normal. Unlike other directions these need the inverse transpose of the matrix
// to stay perpendicular to the surface under non-uniform scale. The cofactor matrix used here is the
// same up to a factor, the determinant, whose sign matters when the transform mirrors.
static bx::Vec3 transformNormal(const float* mtx, bx::Vec3 normal)
{
    const bx::Vec3 row0(mtx[0], mtx[1], mtx[2]);
    const bx::Vec3 row1(mtx[4], mtx[5], mtx[6]);
    const bx::Vec3 row2(mtx[8], mtx[9], mtx[10]);
    const bx::Vec3 cofactor0 = bx::cross(row1, row2);
    const bx::Vec3 cofactor1 = bx::cross(row2, row0);
    const bx::Vec3 cofactor2 = bx::cross(row0, row1);

    const bx::Vec3 result = bx::add(bx::add(bx::mul(cofactor0, normal.x), bx::mul(cofactor1, normal.y)), bx::mul(cofactor2, normal.z));
    const float determinant = bx::dot(row0, cofactor0);
    return bx::normalize(determinant < 0.0f ? bx::neg(result) : result);
}

// Appends a range of a mesh's triangles transformed into world space. Vertices aren't shared between
// triangles: each triangle gets its own three so it can carry a flat face normal and its own color.
static bool appendTriangles(SceneRenderData& data, const Mesh& mesh, size_t firstIndex, size_t indexCount, const float* mtx, bx::Vec3 color, uint32_t materialID, uint32_t textureIndex)
{
    indexCount -= indexCount % 3;
    if (firstIndex > mesh.indices.size() || indexCount > mesh.indices.size() - firstIndex)
    {
        std::cerr << "Mesh '" << mesh.name << "' has an out of range submesh." << std::endl;
        return false;
    }

    constexpr uint64_t maxVertexCount = uint64_t{std::numeric_limits<uint32_t>::max()} + 1;
    if (indexCount > maxVertexCount || data.m_vertexBuffer.size() > maxVertexCount - indexCount)
    {
        std::cerr << "Scene geometry exceeds the 32-bit vertex index limit." << std::endl;
        return false;
    }

    for (size_t i = firstIndex; i < firstIndex + indexCount; i += 3)
    {
        const uint32_t idx[] = { mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] };
        if (idx[0] >= mesh.positions.size() || idx[1] >= mesh.positions.size() || idx[2] >= mesh.positions.size())
        {
            std::cerr << "Mesh '" << mesh.name << "' has an out of range index." << std::endl;
            return false;
        }

        const bx::Vec3 faceNormal = bx::calcNormal(mesh.positions[idx[0]], mesh.positions[idx[1]], mesh.positions[idx[2]]);

        for (int j = 0; j < 3; ++j)
        {
            bx::Vec3 normal = faceNormal;
            if (idx[j] < mesh.normals.size() && bx::dot(mesh.normals[idx[j]], mesh.normals[idx[j]]) > 0.0f)
            {
                normal = mesh.normals[idx[j]];
            }

            data.m_vertexBuffer.push_back(transformPoint(mtx, mesh.positions[idx[j]]));
            data.m_indexBuffer.push_back(static_cast<uint32_t>(data.m_vertexBuffer.size() - 1));
            data.m_normalBuffer.push_back(transformNormal(mtx, normal));
            data.m_colorBuffer.push_back(color);
            data.m_texCoordBuffer.push_back(idx[j] < mesh.texCoords.size() ? mesh.texCoords[idx[j]] : TexCoord());
        }

        data.m_materialIDBuffer.push_back(materialID);
        data.m_textureIndexBuffer.push_back(textureIndex);
    }

    return true;
}

void SceneRenderData::clear()
{
    m_vertexBuffer.clear();
    m_indexBuffer.clear();
    m_normalBuffer.clear();
    m_colorBuffer.clear();
    m_texCoordBuffer.clear();
    m_materialIDBuffer.clear();
    m_textureIndexBuffer.clear();
    m_textures.clear();
    m_light = {};
}

uint32_t SceneRenderData::getTextureIndex(const std::string& path)
{
    if (path.empty())
    {
        return 0;
    }

    for (size_t i = 0; i < m_textures.size(); ++i)
    {
        if (m_textures[i].path == path)
        {
            return (uint32_t)i;
        }
    }

    // If loading fails this stays white. It's added either way, so a missing file is only tried once.
    SceneTexture texture = m_textures[0];
    texture.path = path;

    Texture image;
    if (image.loadFile(path, 4))
    {
        texture.width = image.getWidth();
        texture.height = image.getHeight();
        texture.pixels.assign(image.getBufferPointer(), image.getBufferPointer() + image.getBufferSize());
        image.destroy();
    }
    else
    {
        std::cerr << "Warning: failed to load texture " << path << std::endl;
    }

    m_textures.push_back(std::move(texture));
    return (uint32_t)(m_textures.size() - 1);
}

bool SceneRenderData::build(const Scene& scene)
{
    clear();

    SceneTexture white;
    white.width = 1;
    white.height = 1;
    white.pixels = { 255, 255, 255, 255 };
    m_textures.push_back(white);

    for (const SceneObject& object : scene.objects)
    {
        if (object.mesh >= scene.meshes.size() || (object.material >= 0 && (size_t)object.material >= scene.materials.size()))
        {
            std::cerr << "Object '" << object.name << "' references a missing mesh or material, skipping it." << std::endl;
            continue;
        }

        float mtx[16];
        object.transform.toMatrix(mtx);

        const Mesh& mesh = scene.meshes[object.mesh];
        for (const Submesh& submesh : mesh.submeshes)
        {
            const Material& material = scene.resolveMaterial(object, submesh.materialSlot);

            // The shaders can't render light from these, and as plain surfaces they'd block the scene's light.
            if (material.isEmissive())
            {
                std::cout << "Skipping emissive material '" << material.name << "' of '" << object.name << "', only the scene's area light is supported." << std::endl;
                continue;
            }

            if (!appendTriangles(*this, mesh, submesh.firstIndex, submesh.indexCount, mtx, material.albedo, MATERIAL_DEFAULT, getTextureIndex(material.albedoTexture)))
            {
                return false;
            }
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
        if (!appendTriangles(*this, quad, 0, quad.indices.size(), mtx, light.color, MATERIAL_EMISSIVE, 0))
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
