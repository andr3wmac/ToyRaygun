/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef UNIFORMS_HEADER_GUARD
#define UNIFORMS_HEADER_GUARD

#include <cstddef>
#include <bx/math.h>

namespace toyraygun
{
    // CPU-side mirrors of the shader types used in runtime/shaders/common.h.
    //
    // These need to match the GPU layout on every backend:
    //  - HLSL constant buffers (D3D12) pack each float3 and float4x4 into its own 16 byte register here.
    //  - Metal's float3 is 16 bytes with 16 byte alignment.
    //  - Vulkan std140 aligns float3 and float4x4 to 16 bytes.
    // So a float3 occupies 16 bytes and everything is 16 byte aligned.

    struct alignas(16) UniformFloat3
    {
        float x;
        float y;
        float z;

        bx::Vec3 get() const
        {
            return bx::Vec3(x, y, z);
        }

        void set(bx::Vec3 value)
        {
            x = value.x;
            y = value.y;
            z = value.z;
        }
    };

    struct alignas(16) UniformFloat4x4
    {
        // Stored transposed relative to bx. The shaders multiply as mul(vector, matrix) in HLSL
        // and matrix * vector in Metal, both of which expect this layout.
        float data[16];

        void get(float* _mtxOut) const
        {
            for (int i = 0; i < 4; ++i)
            {
                for (int j = 0; j < 4; ++j)
                {
                    // Note the transpose.
                    _mtxOut[(i * 4) + j] = data[(j * 4) + i];
                }
            }
        }

        void set(const float* _mtxIn)
        {
            for (int i = 0; i < 4; ++i)
            {
                for (int j = 0; j < 4; ++j)
                {
                    // Note the transpose.
                    data[(j * 4) + i] = _mtxIn[(i * 4) + j];
                }
            }
        }
    };

    struct Camera
    {
        UniformFloat3 position;
        UniformFloat4x4 invViewProjMtx;
    };

    struct AreaLight
    {
        UniformFloat3 position;
        UniformFloat3 forward;
        UniformFloat3 right;
        UniformFloat3 up;
        UniformFloat3 color;
    };

    struct Uniforms
    {
        unsigned int width;
        unsigned int height;
        unsigned int frameIndex;
        unsigned int sampleCount;
        Camera camera;
        AreaLight light;
    };

    // Layout checks, these offsets must match the shader side.
    static_assert(sizeof(UniformFloat3) == 16, "UniformFloat3 must be 16 bytes.");
    static_assert(sizeof(UniformFloat4x4) == 64, "UniformFloat4x4 must be 64 bytes.");
    static_assert(offsetof(Camera, invViewProjMtx) == 16, "Unexpected Camera layout.");
    static_assert(sizeof(Camera) == 80, "Unexpected Camera size.");
    static_assert(sizeof(AreaLight) == 80, "Unexpected AreaLight size.");
    static_assert(offsetof(Uniforms, camera) == 16, "Unexpected Uniforms layout.");
    static_assert(offsetof(Uniforms, light) == 96, "Unexpected Uniforms layout.");
    static_assert(sizeof(Uniforms) == 176, "Unexpected Uniforms size.");
}

#endif // UNIFORMS_HEADER_GUARD
