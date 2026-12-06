/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef VULKAN_DEVICE_HEADER_GUARD
#define VULKAN_DEVICE_HEADER_GUARD

#include <volk.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window;

namespace toyraygun
{
    // Owns the core Vulkan objects: instance, physical/logical device, queue, memory allocator,
    // per-frame command buffers and the render targets. This is the Vulkan counterpart of
    // D3D12Device. With a window the render targets are swapchain images, headless they're
    // offscreen images.
    class VulkanDevice
    {
        public:
            static const uint32_t kMaxFramesInFlight = 3;

            // The stage at which a frame's commands first touch the render target. With a window,
            // the submission waits here for the swapchain image to be acquired, so the renderer's
            // first barrier on the render target must use this as its source stage. Post processing
            // renders into it, so that's colour attachment output. Earlier stages (raytracing,
            // accumulate) don't wait on the acquire.
            static const VkPipelineStageFlags2 kRenderTargetFirstUseStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

            struct Image
            {
                VkImage image = VK_NULL_HANDLE;
                VkImageView view = VK_NULL_HANDLE; // Null for images only used as copy sources/destinations.
                VmaAllocation allocation = nullptr; // Null for swapchain images, which the swapchain owns.
                VkFormat format = VK_FORMAT_UNDEFINED;
                uint32_t width = 0;
                uint32_t height = 0;
            };

            struct Buffer
            {
                VkBuffer buffer = VK_NULL_HANDLE;
                VmaAllocation allocation = nullptr;
                VkDeviceSize size = 0;
                void* mappedData = nullptr;     // Only for buffers created with VMA_ALLOCATION_CREATE_MAPPED_BIT.
                VkDeviceAddress address = 0;    // GPU address, only for buffers created with VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT.
            };

            VulkanDevice();

            // window may be null to render headless. With enableRaytracing the raytracing extensions are enabled if the  GPU supports 
            // them (see isRaytracingEnabled()). Without it they're never enabled, so the software raytracing path is tested exactly 
            // as it runs on GPUs without them.
            bool init(SDL_Window* window, uint32_t width, uint32_t height, bool enableValidation, bool enableRaytracing);
            void destroy();
            bool isHeadless() const { return m_window == nullptr; }

            // Whether the selected GPU supports hardware raytracing, and whether it's enabled on the
            // device. Only when enabled can the raytracing extensions' functions, stages and types be used.
            bool isRaytracingSupported() const { return m_raytracingSupported; }
            bool isRaytracingEnabled() const { return m_raytracingEnabled; }

            enum class SwapchainStatus { Ready, Unavailable, Error };
            // Updates the windowed render target before the renderer builds the frame and its UI.
            SwapchainStatus updateSwapchain();

            // Frame loop.
            // beginFrame() waits until this frame slot's previous submission has finished, acquires a
            // swapchain image when windowed, and returns the frame's command buffer in the recording
            // state. It returns VK_NULL_HANDLE if the frame should be skipped (e.g. window minimized).
            VkCommandBuffer beginFrame();
            // endFrame() submits the frame and presents it when windowed. The render target's current
            // layout and its last access are needed to transition it for presentation.
            void endFrame(VkImageLayout renderTargetLayout, VkPipelineStageFlags2 lastStage, VkAccessFlags2 lastAccess);
            void waitIdle();

            // One-off command submission, e.g. for uploads. endImmediate() blocks until the GPU is done.
            VkCommandBuffer beginImmediate();
            bool endImmediate();

            // Resource helpers backed by VMA.
            bool createImage(Image& image, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, const char* name);
            void destroyImage(Image& image);
            // minAlignment: alignment of the buffer's memory (and so its device address) beyond what
            // Vulkan requires anyway, e.g. for acceleration structure scratch buffers.
            bool createBuffer(Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage, VmaAllocationCreateFlags allocationFlags, const char* name, VkDeviceSize minAlignment = 0);
            void destroyBuffer(Buffer& buffer);

            // Upload helpers for data that's written once and then only read by the GPU. Both copy
            // through a temporary staging buffer and block until done. The data ends up in GPU local
            // memory, and the dst stage/access say how it will be read so the copy can be made visible.
            bool createBufferFromData(Buffer& buffer, const void* data, VkDeviceSize size, VkBufferUsageFlags usage, const char* name,
                                      VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess, VkDeviceSize minAlignment = 0);
            bool uploadImage(Image& image, const void* data, VkDeviceSize size, VkImageLayout finalLayout, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);

            // Names objects for validation messages and GPU debuggers (no-op without validation).
            void setObjectName(VkObjectType type, uint64_t handle, const char* name);

