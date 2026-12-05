/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "VulkanRenderer.h"
#include "VulkanUtilities.h"
#include "engine/Engine.h"

#include <cstring>
#include <iostream>

using namespace toyraygun;

VulkanRenderer::VulkanRenderer() :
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

    return createTestPattern();
}

void VulkanRenderer::destroy()
{
    m_device.waitIdle();

    m_device.destroyImage(m_testPattern);
    m_device.destroyBuffer(m_captureReadback);

    m_device.destroy();
}

void VulkanRenderer::loadScene(Scene* scene)
{
    // TODO: geometry, acceleration structures and the raytracing pipeline.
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
