/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef OBJ_LOADER_HEADER_GUARD
#define OBJ_LOADER_HEADER_GUARD

#include "engine/Scene.h"

#include <string>

namespace toyraygun
{
    // Loads a Wavefront .obj and the .mtl files it references (looked up next to the .obj). All of the
    // file's objects and groups are merged into one mesh with a submesh per material.
    // Returns false and sets errorOut if it can't be loaded.
    bool loadObjMesh(const std::string& path, Mesh& meshOut, std::string& errorOut);
}

#endif // OBJ_LOADER_HEADER_GUARD
