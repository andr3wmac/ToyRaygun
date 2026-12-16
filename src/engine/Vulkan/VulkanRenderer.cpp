/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "VulkanRenderer.h"
#include "VulkanUtilities.h"
#include "engine/Engine.h"
#include "engine/SceneRenderData.h"
#include "engine/SoftwareRT/CWBVH.h"
#include "engine/Texture.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace toyraygun;

static VkPipelineRenderingCreateInfo colorAttachmentInfo(const VkFormat& format)
{
    VkPipelineRenderingCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.colorAttachmentCount = 1;
    info.pColorAttachmentFormats = &format;
    return info;
}

VulkanRenderer::VulkanRenderer() :
    m_uniforms{},
    m_raytracingModule(VK_NULL_HANDLE),
    m_wavefrontModules{},
    m_accumulateModule(VK_NULL_HANDLE),
    m_postProcessingVertexModule(VK_NULL_HANDLE),
    m_postProcessingFragmentModule(VK_NULL_HANDLE),
    m_descriptorPool(VK_NULL_HANDLE),
    m_postProcessingSampler(VK_NULL_HANDLE),
    m_sceneSampler(VK_NULL_HANDLE),
    m_indexCount(0),
    m_vertexCount(0),
    m_maxSceneTextures(0),
    m_raytracingPipeline(VK_NULL_HANDLE),
    m_raygenRegion{},
    m_missRegion{},
    m_hitRegion{},
    m_callableRegion{},
    m_wavefrontPipelines{},
    m_accumulatePipeline(VK_NULL_HANDLE),
    m_postProcessingPipeline(VK_NULL_HANDLE),
    m_captureRecorded(false)
{

}

bool VulkanRenderer::init()
{
    Renderer::init();

    // Validation layers in debug builds, mirroring the D3D12 debug layer.
#ifdef _DEBUG
    const bool enableValidation = true;
#else
    const bool enableValidation = false;
#endif

    // The window is null when headless. The raytracing extensions are only enabled in hardware mode, 
    // so software mode runs exactly as it would on a GPU without them.
    SDL_Window* window = Engine::instance()->getWindow();
    const bool requestHardwareRaytracing = (m_raytracingMode == RaytracingMode::Hardware);
    if (!m_device.init(window, (uint32_t)m_width, (uint32_t)m_height, enableValidation, requestHardwareRaytracing))
    {
        return false;
    }

    const VkExtent2D extent = m_device.getRenderTargetExtent();
    setViewportSize((int)extent.width, (int)extent.height);
    m_hardwareRaytracingSupported = m_device.isRaytracingSupported();
    if (requestHardwareRaytracing && !m_device.isRaytracingEnabled())
    {
        std::cout << "The Vulkan device doesn't support hardware raytracing, falling back to software raytracing." << std::endl;
        m_raytracingMode = RaytracingMode::Software;
    }

    if (Engine::instance()->isImGuiEnabled() && !initImGui())
    {
        std::cerr << "Failed to initialize the ImGui Vulkan backend." << std::endl;
        return false;
    }

    return createUniformBuffers()
        && createDescriptors()
        && createOutputTextures()
        && createRandomTexture()
        && (m_raytracingMode == RaytracingMode::Hardware || createWavefrontBuffers());
}

void VulkanRenderer::destroy()
{
    VkDevice device = m_device.getDevice();
    if (device == VK_NULL_HANDLE)
    {
        // init() failed before the device was created, but may have created the instance.
        m_device.destroy();
        return;
    }

    m_device.waitIdle();

    shutdownImGui();

    vkDestroyPipeline(device, m_raytracingPipeline, nullptr);
    for (VkPipeline& pipeline : m_wavefrontPipelines)
    {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    vkDestroyPipeline(device, m_accumulatePipeline, nullptr);
    vkDestroyPipeline(device, m_postProcessingPipeline, nullptr);
    m_raytracingPipeline = VK_NULL_HANDLE;
    m_accumulatePipeline = VK_NULL_HANDLE;
    m_postProcessingPipeline = VK_NULL_HANDLE;
    m_device.destroyBuffer(m_shaderBindingTable);
    m_device.destroyBuffer(m_fullscreenTriangle);

    // Destroying the pool frees every descriptor set allocated from it.
    vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
    m_descriptorPool = VK_NULL_HANDLE;
    destroyPassLayout(m_raytracingLayout);
    destroyPassLayout(m_softwareRaytracingLayout);
    destroyPassLayout(m_accumulateLayout);
    destroyPassLayout(m_postProcessingLayout);
    vkDestroySampler(device, m_postProcessingSampler, nullptr);
    m_postProcessingSampler = VK_NULL_HANDLE;
    vkDestroySampler(device, m_sceneSampler, nullptr);
    m_sceneSampler = VK_NULL_HANDLE;

    for (VkShaderModule* module : { &m_raytracingModule, &m_accumulateModule, &m_postProcessingVertexModule, &m_postProcessingFragmentModule })
    {
        vkDestroyShaderModule(device, *module, nullptr);
        *module = VK_NULL_HANDLE;
    }
    for (VkShaderModule& module : m_wavefrontModules)
    {
        vkDestroyShaderModule(device, module, nullptr);
        module = VK_NULL_HANDLE;
    }

    for (VulkanDevice::Buffer& buffer : m_uniformBuffers)
    {
        m_device.destroyBuffer(buffer);
    }

    destroyAccelerationStructure(m_topLevelAS);
    destroyAccelerationStructure(m_bottomLevelAS);
    m_device.destroyBuffer(m_cwbvhNodes);
    m_device.destroyBuffer(m_cwbvhTriangles);
    destroyWavefrontBuffers();
    m_device.destroyBuffer(m_indexBuffer);
    m_device.destroyBuffer(m_vertexBuffer);
    m_device.destroyBuffer(m_materialIDBuffer);
    m_device.destroyBuffer(m_textureIndexBuffer);
    for (VulkanDevice::Image& texture : m_sceneTextures)
    {
        m_device.destroyImage(texture);
    }
    m_sceneTextures.clear();
    destroyRenderTextures();
    m_device.destroyBuffer(m_captureReadback);

    m_device.destroy();
}

void VulkanRenderer::uploadScene(const SceneRenderData* scene)
{
    // Shaders are added to the renderer after init(), so their modules are created here.
    // Not recoverable either way: uploadScene() can't report failure, and without these nothing renders.
    if (!createShaderModules() || !createAccumulatePipeline() || !createPostProcessingPipeline())
    {
        std::cerr << "Failed to create the Vulkan pipelines." << std::endl;
        std::abort();
    }

    if (!buildGeometry(scene) || !createSceneTextures(scene))
    {
        std::cerr << "Failed to load the scene." << std::endl;
        std::abort();
    }

    if (m_raytracingMode == RaytracingMode::Hardware)
    {
        if (!buildAccelerationStructures() || !createRaytracingPipeline() || !createShaderBindingTable())
        {
            std::cerr << "Failed to create the Vulkan raytracing pipeline." << std::endl;
            std::abort();
        }
    }
    else
    {
        if (!buildSoftwareBVH(scene) || !createWavefrontPipelines())
        {
            std::cerr << "Failed to create the Vulkan software raytracing pipeline." << std::endl;
            std::abort();
        }
    }
}

VkPipelineStageFlags2 VulkanRenderer::getRaytracingStage() const
{
    return (m_raytracingMode == RaytracingMode::Hardware) ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
}

// ---------------------------------------------------------------------------------------------
// Uniforms
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createUniformBuffers()
{
    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        // Host visible and persistently mapped. SEQUENTIAL_WRITE tells VMA we only ever write it
        // front to back with memcpy, so it can pick write-combined (and possibly GPU local) memory.
        std::string name = "Uniforms " + std::to_string(i);
        if (!m_device.createBuffer(m_uniformBuffers[i], sizeof(Uniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, name.c_str()))
        {
            return false;
        }
    }

    return true;
}

// Called after beginFrame(): the frame slot's fence has been waited on, so the GPU is no longer
// reading this slot's uniform buffer and it's safe to overwrite.
void VulkanRenderer::updateUniforms()
{
    fillUniforms(m_uniforms);

    VulkanDevice::Buffer& buffer = m_uniformBuffers[m_device.getFrameSlot()];
    memcpy(buffer.mappedData, &m_uniforms, sizeof(Uniforms));

    // Only does anything if the memory isn't host coherent. No barrier is needed for the GPU to
    // see the write: submitting the command buffer makes earlier host writes visible to it.
    vmaFlushAllocation(m_device.getAllocator(), buffer.allocation, 0, VK_WHOLE_SIZE);
}

// ---------------------------------------------------------------------------------------------
// Shader modules
// ---------------------------------------------------------------------------------------------

VkShaderModule VulkanRenderer::createShaderModule(const char* shaderName, ShaderFunctionType functionType)
{
    Shader* shader = getShader(shaderName);
    if (shader == nullptr)
    {
        std::cerr << "Shader '" << shaderName << "' was not added to the renderer." << std::endl;
        return VK_NULL_HANDLE;
    }

    void* code = shader->getBufferPointer(functionType);
    size_t codeSize = shader->getBufferSize(functionType);
    if (code == nullptr || codeSize == 0)
    {
        std::cerr << "Shader '" << shaderName << "' has no compiled SPIR-V." << std::endl;
        return VK_NULL_HANDLE;
    }

    // A shader module is just the SPIR-V. Some validation happens here, but checks against the
    // device's enabled features and against the descriptor layouts only happen once a pipeline
    // combines the module with a layout.
    VkShaderModuleCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = codeSize;
    createInfo.pCode = (const uint32_t*)code;

    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = vkCreateShaderModule(m_device.getDevice(), &createInfo, nullptr, &module);
    if (result != VK_SUCCESS)
    {
        std::cerr << "vkCreateShaderModule failed for '" << shaderName << "': " << vkResultToString(result) << std::endl;
        return VK_NULL_HANDLE;
    }

    m_device.setObjectName(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)module, shaderName);
    return module;
}