            // Accessors
            VkInstance getInstance() const { return m_instance; }
            VkPhysicalDevice getPhysicalDevice() const { return m_physicalDevice; }
            VkDevice getDevice() const { return m_device; }
            VkQueue getQueue() const { return m_queue; }
            uint32_t getQueueFamily() const { return m_queueFamily; }
            VmaAllocator getAllocator() const { return m_allocator; }
            uint32_t getFrameSlot() const { return m_frameSlot; }
            Image& getRenderTarget() { return isHeadless() ? m_renderTargets[m_frameSlot] : m_swapchainImages[m_swapchainImageIndex]; }
            VkExtent2D getRenderTargetExtent() const { return m_renderTargetExtent; }
            VkFormat getRenderTargetFormat() const { return m_renderTargetFormat; }
            const VkPhysicalDeviceRayTracingPipelinePropertiesKHR& getRayTracingProperties() const { return m_rayTracingProperties; }
            const VkPhysicalDeviceAccelerationStructurePropertiesKHR& getAccelerationStructureProperties() const { return m_accelerationStructureProperties; }

        private:
            bool createInstance(bool enableValidation);
            bool createSurface();
            bool selectPhysicalDevice();
            bool checkPhysicalDevice(VkPhysicalDevice physicalDevice, uint32_t& queueFamilyOut, std::string& reasonOut);
            bool checkRaytracingSupport(VkPhysicalDevice physicalDevice);
            bool createDevice();
            bool createAllocator();
            bool createFrameResources();
            bool createRenderTargets();

            // A retired swapchain keeps the semaphores that may still be in use by presentation.
            struct RetiredSwapchain
            {
                VkSwapchainKHR handle;
                std::vector<VkSemaphore> presentSemaphores;
            };
            bool createSwapchain(VkExtent2D drawableExtent);
            void destroySwapchainImages();
            void destroyRetiredSwapchains(std::vector<RetiredSwapchain>& swapchains);

            static VKAPI_ATTR VkBool32 VKAPI_CALL debugMessageCallback(
                VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                VkDebugUtilsMessageTypeFlagsEXT types,
                const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
                void* userData);

            // Core objects
            SDL_Window* m_window;
            VkInstance m_instance;
            VkDebugUtilsMessengerEXT m_debugMessenger;
            bool m_debugUtilsEnabled;
            VkSurfaceKHR m_surface;
            VkPhysicalDevice m_physicalDevice;
            VkDevice m_device;
            uint32_t m_queueFamily;
            VkQueue m_queue;
            VmaAllocator m_allocator;
            std::vector<const char*> m_deviceExtensions;
            bool m_raytracingRequested;
            bool m_raytracingSupported;
            bool m_raytracingEnabled;

            VkPhysicalDeviceRayTracingPipelinePropertiesKHR m_rayTracingProperties;
            VkPhysicalDeviceAccelerationStructurePropertiesKHR m_accelerationStructureProperties;

            // Per frame in flight
            VkCommandPool m_commandPool;
            VkCommandBuffer m_commandBuffers[kMaxFramesInFlight];
            VkFence m_frameFences[kMaxFramesInFlight];
            VkSemaphore m_imageAcquiredSemaphores[kMaxFramesInFlight];
            uint32_t m_frameSlot;

            // Immediate submission
            VkCommandPool m_immediateCommandPool;
            VkCommandBuffer m_immediateCommandBuffer;
            VkFence m_immediateFence;

            // Render targets
            VkExtent2D m_renderTargetExtent;
            VkFormat m_renderTargetFormat;
            Image m_renderTargets[kMaxFramesInFlight]; // Headless only.

            // Swapchain (windowed only)
            VkSwapchainKHR m_swapchain;
            VkPresentModeKHR m_presentMode;
            std::vector<Image> m_swapchainImages;
            // Signaled when rendering to a swapchain image finishes, presentation waits on it. One per
            // image rather than per frame slot: presentation has no completion signal, so a semaphore
            // is only known to be free again once its image is re-acquired.
            std::vector<VkSemaphore> m_renderFinishedSemaphores;
            uint32_t m_swapchainImageIndex;
            bool m_swapchainDirty;
            VkExtent2D m_swapchainDrawableExtent;
            uint32_t m_firstPresentedImage;
            std::vector<RetiredSwapchain> m_retiredSwapchains;
            std::vector<RetiredSwapchain> m_retiredAfterFrame[kMaxFramesInFlight];

            // Validation message counts, reported on destroy.
            uint32_t m_validationErrors;
            uint32_t m_validationWarnings;
    };
}

#endif // VULKAN_DEVICE_HEADER_GUARD
