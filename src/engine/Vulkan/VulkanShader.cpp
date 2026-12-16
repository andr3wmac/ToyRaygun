/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "VulkanShader.h"

#include <cstdint>
#include <cstring>
#include <iostream>

using namespace toyraygun;

std::vector<std::wstring> VulkanShader::getCompileArguments()
{
    return {
        // Emit SPIR-V instead of DXIL.
        L"-spirv",

        // The Vulkan backend targets Vulkan 1.3 (SPIR-V 1.6).
        L"-fspv-target-env=vulkan1.3",

        // Lay out buffers the same way D3D12 does so both backends share the C++ structs in
        // Uniforms.h and the vertex format. Without this a struct of three float3s has a
        // 48 byte stride in SPIR-V instead of 36. Requires the scalarBlockLayout device feature.
        L"-fvk-use-dx-layout",

        // Only allow the SPIR-V extensions we actually need. Without this, any shader that declares
        // a RaytracingAccelerationStructure also gets the RayQueryKHR capability (even when it only
        // calls TraceRay), which the spec only allows if the device enables VK_KHR_ray_query.
        // Add to this list if a shader needs another extension, DXC will report which one.
        L"-fspv-extension=SPV_KHR_ray_tracing",
        L"-fspv-extension=SPV_EXT_descriptor_indexing", // Bindless textures. Part of Vulkan 1.2, so there's no device extension to enable.
    };
}

bool VulkanShader::compile(ShaderType type)
{
    if (!DXCShader::compile(type))
    {
        return false;
    }

    // Sanity check that DXC produced SPIR-V for every compiled stage.
    static const uint32_t kSpirvMagic = 0x07230203;
    for (int i = 0; i < (int)ShaderFunctionType::Count; ++i)
    {
        IDxcBlob* blob = m_compiledBlobs[i].get();
        if (blob == nullptr)
        {
            continue;
        }

        uint32_t magic = 0;
        if (blob->GetBufferSize() < sizeof(magic) || (blob->GetBufferSize() % sizeof(uint32_t)) != 0)
        {
            std::cerr << "DXC output is not valid SPIR-V: " << m_sourcePath << std::endl;
            return false;
        }

        memcpy(&magic, blob->GetBufferPointer(), sizeof(magic));
        if (magic != kSpirvMagic)
        {
            std::cerr << "DXC output is not SPIR-V (magic 0x" << std::hex << magic << std::dec << "): " << m_sourcePath << std::endl;
            return false;
        }
    }

    return true;
}