bool VulkanRenderer::createShaderModules()
{
    // Compute and raytracing shaders are compiled into a single blob (ShaderFunctionType::None),
    // graphics shaders into one per stage.
    // Only the raytracing shader for the current mode is compiled and added.
    if (m_raytracingMode == RaytracingMode::Hardware)
    {
        m_raytracingModule = createShaderModule("Raytracing", ShaderFunctionType::None);
        if (m_raytracingModule == VK_NULL_HANDLE)
        {
            return false;
        }
    }
    else
    {
        for (int i = 0; i < (int)WavefrontKernel::Count; ++i)
        {
            m_wavefrontModules[i] = createShaderModule(getWavefrontKernelInfo((WavefrontKernel)i).shaderName, ShaderFunctionType::None);
            if (m_wavefrontModules[i] == VK_NULL_HANDLE)
            {
                return false;
            }
        }
    }

    m_accumulateModule = createShaderModule("Accumulate", ShaderFunctionType::None);
    m_postProcessingVertexModule = createShaderModule("PostProcessing", ShaderFunctionType::Vertex);
    m_postProcessingFragmentModule = createShaderModule("PostProcessing", ShaderFunctionType::Fragment);

    return m_accumulateModule != VK_NULL_HANDLE
        && m_postProcessingVertexModule != VK_NULL_HANDLE
        && m_postProcessingFragmentModule != VK_NULL_HANDLE;
}

// ---------------------------------------------------------------------------------------------
// Descriptors
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createPassLayout(PassLayout& layout, std::initializer_list<VkDescriptorSetLayoutBinding> bindings,
                                      std::vector<VkDescriptorPoolSize>& poolSizes, const char* name)
{
    VkDevice device = m_device.getDevice();

    // Arrays are sized for the most descriptors we support and only filled as far as needed.
    // PARTIALLY_BOUND allows leaving the rest unwritten, as long as no shader accesses them.
    std::vector<VkDescriptorBindingFlags> bindingFlags;
    for (const VkDescriptorSetLayoutBinding& binding : bindings)
    {
        bindingFlags.push_back(binding.descriptorCount > 1 ? VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT : 0);
    }

    VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlagsInfo = {};
    bindingFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    bindingFlagsInfo.bindingCount = (uint32_t)bindingFlags.size();
    bindingFlagsInfo.pBindingFlags = bindingFlags.data();

    VkDescriptorSetLayoutCreateInfo setLayoutInfo = {};
    setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setLayoutInfo.pNext = &bindingFlagsInfo;
    setLayoutInfo.bindingCount = (uint32_t)bindings.size();
    setLayoutInfo.pBindings = bindings.begin();
    VK_CHECK(vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &layout.setLayout));
    m_device.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, (uint64_t)layout.setLayout, name);

    // A pipeline layout is the full list of set layouts (and push constant ranges) a pipeline uses.
    // Every pass here uses a single set, set 0, matching [[vk::binding(n, 0)]] in the shaders.
    VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &layout.setLayout;
    VK_CHECK(vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &layout.pipelineLayout));
    m_device.setObjectName(VK_OBJECT_TYPE_PIPELINE_LAYOUT, (uint64_t)layout.pipelineLayout, name);

    // Tally what the descriptor pool needs: each binding, once per frame in flight.
    for (const VkDescriptorSetLayoutBinding& binding : bindings)
    {
        auto it = std::find_if(poolSizes.begin(), poolSizes.end(),
            [&](const VkDescriptorPoolSize& size) { return size.type == binding.descriptorType; });
        if (it == poolSizes.end())
        {
            poolSizes.push_back({ binding.descriptorType, 0 });
            it = poolSizes.end() - 1;
        }
        it->descriptorCount += binding.descriptorCount * VulkanDevice::kMaxFramesInFlight;
    }

    return true;
}

void VulkanRenderer::destroyPassLayout(PassLayout& layout)
{
    VkDevice device = m_device.getDevice();
    vkDestroyPipelineLayout(device, layout.pipelineLayout, nullptr);
    vkDestroyDescriptorSetLayout(device, layout.setLayout, nullptr);
    layout = PassLayout();
}

