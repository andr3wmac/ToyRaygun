/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef WAVEFRONT_HEADER_GUARD
#define WAVEFRONT_HEADER_GUARD

#include <cstdint>

namespace toyraygun
{
    // The software raytracing kernels, a wavefront path tracer (see the overview in
    // runtime/shaders/hlsl/SoftwareRaytracing/Common.hlsl). Each kernel is its own shader with one
    // compute entry point, all sharing the same bindings.
    enum class WavefrontKernel
    {
        Generate,
        Extend,
        Shade,
        Connect,
        Count
    };

    struct WavefrontKernelInfo
    {
        const char* shaderName; // Also how the renderer finds it with getShader().
        const char* entryPoint;
    };

    inline const WavefrontKernelInfo& getWavefrontKernelInfo(WavefrontKernel kernel)
    {
        static const WavefrontKernelInfo kKernels[(int)WavefrontKernel::Count] =
        {
            { "SoftwareRaytracing/Generate", "generate" },
            { "SoftwareRaytracing/Extend",   "extend" },
            { "SoftwareRaytracing/Shade",    "shade" },
            { "SoftwareRaytracing/Connect",  "connect" },
        };
        return kKernels[(int)kernel];
    }

    // Hits per path, as MAX_BOUNCES in the shaders.
    static const uint32_t kWavefrontMaxDepth = 3;

    // The kernels run each frame, in order. Each reads what the one before wrote, so backends put a
    // barrier between them. Shading the last hit makes no shadow rays, so there's no last connect.
    static const WavefrontKernel kWavefrontSchedule[] =
    {
        WavefrontKernel::Generate,
        WavefrontKernel::Extend, WavefrontKernel::Shade, WavefrontKernel::Connect, // 1st hit
        WavefrontKernel::Extend, WavefrontKernel::Shade, WavefrontKernel::Connect, // 2nd hit
        WavefrontKernel::Extend, WavefrontKernel::Shade,                           // 3rd hit
    };
    static_assert(sizeof(kWavefrontSchedule) / sizeof(kWavefrontSchedule[0]) == 1 + kWavefrontMaxDepth * 3 - 1,
                  "The schedule must have an extend and shade per hit, and a connect for all but the last.");

    // Every kernel runs one thread per path (pixel) in groups of this many, as WAVEFRONT_GROUP_SIZE.
    static const uint32_t kWavefrontGroupSize = 64;

    inline uint32_t getWavefrontGroupCount(uint32_t width, uint32_t height)
    {
        return (width * height + kWavefrontGroupSize - 1) / kWavefrontGroupSize;
    }

    // Per path buffers, one element per pixel. Strides match the shaders' structs.
    static const uint32_t kWavefrontPathStride = 48;      // PathState
    static const uint32_t kWavefrontHitStride = 20;       // Hit, runtime/shaders/hlsl/SceneTypes.hlsl
    static const uint32_t kWavefrontShadowRayStride = 32; // ShadowRay
}

#endif // WAVEFRONT_HEADER_GUARD
