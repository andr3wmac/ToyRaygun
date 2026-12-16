/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef VULKAN_RENDERER_HEADER_GUARD
#define VULKAN_RENDERER_HEADER_GUARD

#include "engine/Renderer.h"
#include "engine/SoftwareRT/Wavefront.h"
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
            void uploadScene(const SceneRenderData* scene) override;

            // Rendering
            bool prepareWindowFrame() override;
            virtual void renderFrame();

            // Capture
            virtual bool readCapture(std::vector<uint8_t>& rgbaOut);

            virtual void beginImGuiFrame();

        private:
            VulkanDevice m_device;

            // The pipeline stage that traces rays and so reads the scene and writes the raytracing
            // output: the raytracing pipeline in hardware mode, compute in software mode. Raytracing
            // stages can't be used at all when the device doesn't have the raytracing extensions.
            VkPipelineStageFlags2 getRaytracingStage() const;

            // Uniforms
            // One buffer per frame in flight: the CPU writes frame N+1's values while the GPU may
            // still be reading frame N's. Persistently mapped, like D3D12's upload heap constants.
            Uniforms m_uniforms;
            VulkanDevice::Buffer m_uniformBuffers[VulkanDevice::kMaxFramesInFlight];
            bool createUniformBuffers();
            void updateUniforms();

            // Shader modules, created from the SPIR-V that VulkanShader compiled. The raytracing
            // module holds all five raytracing entry points (raygen, hit and miss shaders). Only one
            // of the raytracing module and the software raytracing (wavefront) modules exists,
            // depending on the mode.
            VkShaderModule m_raytracingModule;
            VkShaderModule m_wavefrontModules[(int)WavefrontKernel::Count];
            VkShaderModule m_accumulateModule;
            VkShaderModule m_postProcessingVertexModule;
            VkShaderModule m_postProcessingFragmentModule;
            bool createShaderModules();
            VkShaderModule createShaderModule(const char* shaderName, ShaderFunctionType functionType);

            // Descriptors: what each pass's shaders can access, the counterpart of a D3D12 root signature. 
            // The raytracing layout only exists in hardware mode and the software raytracing layout only in software
            // mode, writes to a layout that doesn't exist are skipped.
            // Each pass has a set layout (the bindings, matching [[vk::binding]] in the HLSL), a pipeline layout built 
            // from it, and one descriptor set per frame in flight because each frame points at its own uniform buffer.
            struct PassLayout
            {
                VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
                VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
                VkDescriptorSet sets[VulkanDevice::kMaxFramesInFlight] = {};
            };
            PassLayout m_raytracingLayout;
            PassLayout m_softwareRaytracingLayout;
            PassLayout m_accumulateLayout;
            PassLayout m_postProcessingLayout;
            VkDescriptorPool m_descriptorPool;
            VkSampler m_postProcessingSampler;
            VkSampler m_sceneSampler;

            bool createDescriptors();
            bool createPassLayout(PassLayout& layout, std::initializer_list<VkDescriptorSetLayoutBinding> bindings, std::vector<VkDescriptorPoolSize>& poolSizes, const char* name);
            void destroyPassLayout(PassLayout& layout);
            void writeUniformBufferDescriptors(PassLayout& layout, uint32_t binding);
            void writeImageDescriptors(PassLayout& layout, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout imageLayout);
            void writeImageArrayDescriptors(PassLayout& layout, uint32_t binding, const std::vector<VkDescriptorImageInfo>& images);
            void writeStorageBufferDescriptors(PassLayout& layout, uint32_t binding, VulkanDevice::Buffer& buffer);
            void writeAccelerationStructureDescriptors(PassLayout& layout, uint32_t binding, VkAccelerationStructureKHR accelerationStructure);

            // Output textures, both linear HDR (RGBA32F).
            // Raytracing output: this frame's noisy image. Always in the GENERAL layout (storage image).
            // Accumulate output: the running average of all frames. GENERAL while the accumulate pass
            // writes it, SHADER_READ_ONLY_OPTIMAL while post processing samples it, and between frames.
            VulkanDevice::Image m_raytracingOutput;
            VulkanDevice::Image m_accumulateOutput;
            bool createOutputTextures();
            void destroyRenderTextures();

            // Random texture: per pixel random seeds (R32_UINT) for the raytracing shaders, generated
            // with the same rand() calls as D3D12 so both backends get the same seeds.
            VulkanDevice::Image m_randomTexture;
            bool createRandomTexture();

            // Scene geometry, in GPU local buffers. Index and vertex buffers are read both by the
            // acceleration structure build and by the hit shaders, material IDs only by the shaders.
            VulkanDevice::Buffer m_indexBuffer;
            VulkanDevice::Buffer m_vertexBuffer;
            VulkanDevice::Buffer m_materialIDBuffer;
            uint32_t m_indexCount;
            uint32_t m_vertexCount;
            bool buildGeometry(const SceneRenderData* scene);

            // Bindless textures: the raytracing shaders index the scene's textures as one array. Its
            // descriptors are created before the scene is known, so the array has room for a fixed
            // number of textures: kMaxSceneTextures, or less if the device supports less.
            static constexpr uint32_t kMaxSceneTextures = 1024;
            uint32_t m_maxSceneTextures;
            std::vector<VulkanDevice::Image> m_sceneTextures;
            VulkanDevice::Buffer m_textureIndexBuffer;
            bool createSceneTextures(const SceneRenderData* scene);

            // Acceleration structures: a bottom level (BLAS) holding the scene's triangles and a top
            // level (TLAS) with a single instance of it. In Vulkan they're objects that live inside a
            // buffer, which is where their memory comes from.
            struct AccelerationStructure
            {
                VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
                VulkanDevice::Buffer buffer;
                VkDeviceAddress address = 0; // How instances refer to a BLAS.
            };
            AccelerationStructure m_bottomLevelAS;
            AccelerationStructure m_topLevelAS;
            bool buildAccelerationStructures();
            bool createAccelerationStructure(AccelerationStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name);
            void destroyAccelerationStructure(AccelerationStructure& as);

            // Raytracing: the pipeline holds all five shaders, grouped the same way as D3D12's state
            // object (raygen, two miss shaders, two hit groups). The shader binding table is a GPU
            // buffer of shader group handles that vkCmdTraceRaysKHR picks shaders from, laid out in
            // regions like D3D12's three shader tables.
            VkPipeline m_raytracingPipeline;
            VulkanDevice::Buffer m_shaderBindingTable;
            VkStridedDeviceAddressRegionKHR m_raygenRegion;
            VkStridedDeviceAddressRegionKHR m_missRegion;
            VkStridedDeviceAddressRegionKHR m_hitRegion;
            VkStridedDeviceAddressRegionKHR m_callableRegion; // Unused, stays empty.
            bool createRaytracingPipeline();
            bool createShaderBindingTable();
            void performRaytracing(VkCommandBuffer cmd);

            // Software raytracing: compute passes tracing rays against a CWBVH built on the CPU (see
            // CWBVH.h), the counterpart of the raytracing pipeline when it isn't available. It's a
            // wavefront path tracer (see Wavefront.h): a compute pipeline per kernel, all with the
            // software raytracing layout. The BVH's nodes and triangles are uploaded as they are into
            // two GPU local buffers. The per path buffers hold one element per pixel, so they're
            // recreated with the output textures.
            VulkanDevice::Buffer m_cwbvhNodes;
            VulkanDevice::Buffer m_cwbvhTriangles;
            VulkanDevice::Buffer m_wavefrontPaths;
            VulkanDevice::Buffer m_wavefrontHits;
            VulkanDevice::Buffer m_wavefrontShadowRays;
            VkPipeline m_wavefrontPipelines[(int)WavefrontKernel::Count];
            bool buildSoftwareBVH(const SceneRenderData* scene);
            bool createWavefrontBuffers();
            void destroyWavefrontBuffers();
            bool createWavefrontPipelines();
            void performSoftwareRaytracing(VkCommandBuffer cmd);

            // Accumulate: a compute pass that averages the raytracing output into the accumulate output.
            VkPipeline m_accumulatePipeline;
            bool createAccumulatePipeline();
            void performAccumulate(VkCommandBuffer cmd);

            // Post processing: tonemaps the accumulate output into the render target with a fullscreen triangle.
            VkPipeline m_postProcessingPipeline;
            VulkanDevice::Buffer m_fullscreenTriangle;
            bool createPostProcessingPipeline();
            void performPostProcessing(VkCommandBuffer cmd, VulkanDevice::Image& target);

            // Capture
            VulkanDevice::Buffer m_captureReadback;
            bool m_captureRecorded;
            bool recordCapture(VkCommandBuffer cmd, VulkanDevice::Image& target, VkImageLayout layout, VkPipelineStageFlags2 lastStage, VkAccessFlags2 lastAccess);

            // Dear ImGui. Drawn inside the post processing pass's dynamic rendering scope.
            bool initImGui();
            void shutdownImGui();
            void renderImGui(VkCommandBuffer cmd);
    };
}

#endif // VULKAN_RENDERER_HEADER_GUARD