bool VulkanRenderer::createDescriptors()
{
    VkDevice device = m_device.getDevice();

    // Post processing samples the accumulated image with point filtering and a transparent black
    // border, the same as the static sampler in D3D12's root signature. Here it's baked into the
    // set layout as an immutable sampler, so it never has to be written into a descriptor set.
    VkSamplerCreateInfo samplerInfo = {};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &m_postProcessingSampler));
    m_device.setObjectName(VK_OBJECT_TYPE_SAMPLER, (uint64_t)m_postProcessingSampler, "Post processing sampler");

    // The scene's textures are sampled with linear filtering and repeat, also as an immutable sampler.
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &m_sceneSampler));
    m_device.setObjectName(VK_OBJECT_TYPE_SAMPLER, (uint64_t)m_sceneSampler, "Scene sampler");

    // Desktop GPUs support far more sampled images than we ask for, but the spec only guarantees 16.
    // Resources of every type count towards the per stage limit, 16 leaves room for the other bindings.
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(m_device.getPhysicalDevice(), &properties);
    m_maxSceneTextures = std::min({ kMaxSceneTextures, properties.limits.maxPerStageDescriptorSampledImages,
        properties.limits.maxDescriptorSetSampledImages, properties.limits.maxPerStageResources - 16 });

    // Set layouts, one binding per resource in each shader. The binding numbers must match the
    // [[vk::binding(n, 0)]] annotations, and validation checks them against the SPIR-V when the
    // pipelines are created. HLSL to Vulkan descriptor types:
    //   RaytracingAccelerationStructure          -> ACCELERATION_STRUCTURE_KHR
    //   RWTexture2D                              -> STORAGE_IMAGE
    //   Texture2D                                -> SAMPLED_IMAGE
    //   SamplerState                             -> SAMPLER
    //   StructuredBuffer / ByteAddressBuffer     -> STORAGE_BUFFER (read only in the shader)
    //   ConstantBuffer                           -> UNIFORM_BUFFER
    const VkShaderStageFlags raytracingStages = VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR;
    std::vector<VkDescriptorPoolSize> poolSizes;

    const bool hardwareRaytracing = (m_raytracingMode == RaytracingMode::Hardware);
    bool layoutsCreated =
        (!hardwareRaytracing || createPassLayout(m_raytracingLayout, {
            { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, raytracingStages, nullptr }, // Scene
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, raytracingStages, nullptr }, // RenderTarget
            { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, raytracingStages, nullptr }, // RandomTexture
            { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // Indices
            { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // Vertices
            { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // MaterialIDs
            { 6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,             1, raytracingStages, nullptr }, // uniforms
            { 7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // TextureIndices
            { 8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, m_maxSceneTextures, raytracingStages, nullptr }, // SceneTextures
            { 9, VK_DESCRIPTOR_TYPE_SAMPLER,                    1, raytracingStages, &m_sceneSampler }, // SceneSampler
        }, poolSizes, "Raytracing"))
        && (hardwareRaytracing || createPassLayout(m_softwareRaytracingLayout, {
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // RenderTarget
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // RandomTexture
            { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // Indices
            { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // Vertices
            { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // MaterialIDs
            { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // CWBVHNodes
            { 6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // CWBVHTriangles
            { 7, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // uniforms
            { 8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // Paths
            { 9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // Hits
            { 10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // ShadowRays
            { 11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // TextureIndices
            { 12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, m_maxSceneTextures, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // SceneTextures
            { 13, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &m_sceneSampler }, // SceneSampler
        }, poolSizes, "Software raytracing"))
        && createPassLayout(m_accumulateLayout, {
            { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // InputTexture
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // AccumulateTexture
            { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }, // uniforms
        }, poolSizes, "Accumulate")
        && createPassLayout(m_postProcessingLayout, {
            { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },                  // g_texture
            { 1, VK_DESCRIPTOR_TYPE_SAMPLER,        1, VK_SHADER_STAGE_FRAGMENT_BIT, &m_postProcessingSampler }, // g_sampler
            { 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }, // g_uniforms
        }, poolSizes, "Post processing");

    if (!layoutsCreated)
    {
        return false;
    }

    // One pool holds every set. It's sized from the layouts above, so it can't drift out of sync.
    // Three passes have sets: one of the two raytracing passes, accumulate and post processing.
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 3 * VulkanDevice::kMaxFramesInFlight;
    poolInfo.poolSizeCount = (uint32_t)poolSizes.size();
    poolInfo.pPoolSizes = poolSizes.data();
    VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool));

    for (PassLayout* layout : { &m_raytracingLayout, &m_softwareRaytracingLayout, &m_accumulateLayout, &m_postProcessingLayout })
    {
        if (layout->setLayout == VK_NULL_HANDLE)
        {
            continue;
        }

        VkDescriptorSetLayout setLayouts[VulkanDevice::kMaxFramesInFlight];
        for (VkDescriptorSetLayout& setLayout : setLayouts)
        {
            setLayout = layout->setLayout;
        }

        VkDescriptorSetAllocateInfo allocateInfo = {};
        allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocateInfo.descriptorPool = m_descriptorPool;
        allocateInfo.descriptorSetCount = VulkanDevice::kMaxFramesInFlight;
        allocateInfo.pSetLayouts = setLayouts;
        VK_CHECK(vkAllocateDescriptorSets(device, &allocateInfo, layout->sets));
    }

    // The uniform buffers exist already. The other bindings are written as their resources are
    // created. Sets have to be fully written before a pipeline that uses them is dispatched.
    writeUniformBufferDescriptors(m_raytracingLayout, 6);
    writeUniformBufferDescriptors(m_softwareRaytracingLayout, 7);
    writeUniformBufferDescriptors(m_accumulateLayout, 2);
    writeUniformBufferDescriptors(m_postProcessingLayout, 2);

    return true;
}

// Points each frame's descriptor set at that frame's uniform buffer.
void VulkanRenderer::writeUniformBufferDescriptors(PassLayout& layout, uint32_t binding)
{
    if (layout.setLayout == VK_NULL_HANDLE)
    {
        return; // The pass doesn't exist in this raytracing mode.
    }

    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        VkDescriptorBufferInfo bufferInfo = {};
        bufferInfo.buffer = m_uniformBuffers[i].buffer;
        bufferInfo.offset = 0;
        bufferInfo.range = sizeof(Uniforms);

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = layout.sets[i];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &bufferInfo;
        vkUpdateDescriptorSets(m_device.getDevice(), 1, &write, 0, nullptr);
    }
}

// Points every frame's descriptor set at the same image. imageLayout is the layout the image will
// be in whenever a shader accesses it through this descriptor.
void VulkanRenderer::writeImageDescriptors(PassLayout& layout, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout imageLayout)
{
    if (layout.setLayout == VK_NULL_HANDLE)
    {
        return; // The pass doesn't exist in this raytracing mode.
    }

    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        VkDescriptorImageInfo imageInfo = {};
        imageInfo.imageView = view;
        imageInfo.imageLayout = imageLayout;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = layout.sets[i];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(m_device.getDevice(), 1, &write, 0, nullptr);
    }
}

// Points the start of an array of sampled images at these images, in every frame's descriptor set.
void VulkanRenderer::writeImageArrayDescriptors(PassLayout& layout, uint32_t binding, const std::vector<VkDescriptorImageInfo>& images)
{
    if (layout.setLayout == VK_NULL_HANDLE)
    {
        return; // The pass doesn't exist in this raytracing mode.
    }

    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = layout.sets[i];
        write.dstBinding = binding;
        write.descriptorCount = (uint32_t)images.size();
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        write.pImageInfo = images.data();
        vkUpdateDescriptorSets(m_device.getDevice(), 1, &write, 0, nullptr);
    }
}

// Points every frame's descriptor set at the same whole buffer, read by the shader as a
// StructuredBuffer or ByteAddressBuffer (both are storage buffers in SPIR-V).
void VulkanRenderer::writeStorageBufferDescriptors(PassLayout& layout, uint32_t binding, VulkanDevice::Buffer& buffer)
{
    if (layout.setLayout == VK_NULL_HANDLE)
    {
        return; // The pass doesn't exist in this raytracing mode.
    }

    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        VkDescriptorBufferInfo bufferInfo = {};
        bufferInfo.buffer = buffer.buffer;
        bufferInfo.offset = 0;
        bufferInfo.range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = layout.sets[i];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfo;
        vkUpdateDescriptorSets(m_device.getDevice(), 1, &write, 0, nullptr);
    }
}

// Acceleration structures don't fit the image or buffer info structs, they're passed in a pNext
// extension struct instead.
void VulkanRenderer::writeAccelerationStructureDescriptors(PassLayout& layout, uint32_t binding, VkAccelerationStructureKHR accelerationStructure)
{
    if (layout.setLayout == VK_NULL_HANDLE)
    {
        return; // The pass doesn't exist in this raytracing mode.
    }

    for (uint32_t i = 0; i < VulkanDevice::kMaxFramesInFlight; ++i)
    {
        VkWriteDescriptorSetAccelerationStructureKHR asInfo = {};
        asInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        asInfo.accelerationStructureCount = 1;
        asInfo.pAccelerationStructures = &accelerationStructure;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.pNext = &asInfo;
        write.dstSet = layout.sets[i];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        vkUpdateDescriptorSets(m_device.getDevice(), 1, &write, 0, nullptr);
    }
}

// ---------------------------------------------------------------------------------------------
// Output textures
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createOutputTextures()
{
    // Same format as D3D12 for both: full float so many frames can be averaged without banding.
    const VkFormat format = VK_FORMAT_R32G32B32A32_SFLOAT;
    const uint32_t width = (uint32_t)m_width;
    const uint32_t height = (uint32_t)m_height;

    // STORAGE: written by raytracing, read by accumulate. TRANSFER_DST: cleared below.
    if (!m_device.createImage(m_raytracingOutput, width, height, format,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "Raytracing output"))
    {
        return false;
    }

    // STORAGE: read and written by accumulate. SAMPLED: read by post processing. TRANSFER_DST: cleared below.
    if (!m_device.createImage(m_accumulateOutput, width, height, format,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "Accumulate output"))
    {
        return false;
    }

    // Start both images at zero, as D3D12 guarantees for committed resources. Vulkan memory starts
    // with whatever was there before, which could even be NaNs. Post processing samples the
    // accumulate output before the first frame overwrites it if that frame is skipped.
    VkCommandBuffer cmd = m_device.beginImmediate();

    // The raytracing output is cleared too, like D3D12's. Both raytracing passes overwrite every
    // pixel each frame, so this only matters if one ever doesn't.
    imageBarrier(cmd, m_raytracingOutput.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    imageBarrier(cmd, m_accumulateOutput.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkClearColorValue zero = { { 0.0f, 0.0f, 0.0f, 0.0f } };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cmd, m_raytracingOutput.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
    vkCmdClearColorImage(cmd, m_accumulateOutput.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);

    // The raytracing output lives in GENERAL for good. Writes by the raytracing pass are ordered after the clear here,
    // reads by accumulate are covered by this as well as by endImmediate() waiting for the GPU.
    imageBarrier(cmd, m_raytracingOutput.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        getRaytracingStage() | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    // Between frames the accumulate output sits in SHADER_READ_ONLY_OPTIMAL, see performAccumulate().
    imageBarrier(cmd, m_accumulateOutput.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    if (!m_device.endImmediate())
    {
        return false;
    }

    // Point the descriptor sets at the images, with the layout each pass sees them in.
    writeImageDescriptors(m_raytracingLayout, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_raytracingOutput.view, VK_IMAGE_LAYOUT_GENERAL);     // RenderTarget
    writeImageDescriptors(m_softwareRaytracingLayout, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_raytracingOutput.view, VK_IMAGE_LAYOUT_GENERAL); // RenderTarget
    writeImageDescriptors(m_accumulateLayout, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_raytracingOutput.view, VK_IMAGE_LAYOUT_GENERAL);     // InputTexture
    writeImageDescriptors(m_accumulateLayout, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_accumulateOutput.view, VK_IMAGE_LAYOUT_GENERAL);     // AccumulateTexture
    writeImageDescriptors(m_postProcessingLayout, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, m_accumulateOutput.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); // g_texture

    return true;
}

void VulkanRenderer::destroyRenderTextures()
{
    m_device.destroyImage(m_raytracingOutput);
    m_device.destroyImage(m_accumulateOutput);
    m_device.destroyImage(m_randomTexture);
}

// ---------------------------------------------------------------------------------------------
// Scene: random texture, geometry, acceleration structures
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createRandomTexture()
{
    // 4 random bytes per pixel, which the shaders read as one 32 bit uint per pixel (D3D12 does
    // the same: an R32_UINT texture filled from the 4 channel byte texture).
    Texture randomTexture = Texture::generateRandomTexture(m_width, m_height, 4);

    // STORAGE: the shaders read it as an RWTexture2D<uint>, same as D3D12's UAV.
    bool result = m_device.createImage(m_randomTexture, (uint32_t)m_width, (uint32_t)m_height, VK_FORMAT_R32_UINT,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "Random texture")
        && m_device.uploadImage(m_randomTexture, randomTexture.getBufferPointer(), randomTexture.getBufferSize(),
            VK_IMAGE_LAYOUT_GENERAL, getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

    randomTexture.destroy();
    if (!result)
    {
        return false;
    }

    writeImageDescriptors(m_raytracingLayout, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_randomTexture.view, VK_IMAGE_LAYOUT_GENERAL); // RandomTexture
    writeImageDescriptors(m_softwareRaytracingLayout, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, m_randomTexture.view, VK_IMAGE_LAYOUT_GENERAL); // RandomTexture
    return true;
}

bool VulkanRenderer::buildGeometry(const SceneRenderData* scene)
{
    // Must match struct Vertex in Raytracing.hlsl. -fvk-use-dx-layout gives the StructuredBuffer
    // D3D's tightly packed layout, so this is 44 bytes like D3D12's vertex.
    struct Vertex
    {
        float position[3];
        float normal[3];
        float color[3];
        float texCoord[2];
    };
    static_assert(sizeof(Vertex) == 44, "Vertex must match the shader's layout.");

    if (scene->m_indexBuffer.empty() || scene->m_vertexBuffer.empty())
    {
        std::cerr << "The scene has no geometry." << std::endl;
        return false;
    }

    std::vector<Vertex> vertices(scene->m_vertexBuffer.size());
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        const bx::Vec3& p = scene->m_vertexBuffer[i];
        const bx::Vec3& n = scene->m_normalBuffer[i];
        const bx::Vec3& c = scene->m_colorBuffer[i];
        const TexCoord& t = scene->m_texCoordBuffer[i];
        vertices[i] = { { p.x, p.y, p.z }, { n.x, n.y, n.z }, { c.x, c.y, c.z }, { t.u, t.v } };
    }

    const std::vector<uint32_t>& indices = scene->m_indexBuffer;
    const std::vector<uint32_t>& materialIDs = scene->m_materialIDBuffer;
    m_indexCount = (uint32_t)indices.size();
    m_vertexCount = (uint32_t)vertices.size();

    // Indices and vertices are read by the acceleration structure build, which takes buffer
    // addresses rather than descriptors (BUILD_INPUT_READ_ONLY + SHADER_DEVICE_ADDRESS), and by the
    // hit shaders (STORAGE_BUFFER). The build reads its inputs as SHADER_READ in the
    // ACCELERATION_STRUCTURE_BUILD stage, so the upload is made visible there as well.
    // Software mode has no acceleration structure build to feed (and can't use its flags).
    const bool hardwareRaytracing = (m_raytracingMode == RaytracingMode::Hardware);
    const VkBufferUsageFlags buildInputUsage = hardwareRaytracing
        ? (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR)
        : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkPipelineStageFlags2 buildAndShaderStages = hardwareRaytracing
        ? (VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR)
        : getRaytracingStage();

    if (!m_device.createBufferFromData(m_indexBuffer, indices.data(), indices.size() * sizeof(uint32_t), buildInputUsage,
            "Index buffer", buildAndShaderStages, VK_ACCESS_2_SHADER_READ_BIT)
        || !m_device.createBufferFromData(m_vertexBuffer, vertices.data(), vertices.size() * sizeof(Vertex), buildInputUsage,
            "Vertex buffer", buildAndShaderStages, VK_ACCESS_2_SHADER_READ_BIT)
        || !m_device.createBufferFromData(m_materialIDBuffer, materialIDs.data(), materialIDs.size() * sizeof(uint32_t),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "Material ID buffer",
            getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_READ_BIT))
    {
        return false;
    }

    writeStorageBufferDescriptors(m_raytracingLayout, 3, m_indexBuffer);       // Indices
    writeStorageBufferDescriptors(m_raytracingLayout, 4, m_vertexBuffer);      // Vertices
    writeStorageBufferDescriptors(m_raytracingLayout, 5, m_materialIDBuffer);  // MaterialIDs
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 2, m_indexBuffer);      // Indices
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 3, m_vertexBuffer);     // Vertices
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 4, m_materialIDBuffer); // MaterialIDs
    return true;
}

// Creates the scene's textures, points the shaders' texture array at them and uploads the index of
// each triangle's texture.
bool VulkanRenderer::createSceneTextures(const SceneRenderData* scene)
{
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(m_device.getPhysicalDevice(), &properties);
    const uint32_t maxSize = properties.limits.maxImageDimension2D;

    std::vector<uint32_t> textureIndices = scene->m_textureIndexBuffer;
    size_t textureCount = scene->m_textures.size();
    if (textureCount > m_maxSceneTextures)
    {
        std::cerr << "Warning: the scene has " << textureCount << " textures, only the first " << m_maxSceneTextures << " are used." << std::endl;
        textureCount = m_maxSceneTextures;

        // The rest use the white texture, which is always the first.
        for (uint32_t& index : textureIndices)
        {
            index = (index < textureCount) ? index : 0;
        }
    }

    m_sceneTextures.resize(textureCount);
    std::vector<VkDescriptorImageInfo> imageInfos(textureCount);
    for (size_t i = 0; i < textureCount; ++i)
    {
        const SceneTexture& texture = scene->m_textures[i];
        imageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        if ((uint32_t)texture.width > maxSize || (uint32_t)texture.height > maxSize)
        {
            std::cerr << "Warning: " << texture.path << " is too large for this device (" << texture.width << " x " << texture.height << ")." << std::endl;
            imageInfos[i].imageView = m_sceneTextures[0].view;
            continue;
        }

        // The sRGB format converts to linear color when sampled.
        const std::string name = "Scene texture " + texture.path;
        if (!m_device.createImage(m_sceneTextures[i], (uint32_t)texture.width, (uint32_t)texture.height, VK_FORMAT_R8G8B8A8_SRGB,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, name.c_str())
            || !m_device.uploadImage(m_sceneTextures[i], texture.pixels.data(), texture.pixels.size(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, getRaytracingStage(), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT))
        {
            return false;
        }
        imageInfos[i].imageView = m_sceneTextures[i].view;
    }

    if (!m_device.createBufferFromData(m_textureIndexBuffer, textureIndices.data(), textureIndices.size() * sizeof(uint32_t),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "Texture index buffer",
            getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_READ_BIT))
    {
        return false;
    }

    writeStorageBufferDescriptors(m_raytracingLayout, 7, m_textureIndexBuffer);          // TextureIndices
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 11, m_textureIndexBuffer); // TextureIndices
    writeImageArrayDescriptors(m_raytracingLayout, 8, imageInfos);                       // SceneTextures
    writeImageArrayDescriptors(m_softwareRaytracingLayout, 12, imageInfos);              // SceneTextures
    return true;
}

// Builds the CWBVH on the CPU and uploads it. Read only by the software raytracing pass.
bool VulkanRenderer::buildSoftwareBVH(const SceneRenderData* scene)
{
    CWBVH bvh;
    if (!bvh.build(*scene))
    {
        return false;
    }

    if (!m_device.createBufferFromData(m_cwbvhNodes, bvh.nodes.data(), bvh.nodes.size() * sizeof(CWBVH::Float4),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "CWBVH nodes", getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_READ_BIT)
        || !m_device.createBufferFromData(m_cwbvhTriangles, bvh.triangles.data(), bvh.triangles.size() * sizeof(CWBVH::Float4),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, "CWBVH triangles", getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_READ_BIT))
    {
        return false;
    }

    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 5, m_cwbvhNodes);     // CWBVHNodes
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 6, m_cwbvhTriangles); // CWBVHTriangles
    return true;
}

bool VulkanRenderer::createAccelerationStructure(AccelerationStructure& as, VkAccelerationStructureTypeKHR type, VkDeviceSize size, const char* name)
{
    // The memory comes from an ordinary buffer with ACCELERATION_STRUCTURE_STORAGE usage. D3D12
    // has the same idea: acceleration structures live in UAV buffers.
    if (!m_device.createBuffer(as.buffer, size,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 0, name))
    {
        return false;
    }

    VkAccelerationStructureCreateInfoKHR createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    createInfo.buffer = as.buffer.buffer;
    createInfo.offset = 0;
    createInfo.size = size;
    createInfo.type = type;
    VK_CHECK(vkCreateAccelerationStructureKHR(m_device.getDevice(), &createInfo, nullptr, &as.handle));

    VkAccelerationStructureDeviceAddressInfoKHR addressInfo = {};
    addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addressInfo.accelerationStructure = as.handle;
    as.address = vkGetAccelerationStructureDeviceAddressKHR(m_device.getDevice(), &addressInfo);

    m_device.setObjectName(VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, (uint64_t)as.handle, name);
    return true;
}

void VulkanRenderer::destroyAccelerationStructure(AccelerationStructure& as)
{
    if (as.handle != VK_NULL_HANDLE)
    {
        vkDestroyAccelerationStructureKHR(m_device.getDevice(), as.handle, nullptr);
    }
    m_device.destroyBuffer(as.buffer);
    as = AccelerationStructure();
}

bool VulkanRenderer::buildAccelerationStructures()
{
    VkDevice device = m_device.getDevice();

    // Same structure and flags as D3D12::BuildAccelerationStructures: one opaque triangle
    // geometry in a BLAS, one instance of it with an identity transform in the TLAS.

    // --- Bottom level: the scene's triangles ---
    VkAccelerationStructureGeometryKHR blasGeometry = {};
    blasGeometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    blasGeometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    // Opaque: any hit shaders are skipped, which lets the hardware traverse faster.
    blasGeometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;

    VkAccelerationStructureGeometryTrianglesDataKHR& triangles = blasGeometry.geometry.triangles;
    triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;   // The position, at the start of each vertex.
    triangles.vertexData.deviceAddress = m_vertexBuffer.address;
    triangles.vertexStride = m_vertexBuffer.size / m_vertexCount;
    triangles.maxVertex = m_vertexCount - 1;             // D3D12 takes a count, Vulkan the highest index.
    triangles.indexType = VK_INDEX_TYPE_UINT32;
    triangles.indexData.deviceAddress = m_indexBuffer.address;
    triangles.transformData.deviceAddress = 0;           // No transform, like D3D12's Transform3x4 = 0.

    VkAccelerationStructureBuildGeometryInfoKHR blasBuildInfo = {};
    blasBuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    blasBuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    blasBuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    blasBuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    blasBuildInfo.geometryCount = 1;
    blasBuildInfo.pGeometries = &blasGeometry;

    // D3D12 counts indices, Vulkan counts primitives (triangles).
    const uint32_t triangleCount = m_indexCount / 3;

    // Counterpart of GetRaytracingAccelerationStructurePrebuildInfo.
    VkAccelerationStructureBuildSizesInfoKHR blasSizes = {};
    blasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &blasBuildInfo, &triangleCount, &blasSizes);

    if (!createAccelerationStructure(m_bottomLevelAS, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        blasSizes.accelerationStructureSize, "Bottom level acceleration structure"))
    {
        return false;
    }

    // --- Top level: one instance of the BLAS ---
    // The instance points at the BLAS by device address, so the BLAS has to exist (not yet be
    // built) before the instance buffer is filled.
    VkAccelerationStructureInstanceKHR instance = {};
    instance.transform.matrix[0][0] = 1.0f;     // Identity, row major 3x4 like D3D12.
    instance.transform.matrix[1][1] = 1.0f;
    instance.transform.matrix[2][2] = 1.0f;
    instance.instanceCustomIndex = 0;           // InstanceID() in HLSL.
    instance.mask = 1;                          // Same as D3D12's InstanceMask. TraceRay uses 0xFF, so it's always hit.
    instance.instanceShaderBindingTableRecordOffset = 0;
    instance.flags = 0;
    instance.accelerationStructureReference = m_bottomLevelAS.address;

    // The spec requires instance data to be 16 byte aligned.
    VulkanDevice::Buffer instanceBuffer;
    if (!m_device.createBufferFromData(instanceBuffer, &instance, sizeof(instance),
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
        "Instance buffer", VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT, 16))
    {
        return false;
    }

    VkAccelerationStructureGeometryKHR tlasGeometry = {};
    tlasGeometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlasGeometry.geometry.instances.arrayOfPointers = VK_FALSE;
    tlasGeometry.geometry.instances.data.deviceAddress = instanceBuffer.address;

    VkAccelerationStructureBuildGeometryInfoKHR tlasBuildInfo = {};
    tlasBuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tlasBuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tlasBuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tlasBuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tlasBuildInfo.geometryCount = 1;
    tlasBuildInfo.pGeometries = &tlasGeometry;

    const uint32_t instanceCount = 1;
    VkAccelerationStructureBuildSizesInfoKHR tlasSizes = {};
    tlasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlasBuildInfo, &instanceCount, &tlasSizes);

    if (!createAccelerationStructure(m_topLevelAS, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
        tlasSizes.accelerationStructureSize, "Top level acceleration structure"))
    {
        return false;
    }

    // --- Scratch: temporary working memory for the builds, shared by both like D3D12 ---
    // Its address must meet a device specific alignment.
    VulkanDevice::Buffer scratch;
    if (!m_device.createBuffer(scratch, std::max(blasSizes.buildScratchSize, tlasSizes.buildScratchSize),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 0, "Acceleration structure scratch",
        m_device.getAccelerationStructureProperties().minAccelerationStructureScratchOffsetAlignment))
    {
        return false;
    }

    blasBuildInfo.dstAccelerationStructure = m_bottomLevelAS.handle;
    blasBuildInfo.scratchData.deviceAddress = scratch.address;
    tlasBuildInfo.dstAccelerationStructure = m_topLevelAS.handle;
    tlasBuildInfo.scratchData.deviceAddress = scratch.address;

    // Build ranges: how many primitives each geometry has (D3D12 puts these in the geometry desc).
    VkAccelerationStructureBuildRangeInfoKHR blasRange = {};
    blasRange.primitiveCount = triangleCount;
    VkAccelerationStructureBuildRangeInfoKHR tlasRange = {};
    tlasRange.primitiveCount = instanceCount;
    const VkAccelerationStructureBuildRangeInfoKHR* blasRanges = &blasRange;
    const VkAccelerationStructureBuildRangeInfoKHR* tlasRanges = &tlasRange;

    VkCommandBuffer cmd = m_device.beginImmediate();

    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &blasBuildInfo, &blasRanges);

    // D3D12 uses a UAV barrier on the BLAS here. In Vulkan builds access acceleration structures
    // and scratch memory through the ACCELERATION_STRUCTURE_READ/WRITE access types, so one
    // barrier covers both: the TLAS build reads the finished BLAS, and reuses the scratch buffer.
    memoryBarrier(cmd,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);

    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &tlasBuildInfo, &tlasRanges);

    // Make the TLAS visible to the raytracing shaders that trace against it. Waiting for the GPU
    // afterwards (endImmediate) doesn't do that by itself: a fence wait orders the work, but
    // device writes still need a barrier to be visible to later device reads.
    memoryBarrier(cmd,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);

    // Blocks until the builds finish, so the scratch and instance buffers can be freed after.
    bool result = m_device.endImmediate();
    m_device.destroyBuffer(scratch);
    m_device.destroyBuffer(instanceBuffer);
    if (!result)
    {
        return false;
    }

    writeAccelerationStructureDescriptors(m_raytracingLayout, 0, m_topLevelAS.handle); // Scene
    return true;
}

// ---------------------------------------------------------------------------------------------
// Raytracing
// ---------------------------------------------------------------------------------------------

// Shader groups, in the order they're passed to the pipeline. The order is what the shader
// binding table refers to: vkGetRayTracingShaderGroupHandlesKHR returns handles in this order.
enum RaytracingGroup : uint32_t
{
    kRaygenGroup,
    kPrimaryMissGroup,
    kShadowMissGroup,
    kPrimaryHitGroup,
    kShadowHitGroup,
    kRaytracingGroupCount
};

static VkDeviceSize alignUp(VkDeviceSize value, VkDeviceSize alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

bool VulkanRenderer::createRaytracingPipeline()
{
    // Counterpart of D3D12's raytracing state object. The pieces map across like this:
    //   DXIL library + exports    -> shader stages, one per entry point, all from one module
    //   hit groups                -> shader groups (raygen and miss shaders get a group each too)
    //   global root signature     -> pipeline layout
    //   pipeline config           -> maxPipelineRayRecursionDepth
    //   shader config             -> nothing: payload and attribute sizes are part of the SPIR-V
    //   local root signature      -> nothing: D3D12's isn't used either
    Shader* shader = getShader("Raytracing");

    // The strings must stay alive until the pipeline is created.
    const std::string raygenName = shader->getFunction(ShaderFunctionType::RayGen);
    const std::string primaryMissName = shader->getFunction(ShaderFunctionType::Miss);
    const std::string shadowMissName = shader->getFunction(ShaderFunctionType::ShadowMiss);
    const std::string primaryHitName = shader->getFunction(ShaderFunctionType::ClosestHit);
    const std::string shadowHitName = shader->getFunction(ShaderFunctionType::ShadowHit);

    // One stage per entry point. Here they happen to line up one to one with the groups.
    VkPipelineShaderStageCreateInfo stages[kRaytracingGroupCount] = {};
    auto setStage = [&](RaytracingGroup index, VkShaderStageFlagBits stage, const std::string& entryPoint)
    {
        stages[index].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[index].stage = stage;
        stages[index].module = m_raytracingModule;
        stages[index].pName = entryPoint.c_str();
    };
    setStage(kRaygenGroup, VK_SHADER_STAGE_RAYGEN_BIT_KHR, raygenName);
    setStage(kPrimaryMissGroup, VK_SHADER_STAGE_MISS_BIT_KHR, primaryMissName);
    setStage(kShadowMissGroup, VK_SHADER_STAGE_MISS_BIT_KHR, shadowMissName);
    setStage(kPrimaryHitGroup, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, primaryHitName);
    setStage(kShadowHitGroup, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, shadowHitName);

    // Groups refer to stages by index. Raygen and miss shaders are "general" groups with a single
    // shader. Hit groups are triangle hit groups with only a closest hit shader, like D3D12's
    // PrimaryHitGroup and ShadowHitGroup (no any hit or intersection shader).
    VkRayTracingShaderGroupCreateInfoKHR groups[kRaytracingGroupCount] = {};
    for (uint32_t i = 0; i < kRaytracingGroupCount; ++i)
    {
        groups[i].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        groups[i].generalShader = VK_SHADER_UNUSED_KHR;
        groups[i].closestHitShader = VK_SHADER_UNUSED_KHR;
        groups[i].anyHitShader = VK_SHADER_UNUSED_KHR;
        groups[i].intersectionShader = VK_SHADER_UNUSED_KHR;
    }
    for (RaytracingGroup general : { kRaygenGroup, kPrimaryMissGroup, kShadowMissGroup })
    {
        groups[general].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[general].generalShader = general;
    }
    for (RaytracingGroup hit : { kPrimaryHitGroup, kShadowHitGroup })
    {
        groups[hit].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
        groups[hit].closestHitShader = hit;
    }

    // Same as D3D12: raygen traces primary rays, and hit shaders trace bounces and shadow rays,
    // up to MAX_BOUNCES (3) deep in Raytracing.hlsl. Devices only have to support a depth of 1.
    const uint32_t maxRecursionDepth = 3;
    if (m_device.getRayTracingProperties().maxRayRecursionDepth < maxRecursionDepth)
    {
        std::cerr << "The device supports a ray recursion depth of " << m_device.getRayTracingProperties().maxRayRecursionDepth
                  << ", the raytracing shaders need " << maxRecursionDepth << "." << std::endl;
        return false;
    }

    VkRayTracingPipelineCreateInfoKHR createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
    createInfo.stageCount = kRaytracingGroupCount;
    createInfo.pStages = stages;
    createInfo.groupCount = kRaytracingGroupCount;
    createInfo.pGroups = groups;
    createInfo.maxPipelineRayRecursionDepth = maxRecursionDepth;
    createInfo.layout = m_raytracingLayout.pipelineLayout;

    // No deferred operation (compile on this thread) and no pipeline cache.
    VK_CHECK(vkCreateRayTracingPipelinesKHR(m_device.getDevice(), VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_raytracingPipeline));
    m_device.setObjectName(VK_OBJECT_TYPE_PIPELINE, (uint64_t)m_raytracingPipeline, "Raytracing");
    return true;
}

bool VulkanRenderer::createShaderBindingTable()
{
    // The shader binding table holds one record per shader group the trace can pick. A record is
    // the group's opaque handle, optionally followed by data for that shader (D3D12's local root
    // arguments, unused here). D3D12 uses three separate buffers; here one buffer holds three
    // regions, which is the common approach in Vulkan, though separate buffers would work too.
    const VkPhysicalDeviceRayTracingPipelinePropertiesKHR& properties = m_device.getRayTracingProperties();
    const uint32_t handleSize = properties.shaderGroupHandleSize;

    // Records within a region are a stride apart, which must be a multiple of the handle
    // alignment. Each region must start at a multiple of the (larger) base alignment.
    const VkDeviceSize recordStride = alignUp(handleSize, properties.shaderGroupHandleAlignment);
    const VkDeviceSize baseAlignment = properties.shaderGroupBaseAlignment;

    std::vector<uint8_t> handles((size_t)kRaytracingGroupCount * handleSize);
    VK_CHECK(vkGetRayTracingShaderGroupHandlesKHR(m_device.getDevice(), m_raytracingPipeline,
        0, kRaytracingGroupCount, handles.size(), handles.data()));

    // The regions, in the same order and with the same contents as D3D12's tables. TraceRay's
    // MissShaderIndex and hit group index (RayContributionToHitGroupIndex etc.) index into them
    // the same way in both APIs, so the shaders' TraceRay calls work unchanged:
    //   miss: 0 primary, 1 shadow    hit: 0 primary, 1 shadow
    struct Region
    {
        VkStridedDeviceAddressRegionKHR* region;
        RaytracingGroup firstGroup;
        uint32_t groupCount;
        VkDeviceSize offset;
    };
    Region regions[] =
    {
        { &m_raygenRegion, kRaygenGroup, 1, 0 },
        { &m_missRegion, kPrimaryMissGroup, 2, 0 },
        { &m_hitRegion, kPrimaryHitGroup, 2, 0 },
    };

    VkDeviceSize tableSize = 0;
    for (Region& region : regions)
    {
        region.offset = alignUp(tableSize, baseAlignment);
        tableSize = region.offset + region.groupCount * recordStride;
    }

    std::vector<uint8_t> table((size_t)tableSize, 0);
    for (const Region& region : regions)
    {
        for (uint32_t i = 0; i < region.groupCount; ++i)
        {
            memcpy(&table[(size_t)(region.offset + i * recordStride)], &handles[(size_t)(region.firstGroup + i) * handleSize], handleSize);
        }
    }

    // vkCmdTraceRaysKHR takes the regions as device addresses, and the buffer start must meet
    // the base alignment so each region's address does. The table is read in the raytracing
    // stage as a shader read (there's a dedicated SHADER_BINDING_TABLE_READ access type, but it
    // needs VK_KHR_ray_tracing_maintenance1).
    if (!m_device.createBufferFromData(m_shaderBindingTable, table.data(), tableSize,
        VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, "Shader binding table",
        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT, baseAlignment))
    {
        return false;
    }

    for (const Region& region : regions)
    {
        region.region->deviceAddress = m_shaderBindingTable.address + region.offset;
        region.region->stride = recordStride;
        region.region->size = region.groupCount * recordStride;
    }

    // Callable shaders aren't used: an empty region.
    m_callableRegion = {};
    return true;
}

void VulkanRenderer::performRaytracing(VkCommandBuffer cmd)
{
    // The previous frame's accumulate pass read the raytracing output, and may still be running.
    // Wait for those reads before overwriting it (write after read: an execution dependency, no
    // access to make visible). D3D12 gets this from its UAV barrier between frames' passes.
    imageBarrier(cmd, m_raytracingOutput.image,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
        VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, m_raytracingPipeline);

    // The whole global root signature's worth of bindings in one set: output, acceleration
    // structure, uniforms, random texture, index/vertex/material buffers.
    VkDescriptorSet set = m_raytracingLayout.sets[m_device.getFrameSlot()];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, m_raytracingLayout.pipelineLayout, 0, 1, &set, 0, nullptr);

    // DispatchRays: one ray generation invocation per pixel.
    vkCmdTraceRaysKHR(cmd, &m_raygenRegion, &m_missRegion, &m_hitRegion, &m_callableRegion,
        m_raytracingOutput.width, m_raytracingOutput.height, 1);
}

// ---------------------------------------------------------------------------------------------
// Software raytracing
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createWavefrontBuffers()
{
    // GPU local, only ever accessed by the kernels, and without initial contents: generate writes
    // every path, shade every shadow ray, and shade only reads the hits that extend just wrote.
    const VkDeviceSize pathCount = (VkDeviceSize)m_width * (VkDeviceSize)m_height;
    if (!m_device.createBuffer(m_wavefrontPaths, pathCount * kWavefrontPathStride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, "Wavefront paths")
        || !m_device.createBuffer(m_wavefrontHits, pathCount * kWavefrontHitStride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, "Wavefront hits")
        || !m_device.createBuffer(m_wavefrontShadowRays, pathCount * kWavefrontShadowRayStride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, "Wavefront shadow rays"))
    {
        return false;
    }

    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 8, m_wavefrontPaths);       // Paths
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 9, m_wavefrontHits);        // Hits
    writeStorageBufferDescriptors(m_softwareRaytracingLayout, 10, m_wavefrontShadowRays); // ShadowRays
    return true;
}

void VulkanRenderer::destroyWavefrontBuffers()
{
    m_device.destroyBuffer(m_wavefrontPaths);
    m_device.destroyBuffer(m_wavefrontHits);
    m_device.destroyBuffer(m_wavefrontShadowRays);
}

bool VulkanRenderer::createWavefrontPipelines()
{
    for (int i = 0; i < (int)WavefrontKernel::Count; ++i)
    {
        const WavefrontKernelInfo& kernel = getWavefrontKernelInfo((WavefrontKernel)i);

        VkComputePipelineCreateInfo createInfo = {};
        createInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        createInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        createInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        createInfo.stage.module = m_wavefrontModules[i];
        createInfo.stage.pName = kernel.entryPoint;
        createInfo.layout = m_softwareRaytracingLayout.pipelineLayout;

        VK_CHECK(vkCreateComputePipelines(m_device.getDevice(), VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_wavefrontPipelines[i]));
        m_device.setObjectName(VK_OBJECT_TYPE_PIPELINE, (uint64_t)m_wavefrontPipelines[i], kernel.shaderName);
    }

    return true;
}

void VulkanRenderer::performSoftwareRaytracing(VkCommandBuffer cmd)
{
    // All kernels use the same layout, so the set stays bound while the pipelines change.
    VkDescriptorSet set = m_softwareRaytracingLayout.sets[m_device.getFrameSlot()];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_softwareRaytracingLayout.pipelineLayout, 0, 1, &set, 0, nullptr);

    const uint32_t groupCount = getWavefrontGroupCount(m_raytracingOutput.width, m_raytracingOutput.height);
    for (WavefrontKernel kernel : kWavefrontSchedule)
    {
        // Each kernel reads and writes what the one before it wrote: the per path buffers and the
        // raytracing output. A global barrier covers them all (the image stays in GENERAL). Before
        // the first kernel it orders the overwrites after the previous frame's kernels and its
        // accumulate pass, which read the raytracing output, the counterpart of the barrier at the
        // start of performRaytracing().
        memoryBarrier(cmd,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_wavefrontPipelines[(int)kernel]);
        vkCmdDispatch(cmd, groupCount, 1, 1);
    }
}

