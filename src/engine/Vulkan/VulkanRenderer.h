/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef VULKAN_RENDERER_HEADER_GUARD
#define VULKAN_RENDERER_HEADER_GUARD

#include "engine/Renderer.h"
#include "engine/Uniforms.h"
#include "engine/Vulkan/VulkanDevice.h"

#include <initializer_list>

namespace toyraygun
{
    class VulkanRenderer : public Renderer
    {
    public:
        VulkanRenderer();

        // Setup
        virtual bool init();
        virtual void destroy();
        virtual void loadScene(Scene* scene);

        // Rendering
        virtual void renderFrame();

        // Capture
        virtual bool readCapture(std::vector<uint8_t>& rgbaOut);

        // Bring-up test pattern: a gradient with a white block in the top left corner. Until the
        // real render passes exist each frame blits this into the render target, which lets the
        // device, frame loop, layout transitions and capture be verified exactly.
        static std::vector<uint8_t> generateTestPattern(uint32_t width, uint32_t height);

    private:
        VulkanDevice m_device;

        // Uniforms
        // One buffer per frame in flight: the CPU writes frame N+1's values while the GPU may
        // still be reading frame N's. Persistently mapped, like D3D12's upload heap constants.
        Uniforms m_uniforms;
        VulkanDevice::Buffer m_uniformBuffers[VulkanDevice::kMaxFramesInFlight];
        bool createUniformBuffers();
        void updateUniforms();

        // Shader modules, created from the SPIR-V that VulkanShader compiled. The raytracing
        // module holds all five raytracing entry points (raygen, hit and miss shaders).
        VkShaderModule m_raytracingModule;
        VkShaderModule m_accumulateModule;
        VkShaderModule m_postProcessingVertexModule;
        VkShaderModule m_postProcessingFragmentModule;
        bool createShaderModules();
        VkShaderModule createShaderModule(const char* shaderName, ShaderFunctionType functionType);

        // Descriptors: what each pass's shaders can access, the counterpart of a D3D12 root
        // signature. Each pass has a set layout (the bindings, matching [[vk::binding]] in the
        // HLSL), a pipeline layout built from it, and one descriptor set per frame in flight
        // because each frame points at its own uniform buffer.
        struct PassLayout
        {
            VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
            VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
            VkDescriptorSet sets[VulkanDevice::kMaxFramesInFlight] = {};
        };
        PassLayout m_raytracingLayout;
        PassLayout m_accumulateLayout;
        PassLayout m_postProcessingLayout;
        VkDescriptorPool m_descriptorPool;
        VkSampler m_postProcessingSampler;

        bool createDescriptors();
        bool createPassLayout(PassLayout& layout, std::initializer_list<VkDescriptorSetLayoutBinding> bindings,
                              std::vector<VkDescriptorPoolSize>& poolSizes, const char* name);
        void destroyPassLayout(PassLayout& layout);
        void writeUniformBufferDescriptors(PassLayout& layout, uint32_t binding);

        // Bring-up test pattern, see generateTestPattern().
        VulkanDevice::Image m_testPattern;
        bool createTestPattern();

        // Capture
        VulkanDevice::Buffer m_captureReadback;
        bool m_captureRecorded;
        bool recordCapture(VkCommandBuffer cmd, VulkanDevice::Image& target);
    };
}

#endif // VULKAN_RENDERER_HEADER_GUARD
