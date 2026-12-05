/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef DXC_SHADER_HEADER_GUARD
#define DXC_SHADER_HEADER_GUARD

#include "engine/Shader.h"

#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif
#include <dxcapi.h>

namespace toyraygun
{
    // Minimal owning reference for DXC's COM-style objects. DXC builds for Linux
    // don't have WRL's ComPtr, so this keeps the shared compile code portable.
    template <typename T>
    class DXCRef
    {
        protected:
            T* m_ptr;

        public:
            DXCRef() : m_ptr(nullptr) {}
            ~DXCRef() { reset(); }

            DXCRef(const DXCRef&) = delete;
            DXCRef& operator=(const DXCRef&) = delete;

            DXCRef(DXCRef&& other) : m_ptr(other.m_ptr) { other.m_ptr = nullptr; }
            DXCRef& operator=(DXCRef&& other)
            {
                if (this != &other)
                {
                    reset();
                    m_ptr = other.m_ptr;
                    other.m_ptr = nullptr;
                }
                return *this;
            }

            void reset()
            {
                if (m_ptr != nullptr)
                {
                    m_ptr->Release();
                    m_ptr = nullptr;
                }
            }

            // Releases the current object and returns the address to receive a new one.
            T** put()
            {
                reset();
                return &m_ptr;
            }

            T* get() const { return m_ptr; }
            T* operator->() const { return m_ptr; }
            explicit operator bool() const { return m_ptr != nullptr; }
    };

    // Compiles HLSL with the DirectX Shader Compiler (DXC). The backend decides what DXC
    // produces through getCompileArguments(), e.g. DXIL for D3D12 or SPIR-V for Vulkan.
    class DXCShader : public Shader
    {
        protected:
            static DXCRef<IDxcLibrary> s_library;
            static DXCRef<IDxcCompiler> s_compiler;

            DXCRef<IDxcBlobEncoding> m_sourceBlob;
            std::vector<DXCRef<IDxcBlob>> m_compiledBlobs;

            // Extra command line arguments passed to DXC for every compile.
            virtual std::vector<std::wstring> getCompileArguments();

            bool compileBlob(ShaderFunctionType slot, const std::wstring& sourceName, const std::wstring& entryPoint, const std::wstring& targetProfile);

        public:
            DXCShader();

            virtual bool compile(ShaderType type);

            virtual void* getBufferPointer(ShaderFunctionType type = ShaderFunctionType::None);
            virtual size_t getBufferSize(ShaderFunctionType type = ShaderFunctionType::None);
            virtual void* getCompiledShader(ShaderFunctionType type = ShaderFunctionType::None);
    };
}

#endif // DXC_SHADER_HEADER_GUARD