// ---------------------------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::prepareWindowFrame()
{
    const VkFormat previousFormat = m_device.getRenderTargetFormat();
    const auto status = m_device.updateSwapchain();
    if (status == VulkanDevice::SwapchainStatus::Unavailable)
    {
        return false;
    }
    if (status == VulkanDevice::SwapchainStatus::Error)
    {
        std::cerr << "Failed to recreate the Vulkan swapchain." << std::endl;
        std::abort();
    }

    // Swapchain recreation waited for rendering to finish. Safe to replace images and descriptors
    // for every frame slot, and to rebuild pipelines if the surface selected a different format.
    const VkExtent2D extent = m_device.getRenderTargetExtent();
    if (extent.width != (uint32_t)m_width || extent.height != (uint32_t)m_height)
    {
        destroyRenderTextures();
        setViewportSize((int)extent.width, (int)extent.height);
        updateCamera();
        if (!createOutputTextures() || !createRandomTexture())
        {
            std::cerr << "Failed to resize Vulkan render textures." << std::endl;
            std::abort();
        }

        // Software raytracing's per path buffers have an element per pixel too.
        if (m_raytracingMode == RaytracingMode::Software)
        {
            destroyWavefrontBuffers();
            if (!createWavefrontBuffers())
            {
                std::cerr << "Failed to resize the Vulkan software raytracing buffers." << std::endl;
                std::abort();
            }
        }
    }

    const VkFormat format = m_device.getRenderTargetFormat();
    if (format != previousFormat)
    {
        vkDestroyPipeline(m_device.getDevice(), m_postProcessingPipeline, nullptr);
        m_postProcessingPipeline = VK_NULL_HANDLE;
        if (!createPostProcessingPipeline())
        {
            std::cerr << "Failed to rebuild the Vulkan post-processing pipeline." << std::endl;
            std::abort();
        }
        if (m_imguiInitialized)
        {
            ImGui_ImplVulkan_PipelineInfo info = {};
            info.PipelineRenderingCreateInfo = colorAttachmentInfo(format);
            ImGui_ImplVulkan_CreateMainPipeline(&info);
        }
    }
    return true;
}

