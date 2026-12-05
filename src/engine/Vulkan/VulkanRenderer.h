/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef VULKAN_RENDERER_HEADER_GUARD
#define VULKAN_RENDERER_HEADER_GUARD

#include "engine/Renderer.h"
#include "engine/Vulkan/VulkanDevice.h"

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
