/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef VULKAN_SHADER_HEADER_GUARD
#define VULKAN_SHADER_HEADER_GUARD

#include "engine/DXC/DXCShader.h"

namespace toyraygun
{
    // Compiles the same HLSL used by D3D12 into SPIR-V.
    class VulkanShader : public DXCShader
    {
    protected:
        virtual std::vector<std::wstring> getCompileArguments();

    public:
        virtual bool compile(ShaderType type);
    };
}

#endif // VULKAN_SHADER_HEADER_GUARD