void VulkanRenderer::renderFrame()
{
    // An acquire can still go out of date between preparing the window and rendering.
    VkCommandBuffer cmd = m_device.beginFrame();
    if (cmd == VK_NULL_HANDLE)
    {
        return;
    }

    // Base class does some house keeping, including advancing the frame index. Only done for
    // frames that are actually rendered, or the accumulated average would be weighted wrongly.
    Renderer::renderFrame();

    updateUniforms();

    if (m_raytracingMode == RaytracingMode::Hardware)
    {
        performRaytracing(cmd);
    }
    else
    {
        performSoftwareRaytracing(cmd);
    }
    performAccumulate(cmd);

    VulkanDevice::Image& target = m_device.getRenderTarget();
    performPostProcessing(cmd, target);

    // Track the render target's state so the device can transition it for presentation.
    VkImageLayout targetLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkPipelineStageFlags2 targetStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkAccessFlags2 targetAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

    if (m_captureRequested)
    {
        if (recordCapture(cmd, target, targetLayout, targetStage, targetAccess))
        {
            targetLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            targetStage = VK_PIPELINE_STAGE_2_COPY_BIT;
            targetAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        }
        m_captureRequested = false;
    }

    m_device.endFrame(targetLayout, targetStage, targetAccess);
}

// ---------------------------------------------------------------------------------------------
// Accumulate
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createAccumulatePipeline()
{
    // A compute pipeline is just the one shader stage plus the layout.
    std::string entryPoint = getShader("Accumulate")->getFunction(ShaderFunctionType::Compute);

    VkComputePipelineCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    createInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    createInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    createInfo.stage.module = m_accumulateModule;
    createInfo.stage.pName = entryPoint.c_str();
    createInfo.layout = m_accumulateLayout.pipelineLayout;

    VK_CHECK(vkCreateComputePipelines(m_device.getDevice(), VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_accumulatePipeline));
    m_device.setObjectName(VK_OBJECT_TYPE_PIPELINE, (uint64_t)m_accumulatePipeline, "Accumulate");
    return true;
}

