/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "ObjLoader.h"

#define TINYOBJLOADER_IMPLEMENTATION
#include <tiny_obj_loader.h>

#include <iostream>
#include <unordered_map>

namespace toyraygun
{
    bool loadObjMesh(const std::string& path, Mesh& meshOut, std::string& errorOut)
    {
        tinyobj::ObjReaderConfig config;
        config.triangulate = true;
        config.vertex_color = false;

        tinyobj::ObjReader reader;
        const bool parsed = reader.ParseFromFile(path, config);
        if (!reader.Warning().empty())
        {
            std::cerr << "Warning: " << path << ": " << reader.Warning() << std::endl;
        }
        if (!parsed)
        {
            errorOut = reader.Error().empty() ? "failed to parse the file" : reader.Error();
            return false;
        }

        const tinyobj::attrib_t& attrib = reader.GetAttrib();
        const std::vector<tinyobj::material_t>& objMaterials = reader.GetMaterials();
        const size_t positionCount = attrib.vertices.size() / 3;
        const size_t normalCount = attrib.normals.size() / 3;

        Mesh mesh;
        mesh.name = path;

        // Triangles collected per .mtl material. The last entry is for faces without one.
        std::vector<std::vector<uint32_t>> materialIndices(objMaterials.size() + 1);

        // OBJ indexes positions and normals separately, a mesh vertex is a unique pair of the two.
        std::unordered_map<uint64_t, uint32_t> vertexLookup;
        vertexLookup.reserve(positionCount);

        for (const tinyobj::shape_t& shape : reader.GetShapes())
        {
            const tinyobj::mesh_t& objMesh = shape.mesh;
            for (size_t face = 0; face * 3 + 2 < objMesh.indices.size(); ++face)
            {
                const int materialID = objMesh.material_ids[face];
                const bool hasMaterial = materialID >= 0 && (size_t)materialID < objMaterials.size();
                std::vector<uint32_t>& indices = materialIndices[hasMaterial ? (size_t)materialID : objMaterials.size()];

                for (size_t corner = 0; corner < 3; ++corner)
                {
                    const tinyobj::index_t& index = objMesh.indices[face * 3 + corner];
                    if (index.vertex_index < 0 || (size_t)index.vertex_index >= positionCount)
                    {
                        errorOut = "a face has an out of range vertex index";
                        return false;
                    }

                    const bool hasNormal = index.normal_index >= 0 && (size_t)index.normal_index < normalCount;
                    const uint32_t normalKey = hasNormal ? (uint32_t)index.normal_index + 1 : 0;
                    const uint64_t key = ((uint64_t)index.vertex_index << 32) | normalKey;

                    const auto inserted = vertexLookup.try_emplace(key, (uint32_t)mesh.positions.size());
                    if (inserted.second)
                    {
                        const tinyobj::real_t* p = &attrib.vertices[(size_t)index.vertex_index * 3];
                        mesh.positions.push_back(bx::Vec3(p[0], p[1], p[2]));

                        // A zero normal means there's none, see Mesh::normals.
                        bx::Vec3 normal(0.0f, 0.0f, 0.0f);
                        if (hasNormal)
                        {
                            const tinyobj::real_t* n = &attrib.normals[(size_t)index.normal_index * 3];
                            normal = bx::Vec3(n[0], n[1], n[2]);
                        }
                        mesh.normals.push_back(normal);
                    }
                    indices.push_back(inserted.first->second);
                }
            }
        }

        for (size_t i = 0; i < materialIndices.size(); ++i)
        {
            if (materialIndices[i].empty())
            {
                continue;
            }

            Material material;
            if (i < objMaterials.size())
            {
                const tinyobj::material_t& objMaterial = objMaterials[i];
                material.name = objMaterial.name;
                material.albedo = bx::Vec3(objMaterial.diffuse[0], objMaterial.diffuse[1], objMaterial.diffuse[2]);
                material.emission = bx::Vec3(objMaterial.emission[0], objMaterial.emission[1], objMaterial.emission[2]);
            }

            Submesh submesh;
            submesh.firstIndex = (uint32_t)mesh.indices.size();
            submesh.indexCount = (uint32_t)materialIndices[i].size();
            submesh.materialSlot = (uint32_t)mesh.materials.size();

            mesh.indices.insert(mesh.indices.end(), materialIndices[i].begin(), materialIndices[i].end());
            mesh.submeshes.push_back(submesh);
            mesh.materials.push_back(material);
        }

        if (mesh.indices.empty())
        {
            errorOut = "the file has no faces";
            return false;
        }

        meshOut = std::move(mesh);
        return true;
    }
}
