/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "VulkanRenderer.h"
#include "VulkanUtilities.h"
#include "engine/Engine.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace toyraygun;

VulkanRenderer::VulkanRenderer() :
    m_uniforms{},
    m_raytracingModule(VK_NULL_HANDLE),
    m_accumulateModule(VK_NULL_HANDLE),
    m_postProcessingVertexModule(VK_NULL_HANDLE),
    m_postProcessingFragmentModule(VK_NULL_HANDLE),
    m_descriptorPool(VK_NULL_HANDLE),
    m_postProcessingSampler(VK_NULL_HANDLE),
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

    // The window is null when headless.
    SDL_Window* window = Engine::instance()->getWindow();
    if (!m_device.init(window, (uint32_t)m_width, (uint32_t)m_height, enableValidation))
    {
        return false;
    }

    return createUniformBuffers()
        && createDescriptors()
        && createTestPattern();
}

void VulkanRenderer::destroy()
{
    m_device.waitIdle();
    VkDevice device = m_device.getDevice();

    // Destroying the pool frees every descriptor set allocated from it.
    vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
    m_descriptorPool = VK_NULL_HANDLE;
    destroyPassLayout(m_raytracingLayout);
    destroyPassLayout(m_accumulateLayout);
    destroyPassLayout(m_postProcessingLayout);
    vkDestroySampler(device, m_postProcessingSampler, nullptr);
    m_postProcessingSampler = VK_NULL_HANDLE;

    for (VkShaderModule* module : { &m_raytracingModule, &m_accumulateModule, &m_postProcessingVertexModule, &m_postProcessingFragmentModule })
    {
        vkDestroyShaderModule(device, *module, nullptr);
        *module = VK_NULL_HANDLE;
    }

    for (VulkanDevice::Buffer& buffer : m_uniformBuffers)
    {
        m_device.destroyBuffer(buffer);
    }

    m_device.destroyImage(m_testPattern);
    m_device.destroyBuffer(m_captureReadback);

    m_device.destroy();
}

void VulkanRenderer::loadScene(Scene* scene)
{
    // Shaders are added to the renderer after init(), so their modules are created here.
    if (!createShaderModules())
    {
        // Not recoverable: the SPIR-V compiled but Vulkan rejected it.
        std::cerr << "Failed to create Vulkan shader modules." << std::endl;
        std::abort();
    }

    // TODO: geometry, acceleration structures and the raytracing pipeline.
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
    m_raytracingModule = createShaderModule("Raytracing", ShaderFunctionType::None);
    m_accumulateModule = createShaderModule("Accumulate", ShaderFunctionType::None);
    m_postProcessingVertexModule = createShaderModule("PostProcessing", ShaderFunctionType::Vertex);
    m_postProcessingFragmentModule = createShaderModule("PostProcessing", ShaderFunctionType::Fragment);

    return m_raytracingModule != VK_NULL_HANDLE
        && m_accumulateModule != VK_NULL_HANDLE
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

    VkDescriptorSetLayoutCreateInfo setLayoutInfo = {};
    setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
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

    bool layoutsCreated =
        createPassLayout(m_raytracingLayout, {
            { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, raytracingStages, nullptr }, // Scene
            { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, raytracingStages, nullptr }, // RenderTarget
            { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, raytracingStages, nullptr }, // RandomTexture
            { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // Indices
            { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // Vertices
            { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, raytracingStages, nullptr }, // MaterialIDs
            { 6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,             1, raytracingStages, nullptr }, // uniforms
        }, poolSizes, "Raytracing")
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
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 3 * VulkanDevice::kMaxFramesInFlight;
    poolInfo.poolSizeCount = (uint32_t)poolSizes.size();
    poolInfo.pPoolSizes = poolSizes.data();
    VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool));

    for (PassLayout* layout : { &m_raytracingLayout, &m_accumulateLayout, &m_postProcessingLayout })
    {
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
    writeUniformBufferDescriptors(m_accumulateLayout, 2);
    writeUniformBufferDescriptors(m_postProcessingLayout, 2);

    return true;
}

// Points each frame's descriptor set at that frame's uniform buffer.
void VulkanRenderer::writeUniformBufferDescriptors(PassLayout& layout, uint32_t binding)
{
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

// ---------------------------------------------------------------------------------------------
// Bring-up test pattern
// ---------------------------------------------------------------------------------------------

std::vector<uint8_t> VulkanRenderer::generateTestPattern(uint32_t width, uint32_t height)
{
    std::vector<uint8_t> pixels((size_t)width * height * 4);

    for (uint32_t y = 0; y < height; ++y)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            uint8_t* pixel = &pixels[((size_t)y * width + x) * 4];

            // A white block marks the top left corner so flips are obvious.
            bool marker = (x < 64 && y < 64);
            pixel[0] = marker ? 255 : (uint8_t)((x * 255) / (width - 1));  // Red increases to the right.
            pixel[1] = marker ? 255 : (uint8_t)((y * 255) / (height - 1)); // Green increases downwards.
            pixel[2] = marker ? 255 : 128;
            pixel[3] = 255;
        }
    }

    return pixels;
}