// Averages this frame's raytracing output into the accumulate output.
void VulkanRenderer::performAccumulate(VkCommandBuffer cmd)
{
    // Two barriers before the dispatch, the counterparts of D3D12's UAV barriers here:
    //
    // The raytracing output is read here after the raytracing pass wrote it. It stays in GENERAL,
    // so this is only a memory dependency, making the raytracing writes visible to compute reads.
    imageBarrier(cmd, m_raytracingOutput.image,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
        getRaytracingStage(), VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

    // The accumulate output was last sampled by the previous frame's post processing, possibly
    // still in flight on the GPU. Barriers also order against earlier submissions on the same
    // queue, so this waits for those reads before the layout change and the writes below. Reads
    // only need an execution dependency (nothing to make visible), hence no source access.
    imageBarrier(cmd, m_accumulateOutput.image,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_accumulatePipeline);

    VkDescriptorSet set = m_accumulateLayout.sets[m_device.getFrameSlot()];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_accumulateLayout.pipelineLayout, 0, 1, &set, 0, nullptr);

    // One workgroup per pixel, the shader uses [numthreads(1, 1, 1)] like D3D12. Larger groups
    // (e.g. 8x8) would be much more efficient, but that's a shader change shared with D3D12.
    vkCmdDispatch(cmd, m_accumulateOutput.width, m_accumulateOutput.height, 1);
}

