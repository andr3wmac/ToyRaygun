/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "DXCShader.h"

#include <cstdint>
#include <iostream>

using namespace toyraygun;

DXCRef<IDxcLibrary> DXCShader::s_library;
DXCRef<IDxcCompiler> DXCShader::s_compiler;

DXCShader::DXCShader()
{
    m_compiledBlobs.resize((int)ShaderFunctionType::Count);

    if (!s_library)
    {
        HRESULT hr = DxcCreateInstance(CLSID_DxcLibrary, __uuidof(IDxcLibrary), (void**)s_library.put());
        if (FAILED(hr))
        {
            std::cerr << "Failed to create DXC library instance (HRESULT 0x" << std::hex << (uint32_t)hr << std::dec << ")." << std::endl;
        }
    }

    if (!s_compiler)
    {
        HRESULT hr = DxcCreateInstance(CLSID_DxcCompiler, __uuidof(IDxcCompiler), (void**)s_compiler.put());
        if (FAILED(hr))
        {
            std::cerr << "Failed to create DXC compiler instance (HRESULT 0x" << std::hex << (uint32_t)hr << std::dec << ")." << std::endl;
        }
    }
}

std::vector<std::wstring> DXCShader::getCompileArguments()
{
    return {};
}

static void printBlobText(IDxcBlobEncoding* blob)
{
    if (blob == nullptr || blob->GetBufferSize() == 0)
    {
        return;
    }

    // DXC's messages aren't guaranteed to be null terminated.
    std::string text((const char*)blob->GetBufferPointer(), blob->GetBufferSize());
    while (!text.empty() && (text.back() == '\0' || text.back() == '\n'))
    {
        text.pop_back();
    }

    if (!text.empty())
    {
        std::cerr << text << std::endl;
    }
}

bool DXCShader::compileBlob(ShaderFunctionType slot, const std::wstring& sourceName, const std::wstring& entryPoint, const std::wstring& targetProfile)
{
    std::vector<std::wstring> arguments = getCompileArguments();
    std::vector<LPCWSTR> argumentPtrs;
    for (const std::wstring& argument : arguments)
    {
        argumentPtrs.push_back(argument.c_str());
    }

    DXCRef<IDxcOperationResult> result;
    HRESULT hr = s_compiler->Compile(
        m_sourceBlob.get(),                                     // pSource
        sourceName.c_str(),                                     // pSourceName
        entryPoint.c_str(),                                     // pEntryPoint
        targetProfile.c_str(),                                  // pTargetProfile
        argumentPtrs.empty() ? nullptr : argumentPtrs.data(),   // pArguments
        (UINT32)argumentPtrs.size(),                            // argCount
        nullptr, 0,                                             // pDefines, defineCount
        nullptr,                                                // pIncludeHandler
        result.put());                                          // ppResult

    if (SUCCEEDED(hr))
    {
        result->GetStatus(&hr);
    }

    // The error buffer holds errors on failure and warnings on success.
    if (result)
    {
        DXCRef<IDxcBlobEncoding> messages;
        if (SUCCEEDED(result->GetErrorBuffer(messages.put())))
        {
            printBlobText(messages.get());
        }
    }

    if (FAILED(hr))
    {
        std::cerr << "Shader compilation failed: " << m_sourcePath << std::endl;
        return false;
    }

    result->GetResult(m_compiledBlobs[(int)slot].put());
    return true;
}

bool DXCShader::compile(ShaderType type)
{
    if (!s_library || !s_compiler)
    {
        std::cerr << "DXC is not available, can't compile " << m_sourcePath << std::endl;
        return false;
    }

    std::string sourceString = m_sourceText.str();
    if (sourceString.size() > UINT32_MAX)
    {
        std::cerr << "Shader source exceeds the DXC size limit: " << m_sourcePath << std::endl;
        return false;
    }

    HRESULT hr = s_library->CreateBlobWithEncodingOnHeapCopy(sourceString.c_str(), (UINT32)sourceString.size(), CP_UTF8, m_sourceBlob.put());
    if (FAILED(hr) || !m_sourceBlob)
    {
        std::cerr << "Failed to create shader source blob: " << m_sourcePath << std::endl;
        return false;
    }

    std::wstring sourceName = std::wstring(m_sourcePath.begin(), m_sourcePath.end());

    if (type == ShaderType::Graphics)
    {
        bool result = true;

        std::wstring vertFnName = getFunctionW(ShaderFunctionType::Vertex);
        if (vertFnName != L"")
        {
            result &= compileBlob(ShaderFunctionType::Vertex, sourceName + L"_vert", vertFnName, L"vs_6_0");
        }

        std::wstring fragFnName = getFunctionW(ShaderFunctionType::Fragment);
        if (fragFnName != L"")
        {
            result &= compileBlob(ShaderFunctionType::Fragment, sourceName + L"_frag", fragFnName, L"ps_6_0");
        }

        return result;
    }

    if (type == ShaderType::Compute)
    {
        return compileBlob(ShaderFunctionType::None, sourceName, getFunctionW(ShaderFunctionType::Compute), L"cs_6_3");
    }

    if (type == ShaderType::Raytrace)
    {
        // Libraries export every function, so there's no single entry point.
        return compileBlob(ShaderFunctionType::None, sourceName, L"", L"lib_6_3");
    }

    std::cerr << "Unsupported shader type: " << m_sourcePath << std::endl;
    return false;
}

void* DXCShader::getBufferPointer(ShaderFunctionType type)
{
    IDxcBlob* blob = m_compiledBlobs[(int)type].get();
    if (blob == nullptr)
    {
        std::cerr << "Requested shader blob was never compiled: " << m_sourcePath << std::endl;
        return nullptr;
    }

    return blob->GetBufferPointer();
}

size_t DXCShader::getBufferSize(ShaderFunctionType type)
{
    IDxcBlob* blob = m_compiledBlobs[(int)type].get();
    if (blob == nullptr)
    {
        std::cerr << "Requested shader blob was never compiled: " << m_sourcePath << std::endl;
        return 0;
    }

    return blob->GetBufferSize();
}

void* DXCShader::getCompiledShader(ShaderFunctionType type)
{
    return m_compiledBlobs[(int)type].get();
}
