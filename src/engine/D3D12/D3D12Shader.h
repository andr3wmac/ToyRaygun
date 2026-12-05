#pragma once

#include "engine/DXC/DXCShader.h"

using namespace toyraygun;

// D3D12 consumes DXC's default output (DXIL).
class D3D12Shader : public toyraygun::DXCShader
{
protected:
    virtual std::vector<std::wstring> getCompileArguments()
    {
        return {
            // The shaders carry [[vk::binding]] annotations for Vulkan, which DXIL compiles ignore.
            L"-Wno-ignored-attributes",
        };
    }
};