// ---------------------------------------------------------------------------------------------
// Post processing
// ---------------------------------------------------------------------------------------------

bool VulkanRenderer::createPostProcessingPipeline()
{
    Shader* shader = getShader("PostProcessing");

    // Entry points within the modules ("vert" and "frag").
    std::string vertexEntry = shader->getFunction(ShaderFunctionType::Vertex);
    std::string fragmentEntry = shader->getFunction(ShaderFunctionType::Fragment);

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = m_postProcessingVertexModule;
    stages[0].pName = vertexEntry.c_str();
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = m_postProcessingFragmentModule;
    stages[1].pName = fragmentEntry.c_str();

    // Vertex layout, the counterpart of D3D12's input layout. DXC assigns input locations in
    // declaration order: POSITION is location 0 and TEXCOORD0 is location 1. The shader reads
    // position as a float4, Vulkan fills in the missing w with 1.
    struct QuadVertex
    {
        float position[3];
        float uv[2];
    };
    static_assert(sizeof(QuadVertex) == 20, "QuadVertex must be tightly packed.");

    VkVertexInputBindingDescription vertexBinding = { 0, sizeof(QuadVertex), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vertexAttributes[] =
    {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(QuadVertex, position) }, // POSITION
        { 1, 0, VK_FORMAT_R32G32_SFLOAT,    offsetof(QuadVertex, uv) },       // TEXCOORD0
    };

    VkPipelineVertexInputStateCreateInfo vertexInput = {};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &vertexBinding;
    vertexInput.vertexAttributeDescriptionCount = 2;
    vertexInput.pVertexAttributeDescriptions = vertexAttributes;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly = {};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    // Viewport and scissor are set when drawing (dynamic state), so the pipeline doesn't depend on
    // the window size. Only their counts are fixed here.
    VkPipelineViewportStateCreateInfo viewportState = {};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamicState = {};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    // No culling: there's nothing to gain on a fullscreen triangle, and the negative viewport used
    // for the Y flip (see performPostProcessing) also flips which winding counts as front facing.
    VkPipelineRasterizationStateCreateInfo rasterization = {};
    rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterization.polygonMode = VK_POLYGON_MODE_FILL;
    rasterization.cullMode = VK_CULL_MODE_NONE;
    rasterization.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterization.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample = {};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // No blending, write all channels.
    VkPipelineColorBlendAttachmentState blendAttachment = {};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo colorBlend = {};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    // Dynamic rendering: instead of a VkRenderPass, the pipeline just declares the attachment
    // formats it renders to, like RTVFormats in a D3D12 pipeline state.
    const VkFormat colorFormat = m_device.getRenderTargetFormat();
    const VkPipelineRenderingCreateInfo renderingInfo = colorAttachmentInfo(colorFormat);

    VkGraphicsPipelineCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    createInfo.pNext = &renderingInfo;
    createInfo.stageCount = 2;
    createInfo.pStages = stages;
    createInfo.pVertexInputState = &vertexInput;
    createInfo.pInputAssemblyState = &inputAssembly;
    createInfo.pViewportState = &viewportState;
    createInfo.pRasterizationState = &rasterization;
    createInfo.pMultisampleState = &multisample;
    createInfo.pDepthStencilState = nullptr; // No depth attachment.
    createInfo.pColorBlendState = &colorBlend;
    createInfo.pDynamicState = &dynamicState;
    createInfo.layout = m_postProcessingLayout.pipelineLayout;

    VK_CHECK(vkCreateGraphicsPipelines(m_device.getDevice(), VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_postProcessingPipeline));
    m_device.setObjectName(VK_OBJECT_TYPE_PIPELINE, (uint64_t)m_postProcessingPipeline, "Post processing");

    if (m_fullscreenTriangle.buffer != VK_NULL_HANDLE)
    {
        return true;
    }

    // Same fullscreen triangle as D3D12: twice the width and height of the screen, with UVs
    // doubled so they're 0-1 over the visible area. Top left of the screen is UV (0, 0).
    QuadVertex vertices[] =
    {
        { { -1.0f,  1.0f, 0.0f }, { 0.0f, 0.0f } }, // Top Left
        { {  3.0f,  1.0f, 0.0f }, { 2.0f, 0.0f } }, // Top Right
        { { -1.0f, -3.0f, 0.0f }, { 0.0f, 2.0f } }, // Bottom Left
    };

    // Host visible like D3D12's upload heap. Fine for 60 bytes read once per frame.
    if (!m_device.createBuffer(m_fullscreenTriangle, sizeof(vertices), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, "Fullscreen triangle"))
    {
        return false;
    }
    memcpy(m_fullscreenTriangle.mappedData, vertices, sizeof(vertices));
    VK_CHECK(vmaFlushAllocation(m_device.getAllocator(), m_fullscreenTriangle.allocation, 0, VK_WHOLE_SIZE));

    return true;
}

