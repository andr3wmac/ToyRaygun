#include "D3D12Shader.h"
#include <intsafe.h>

ComPtr<IDxcLibrary> D3D12Shader::m_library;
ComPtr<IDxcCompiler> D3D12Shader::m_compiler;

D3D12Shader::D3D12Shader()
{
    m_compiledBlobs.resize((int)ShaderFunctionType::Count);

    if (m_library == nullptr)
    {
        HRESULT hr = DxcCreateInstance(CLSID_DxcLibrary, IID_PPV_ARGS(m_library.GetAddressOf()));
        //if(FAILED(hr)) Handle error...
    }

    if (m_compiler == nullptr)
    {
        HRESULT hr = DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(m_compiler.GetAddressOf()));
        //if(FAILED(hr)) Handle error...
    }
}

bool D3D12Shader::compileBlob(int blobIndex, std::wstring sourceName, std::wstring entryPoint, std::wstring targetProfile)
{
    ComPtr<IDxcOperationResult> result;
    HRESULT hr = m_compiler->Compile(
        m_sourceBlob.Get(),     // pSource
        sourceName.c_str(),     // pSourceName
        entryPoint.c_str(),     // pEntryPoint
        targetProfile.c_str(),  // pTargetProfile
        NULL, 0,                // pArguments, argCount
        NULL, 0,                // pDefines, defineCount
        NULL,                   // pIncludeHandler
        result.GetAddressOf()); // ppResult

    if (SUCCEEDED(hr))
    {
        result->GetStatus(&hr);
    }

    if (FAILED(hr))
    {
        if (result)
        {
            ComPtr<IDxcBlobEncoding> errorsBlob;
            hr = result->GetErrorBuffer(errorsBlob.GetAddressOf());
            if (SUCCEEDED(hr) && errorsBlob)
            {
                OutputDebugString("Shader compilation failed.");
                OutputDebugString((const char*)errorsBlob->GetBufferPointer());
            }
        }

        OutputDebugString("Shader compilation failed.");
        return false;
    }

    result->GetResult(m_compiledBlobs[blobIndex].ReleaseAndGetAddressOf());
    return true;
}

bool D3D12Shader::compile(ShaderType type)
{
    std::string sourceString = m_sourceText.str();
    UINT32 sourceSize;
    if (FAILED(SizeTToUInt32(sourceString.size(), &sourceSize)))
    {
        OutputDebugString("Shader source exceeds the DXC size limit.\n");
        return false;
    }

    HRESULT hr = m_library->CreateBlobWithEncodingOnHeapCopy(sourceString.c_str(), sourceSize,
        CP_UTF8, m_sourceBlob.ReleaseAndGetAddressOf());

    if (FAILED(hr))
    {
        return false;
    }

    if (m_sourceBlob == nullptr)
    {
        OutputDebugString("Shader compilation failed.");
        return false;
    }

    std::wstring sourceName = std::wstring(m_sourcePath.begin(), m_sourcePath.end());
    std::wstring entryPoint = L"";
    std::wstring targetProfile = L"";

    if (type == ShaderType::Graphics)
    {
        bool result = true;

        // Vertex
        std::wstring vertFnName = getFunctionW(ShaderFunctionType::Vertex);
        if (vertFnName != L"")
        {
            entryPoint = vertFnName;
            targetProfile = L"vs_6_0";
            result &= compileBlob((int)ShaderFunctionType::Vertex, sourceName + L"_vert", entryPoint, targetProfile);
        }

        // Fragment
        std::wstring fragFnName = getFunctionW(ShaderFunctionType::Fragment);
        if (fragFnName != L"")
        {
            entryPoint = fragFnName;
            targetProfile = L"ps_6_0";
            result &= compileBlob((int)ShaderFunctionType::Fragment, sourceName + L"_frag", entryPoint, targetProfile);
        }

        return result;
    }

    if (type == ShaderType::Compute)
    {
        entryPoint = getFunctionW(ShaderFunctionType::Compute);
        targetProfile = L"cs_6_3";
    }

    if (type == ShaderType::Raytrace)
    {
        entryPoint = L"";
        targetProfile = L"lib_6_3";
    }

    return compileBlob((int)ShaderFunctionType::None, sourceName, entryPoint, targetProfile);
}

void* D3D12Shader::getBufferPointer(ShaderFunctionType type)
{
    if (!m_compiledBlobs[(int)type])
    {
        OutputDebugString("D3D12 SHADER IS NULL.");
        return nullptr;
    }

    return m_compiledBlobs[(int)type]->GetBufferPointer();
}

size_t D3D12Shader::getBufferSize(ShaderFunctionType type)
{
    if (!m_compiledBlobs[(int)type])
    {
        OutputDebugString("D3D12 SHADER IS NULL.");
        return 0;
    }

    return m_compiledBlobs[(int)type]->GetBufferSize();
}

void* D3D12Shader::getCompiledShader(ShaderFunctionType type)
{
    return m_compiledBlobs[(int)type].Get();
}