bool VulkanRenderer::createTestPattern()
{
    const uint32_t width = (uint32_t)m_width;
    const uint32_t height = (uint32_t)m_height;
    std::vector<uint8_t> pixels = generateTestPattern(width, height);

    if (!m_device.createImage(m_testPattern, width, height, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "Test pattern"))
    {
        return false;
    }

    // Upload through a host visible staging buffer.
    VulkanDevice::Buffer staging;
    if (!m_device.createBuffer(staging, pixels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, "Test pattern upload"))
    {
        return false;
    }

    memcpy(staging.mappedData, pixels.data(), pixels.size());
    VK_CHECK(vmaFlushAllocation(m_device.getAllocator(), staging.allocation, 0, VK_WHOLE_SIZE));

    VkCommandBuffer cmd = m_device.beginImmediate();

    imageBarrier(cmd, m_testPattern.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkBufferImageCopy region = {};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = { width, height, 1 };
    vkCmdCopyBufferToImage(cmd, staging.buffer, m_testPattern.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    // Stays in TRANSFER_SRC from here on, every frame copies from it.
    imageBarrier(cmd, m_testPattern.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    bool result = m_device.endImmediate();
    m_device.destroyBuffer(staging);
    return result;
}

// ---------------------------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------------------------

void VulkanRenderer::renderFrame()
{
    // Base class does some house keeping.
    Renderer::renderFrame();

    // Null when there's nothing to render to this frame (e.g. the window is minimized).
    VkCommandBuffer cmd = m_device.beginFrame();
    if (cmd == VK_NULL_HANDLE)
    {
        return;
    }

    updateUniforms();

    VulkanDevice::Image& target = m_device.getRenderTarget();

    // The target's previous contents are discarded (UNDEFINED). The source stage must be the one
    // the device waits on for swapchain image acquisition, see kRenderTargetFirstUseStage.
    imageBarrier(cmd, target.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VulkanDevice::kRenderTargetFirstUseStage, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    // A blit rather than a copy: swapchain images are often BGRA, and a blit converts formats (and
    // would scale if the sizes differed). Same format and size, as when headless, is an exact copy.
    VkImageBlit region = {};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.srcOffsets[1] = { (int32_t)m_testPattern.width, (int32_t)m_testPattern.height, 1 };
    region.dstSubresource = region.srcSubresource;
    region.dstOffsets[1] = { (int32_t)target.width, (int32_t)target.height, 1 };
    vkCmdBlitImage(cmd, m_testPattern.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);

    // Track the render target's state so the device can transition it for presentation.
    VkImageLayout targetLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkPipelineStageFlags2 targetStage = VK_PIPELINE_STAGE_2_BLIT_BIT;
    VkAccessFlags2 targetAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;

    if (m_captureRequested)
    {
        if (recordCapture(cmd, target))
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
// Capture
// ---------------------------------------------------------------------------------------------

// Copy the render target into a host visible buffer. Expects the target in TRANSFER_DST after a
// blit, and leaves it in TRANSFER_SRC. Returns false (recording nothing) if it can't capture.
bool VulkanRenderer::recordCapture(VkCommandBuffer cmd, VulkanDevice::Image& target)
{
    // Headless targets are RGBA. Swapchain images (often BGRA) would need a swizzle.
    if (target.format != VK_FORMAT_R8G8B8A8_UNORM)
    {
        std::cerr << "Frame capture only supports R8G8B8A8_UNORM render targets." << std::endl;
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
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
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