// Tonemaps the accumulate output into the render target. Leaves the target in COLOR_ATTACHMENT_OPTIMAL.
void VulkanRenderer::performPostProcessing(VkCommandBuffer cmd, VulkanDevice::Image& target)
{
    // The accumulate pass's writes must finish and be visible before the fragment shader samples
    // the image, and it moves to the read only layout for sampling (D3D12: UAV -> PIXEL_SHADER_RESOURCE).
    //
    // Strictly, sampling is VK_ACCESS_2_SHADER_SAMPLED_READ_BIT. SHADER_READ covers all shader
    // reads, because the validation layer in Vulkan SDK 1.3.236 classifies this shader's sample
    // (separate Texture2D and SamplerState) as a storage read and reports a false
    // READ_AFTER_WRITE hazard with SAMPLED_READ alone.
    imageBarrier(cmd, m_accumulateOutput.image,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);

    // The target's previous contents are discarded (UNDEFINED), it's cleared below anyway. The
    // source stage must be the one the device waits on for swapchain image acquisition, see
    // kRenderTargetFirstUseStage, so this transition happens after the image is acquired.
    imageBarrier(cmd, target.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VulkanDevice::kRenderTargetFirstUseStage, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    // Dynamic rendering: the attachment is given when rendering starts rather than baked into a
    // framebuffer object. Clear to black then store, like D3D12's ClearRenderTargetView.
    VkRenderingAttachmentInfo colorAttachment = {};
    colorAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAttachment.imageView = target.view;
    colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.clearValue.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };

    VkRenderingInfo renderingInfo = {};
    renderingInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    renderingInfo.renderArea = { { 0, 0 }, { target.width, target.height } };
    renderingInfo.layerCount = 1;
    renderingInfo.colorAttachmentCount = 1;
    renderingInfo.pColorAttachments = &colorAttachment;
    vkCmdBeginRendering(cmd, &renderingInfo);

    // Y flip. D3D's clip space has +Y pointing up, Vulkan's points down, so the D3D style vertex
    // data would draw upside down. A negative viewport height flips it back: the viewport starts
    // at the bottom edge (y = height) and extends upwards. This keeps the shaders and vertex data
    // identical to D3D12.
    VkViewport viewport = {};
    viewport.x = 0.0f;
    viewport.y = (float)target.height;
    viewport.width = (float)target.width;
    viewport.height = -(float)target.height;
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor = { { 0, 0 }, { target.width, target.height } };
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_postProcessingPipeline);

    // This frame's set: the accumulate output, the immutable sampler and this frame's uniforms.
    VkDescriptorSet set = m_postProcessingLayout.sets[m_device.getFrameSlot()];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_postProcessingLayout.pipelineLayout, 0, 1, &set, 0, nullptr);

    VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &m_fullscreenTriangle.buffer, &vertexOffset);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    // UI on top, in the same rendering scope.
    renderImGui(cmd);

    vkCmdEndRendering(cmd);
}

// ---------------------------------------------------------------------------------------------
// Dear ImGui
// ---------------------------------------------------------------------------------------------

static void checkImGuiVkResult(VkResult result)
{
    if (result != VK_SUCCESS)
    {
        std::cerr << "ImGui Vulkan backend error " << vkResultToString(result) << std::endl;
    }
}

bool VulkanRenderer::initImGui()
{
    ImGui_ImplVulkan_InitInfo initInfo = {};
    initInfo.ApiVersion = VK_API_VERSION_1_3;
    initInfo.Instance = m_device.getInstance();
    initInfo.PhysicalDevice = m_device.getPhysicalDevice();
    initInfo.Device = m_device.getDevice();
    initInfo.QueueFamily = m_device.getQueueFamily();
    initInfo.Queue = m_device.getQueue(); // Used for texture uploads.

    // The backend creates its own pool for its texture descriptor sets.
    initInfo.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;

    // ImageCount sizes the backend's ring of per frame vertex/index buffers. Each slot is reused
    // ImageCount frames later, so it has to cover the frames in flight (not the swapchain images:
    // beginFrame() waits on the frame slot's fence, not on image acquisition).
    initInfo.MinImageCount = 2;
    initInfo.ImageCount = VulkanDevice::kMaxFramesInFlight;

    // Dynamic rendering like the post processing pipeline. The backend copies the attachment format.
    const VkFormat colorFormat = m_device.getRenderTargetFormat();
    initInfo.UseDynamicRendering = true;
    initInfo.PipelineInfoMain.PipelineRenderingCreateInfo = colorAttachmentInfo(colorFormat);

    initInfo.CheckVkResultFn = checkImGuiVkResult;

    if (!ImGui_ImplVulkan_Init(&initInfo))
    {
        return false;
    }

    m_imguiInitialized = true;
    return true;
}

void VulkanRenderer::beginImGuiFrame()
{
    if (m_imguiInitialized)
    {
        ImGui_ImplVulkan_NewFrame();
    }
}

void VulkanRenderer::shutdownImGui()
{
    if (!m_imguiInitialized)
    {
        return;
    }

    // The device must be idle, the backend destroys its buffers, textures and pipeline immediately.
    ImGui_ImplVulkan_Shutdown();
    m_imguiInitialized = false;
}

void VulkanRenderer::renderImGui(VkCommandBuffer cmd)
{
    if (!m_imguiInitialized)
    {
        return;
    }

    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData == nullptr || drawData->DisplaySize.x <= 0.0f || drawData->DisplaySize.y <= 0.0f)
    {
        return;
    }
    // SDL supplies the logical size, but the swapchain determines the framebuffer extent.
    drawData->FramebufferScale = ImVec2(m_width / drawData->DisplaySize.x, m_height / drawData->DisplaySize.y);

    // Binds its own pipeline and sets its own viewport, so the post processing pass's flipped
    // (negative height) viewport doesn't apply. Texture uploads (e.g. new font glyphs) are submitted
    // to the queue and waited on (vkQueueWaitIdle) inside this call, before this frame's command
    // buffer is submitted.
    ImGui_ImplVulkan_RenderDrawData(drawData, cmd);
}

// ---------------------------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------------------------

// Copy the render target into a host visible buffer. The target's current layout and last access
// are passed in, it's left in TRANSFER_SRC. Returns false (recording nothing) if it can't capture.
bool VulkanRenderer::recordCapture(VkCommandBuffer cmd, VulkanDevice::Image& target,
                                   VkImageLayout layout, VkPipelineStageFlags2 lastStage, VkAccessFlags2 lastAccess)
{
    // Only the headless render targets are created with transfer-source usage.
    if (!m_device.isHeadless())
    {
        std::cerr << "Vulkan frame capture requires a headless render target." << std::endl;
        return false;
    }

    // Tightly packed RGBA8, unlike D3D12 there's no row pitch alignment requirement for buffer copies.
    const VkDeviceSize captureSize = (VkDeviceSize)target.width * target.height * 4;

    // The output size is fixed, so the readback buffer is created once and reused.
    if (m_captureReadback.buffer == VK_NULL_HANDLE)
    {
        if (!m_device.createBuffer(m_captureReadback, captureSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, "Capture readback"))
        {
            return false;
        }
    }

    imageBarrier(cmd, target.image,
        layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        lastStage, lastAccess,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    VkBufferImageCopy region = {};
    region.bufferRowLength = 0;   // 0 = tightly packed
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = { target.width, target.height, 1 };
    vkCmdCopyImageToBuffer(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_captureReadback.buffer, 1, &region);

    // Make the copy visible to the CPU once the frame's fence has signaled.
    bufferBarrier(cmd, m_captureReadback.buffer,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);

    m_captureRecorded = true;
    return true;
}

bool VulkanRenderer::readCapture(std::vector<uint8_t>& rgbaOut)
{
    if (!m_captureRecorded)
    {
        return false;
    }

    // Wait for the frame containing the copy to finish on the GPU.
    m_device.waitIdle();

    // Needed if the readback memory isn't host coherent.
    VK_CHECK(vmaInvalidateAllocation(m_device.getAllocator(), m_captureReadback.allocation, 0, VK_WHOLE_SIZE));

    rgbaOut.resize((size_t)m_captureReadback.size);
    memcpy(rgbaOut.data(), m_captureReadback.mappedData, rgbaOut.size());

    m_captureRecorded = false;
    return true;
}
