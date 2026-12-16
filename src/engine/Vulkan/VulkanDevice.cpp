/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "VulkanDevice.h"
#include "VulkanUtilities.h"

// After volk.h, so SDL uses its Vulkan handle types.
#include <SDL_vulkan.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <iterator>
#include <utility>

using namespace toyraygun;

static const char* kValidationLayerName = "VK_LAYER_KHRONOS_validation";

// Device extensions needed for hardware raytracing. Optional: without them we trace rays in software.
static const char* kRaytracingDeviceExtensions[] =
{
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, // Required by VK_KHR_acceleration_structure.
};

static bool hasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    for (const VkExtensionProperties& extension : extensions)
    {
        if (strcmp(extension.extensionName, name) == 0)
        {
            return true;
        }
    }
    return false;
}

VulkanDevice::VulkanDevice() :
    m_window(nullptr),
    m_instance(VK_NULL_HANDLE),
    m_debugMessenger(VK_NULL_HANDLE),
    m_debugUtilsEnabled(false),
    m_surface(VK_NULL_HANDLE),
    m_physicalDevice(VK_NULL_HANDLE),
    m_device(VK_NULL_HANDLE),
    m_queueFamily(0),
    m_queue(VK_NULL_HANDLE),
    m_allocator(nullptr),
    m_raytracingRequested(false),
    m_raytracingSupported(false),
    m_raytracingEnabled(false),
    m_rayTracingProperties{},
    m_accelerationStructureProperties{},
    m_commandPool(VK_NULL_HANDLE),
    m_commandBuffers{},
    m_frameFences{},
    m_imageAcquiredSemaphores{},
    m_frameSlot(0),
    m_immediateCommandPool(VK_NULL_HANDLE),
    m_immediateCommandBuffer(VK_NULL_HANDLE),
    m_immediateFence(VK_NULL_HANDLE),
    m_renderTargetExtent{},
    m_renderTargetFormat(VK_FORMAT_R8G8B8A8_UNORM),
    m_swapchain(VK_NULL_HANDLE),
    m_presentMode(VK_PRESENT_MODE_FIFO_KHR),
    m_swapchainImageIndex(0),
    m_swapchainDirty(false),
    m_swapchainDrawableExtent{},
    m_firstPresentedImage(UINT32_MAX),
    m_validationErrors(0),
    m_validationWarnings(0)
{

}

bool VulkanDevice::init(SDL_Window* window, uint32_t width, uint32_t height, bool enableValidation, bool enableRaytracing)
{
    m_window = window;
    m_renderTargetExtent = { width, height };
    m_raytracingRequested = enableRaytracing;

    // The extensions every device needs. The raytracing ones are added in selectPhysicalDevice()
    // if they're requested and supported.
    m_deviceExtensions.clear();
    if (!isHeadless())
    {
        m_deviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    return createInstance(enableValidation)
        && createSurface()
        && selectPhysicalDevice()
        && createDevice()
        && createAllocator()
        && createFrameResources()
        && createRenderTargets();
}

void VulkanDevice::destroy()
{
    if (m_device != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(m_device);

        for (Image& renderTarget : m_renderTargets)
        {
            destroyImage(renderTarget);
        }

        destroySwapchainImages();
        if (m_swapchain != VK_NULL_HANDLE)
        {
            vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
            m_swapchain = VK_NULL_HANDLE;
        }

        for (VkSemaphore semaphore : m_renderFinishedSemaphores)
        {
            vkDestroySemaphore(m_device, semaphore, nullptr);
        }
        m_renderFinishedSemaphores.clear();
        destroyRetiredSwapchains(m_retiredSwapchains);

        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
        {
            destroyRetiredSwapchains(m_retiredAfterFrame[i]);
            vkDestroyFence(m_device, m_frameFences[i], nullptr);
            vkDestroySemaphore(m_device, m_imageAcquiredSemaphores[i], nullptr);
            m_frameFences[i] = VK_NULL_HANDLE;
            m_imageAcquiredSemaphores[i] = VK_NULL_HANDLE;
        }
        vkDestroyCommandPool(m_device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;

        vkDestroyFence(m_device, m_immediateFence, nullptr);
        vkDestroyCommandPool(m_device, m_immediateCommandPool, nullptr);
        m_immediateFence = VK_NULL_HANDLE;
        m_immediateCommandPool = VK_NULL_HANDLE;

        if (m_allocator != nullptr)
        {
            vmaDestroyAllocator(m_allocator);
            m_allocator = nullptr;
        }

        vkDestroyDevice(m_device, nullptr);
        m_device = VK_NULL_HANDLE;
    }

    if (m_surface != VK_NULL_HANDLE)
    {
        vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
        m_surface = VK_NULL_HANDLE;
    }

    if (m_debugMessenger != VK_NULL_HANDLE)
    {
        vkDestroyDebugUtilsMessengerEXT(m_instance, m_debugMessenger, nullptr);
        m_debugMessenger = VK_NULL_HANDLE;
    }

    if (m_instance != VK_NULL_HANDLE)
    {
        vkDestroyInstance(m_instance, nullptr);
        m_instance = VK_NULL_HANDLE;
    }

    if (m_debugUtilsEnabled)
    {
        std::cout << "Vulkan validation: " << m_validationErrors << " errors, " << m_validationWarnings << " warnings." << std::endl;
    }
}

// ---------------------------------------------------------------------------------------------
// Instance and surface
// ---------------------------------------------------------------------------------------------

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDevice::debugMessageCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
    void* userData)
{
    VulkanDevice* device = (VulkanDevice*)userData;

    const char* label = "info";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    {
        label = "error";
        device->m_validationErrors++;
    }
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    {
        label = "warning";
        device->m_validationWarnings++;
    }

    std::cerr << "[Vulkan " << label << "] " << callbackData->pMessage << std::endl;

    // Returning VK_FALSE lets the call that triggered the message continue.
    return VK_FALSE;
}

bool VulkanDevice::createInstance(bool enableValidation)
{
    // volk loads the Vulkan loader (vulkan-1.dll / libvulkan.so.1) at runtime.
    if (volkInitialize() != VK_SUCCESS)
    {
        std::cerr << "Vulkan loader not found. Is a Vulkan driver installed?" << std::endl;
        return false;
    }

    uint32_t instanceVersion = volkGetInstanceVersion();
    if (instanceVersion < VK_API_VERSION_1_3)
    {
        std::cerr << "Vulkan 1.3 is required, the loader supports " << VK_API_VERSION_MAJOR(instanceVersion) << "."
                  << VK_API_VERSION_MINOR(instanceVersion) << "." << std::endl;
        return false;
    }

    std::vector<const char*> layers;
    std::vector<const char*> extensions;

    // With a window, SDL tells us which surface extensions the platform needs
    // (VK_KHR_surface plus VK_KHR_win32_surface, VK_KHR_xlib_surface, etc).
    if (!isHeadless())
    {
        unsigned int count = 0;
        if (!SDL_Vulkan_GetInstanceExtensions(m_window, &count, nullptr))
        {
            std::cerr << "SDL_Vulkan_GetInstanceExtensions failed: " << SDL_GetError() << std::endl;
            return false;
        }
        extensions.resize(count);
        SDL_Vulkan_GetInstanceExtensions(m_window, &count, extensions.data());
    }

    // Validation layer (from the Vulkan SDK) and debug messages.
    bool useValidation = false;
    bool useSyncValidation = false;
    if (enableValidation)
    {
        uint32_t layerCount = 0;
        vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
        std::vector<VkLayerProperties> availableLayers(layerCount);
        vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());

        for (const VkLayerProperties& layer : availableLayers)
        {
            if (strcmp(layer.layerName, kValidationLayerName) == 0)
            {
                useValidation = true;
            }
        }

        if (useValidation)
        {
            layers.push_back(kValidationLayerName);
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

            // VK_EXT_validation_features is provided by the validation layer and lets us turn on
            // synchronization validation, which catches missing or incorrect barriers.
            uint32_t extensionCount = 0;
            vkEnumerateInstanceExtensionProperties(kValidationLayerName, &extensionCount, nullptr);
            std::vector<VkExtensionProperties> layerExtensions(extensionCount);
            vkEnumerateInstanceExtensionProperties(kValidationLayerName, &extensionCount, layerExtensions.data());

            if (hasExtension(layerExtensions, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME))
            {
                extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
                useSyncValidation = true;
            }
        }
        else
        {
            std::cout << "Warning: Vulkan validation requested but " << kValidationLayerName
                      << " was not found. Install the Vulkan SDK to enable it." << std::endl;
        }
    }

    VkApplicationInfo appInfo = {};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "Toy Raygun";
    appInfo.applicationVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.pEngineName = "Toy Raygun";
    appInfo.engineVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledLayerCount = (uint32_t)layers.size();
    createInfo.ppEnabledLayerNames = layers.data();
    createInfo.enabledExtensionCount = (uint32_t)extensions.size();
    createInfo.ppEnabledExtensionNames = extensions.data();

    VkDebugUtilsMessengerCreateInfoEXT messengerInfo = {};
    messengerInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messengerInfo.pfnUserCallback = debugMessageCallback;
    messengerInfo.pUserData = this;

    VkValidationFeatureEnableEXT enabledValidationFeatures[] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT };
    VkValidationFeaturesEXT validationFeatures = {};
    validationFeatures.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    validationFeatures.enabledValidationFeatureCount = 1;
    validationFeatures.pEnabledValidationFeatures = enabledValidationFeatures;

    if (useValidation)
    {
        // Chaining the messenger info also reports messages from vkCreateInstance/vkDestroyInstance.
        createInfo.pNext = &messengerInfo;
        if (useSyncValidation)
        {
            validationFeatures.pNext = &messengerInfo;
            createInfo.pNext = &validationFeatures;
        }
    }

    VK_CHECK(vkCreateInstance(&createInfo, nullptr, &m_instance));
    volkLoadInstance(m_instance);

    if (useValidation)
    {
        VK_CHECK(vkCreateDebugUtilsMessengerEXT(m_instance, &messengerInfo, nullptr, &m_debugMessenger));
        m_debugUtilsEnabled = true;
        std::cout << "Vulkan validation enabled" << (useSyncValidation ? " (with synchronization validation)." : ".") << std::endl;
    }

    return true;
}

bool VulkanDevice::createSurface()
{
    if (isHeadless())
    {
        return true;
    }

    // The surface is the Vulkan side of the native window (HWND, X11/Wayland window, ...).
    if (!SDL_Vulkan_CreateSurface(m_window, m_instance, &m_surface))
    {
        std::cerr << "SDL_Vulkan_CreateSurface failed: " << SDL_GetError() << std::endl;
        return false;
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// Physical device
// ---------------------------------------------------------------------------------------------

bool VulkanDevice::checkPhysicalDevice(VkPhysicalDevice physicalDevice, uint32_t& queueFamilyOut, std::string& reasonOut)
{
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physicalDevice, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_3)
    {
        reasonOut = "Vulkan 1.3 not supported";
        return false;
    }

    // Extensions
    uint32_t extensionCount = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, extensions.data());

    for (const char* required : m_deviceExtensions)
    {
        if (!hasExtension(extensions, required))
        {
            reasonOut = std::string("missing extension ") + required;
            return false;
        }
    }

    // Core features, the raytracing ones are checked separately in checkRaytracingSupport().
    VkPhysicalDeviceVulkan13Features features13 = {};
    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

    VkPhysicalDeviceVulkan12Features features12 = {};
    features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features12.pNext = &features13;

    VkPhysicalDeviceFeatures2 features = {};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &features12;

    vkGetPhysicalDeviceFeatures2(physicalDevice, &features);

    struct { VkBool32 supported; const char* name; } requiredFeatures[] =
    {
        { features12.bufferDeviceAddress,                       "bufferDeviceAddress" },
        { features12.scalarBlockLayout,                         "scalarBlockLayout" },
        { features12.runtimeDescriptorArray,                    "runtimeDescriptorArray" },
        { features12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing" },
        { features12.descriptorBindingPartiallyBound,           "descriptorBindingPartiallyBound" },
        { features13.synchronization2,                          "synchronization2" },
        { features13.dynamicRendering,                          "dynamicRendering" },
    };

    for (const auto& feature : requiredFeatures)
    {
        if (!feature.supported)
        {
            reasonOut = std::string("missing feature ") + feature.name;
            return false;
        }
    }

    // A queue family that supports graphics and compute (which implies transfer), and can
    // present to the window if there is one.
    uint32_t queueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, queueFamilies.data());

    for (uint32_t i = 0; i < queueFamilyCount; ++i)
    {
        VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if ((queueFamilies[i].queueFlags & required) != required)
        {
            continue;
        }

        if (!isHeadless())
        {
            VkBool32 presentSupported = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, i, m_surface, &presentSupported);
            if (!presentSupported)
            {
                continue;
            }
        }

        queueFamilyOut = i;
        return true;
    }

    reasonOut = isHeadless() ? "no graphics + compute queue family" : "no graphics + compute queue family that can present to the window";
    return false;
}

// Whether the device supports the extensions and features hardware raytracing needs.
bool VulkanDevice::checkRaytracingSupport(VkPhysicalDevice physicalDevice)
{
    uint32_t extensionCount = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, extensions.data());

    for (const char* required : kRaytracingDeviceExtensions)
    {
        if (!hasExtension(extensions, required))
        {
            return false;
        }
    }

    // Features. Only queried once we know the extensions providing them are supported.
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingFeatures = {};
    rayTracingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;

    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures = {};
    accelerationStructureFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    accelerationStructureFeatures.pNext = &rayTracingFeatures;

    VkPhysicalDeviceFeatures2 features = {};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &accelerationStructureFeatures;

    vkGetPhysicalDeviceFeatures2(physicalDevice, &features);

    return accelerationStructureFeatures.accelerationStructure && rayTracingFeatures.rayTracingPipeline;
}

bool VulkanDevice::selectPhysicalDevice()
{
    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr);
    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data());

    // Take the first suitable device with the best score: discrete GPUs over others and, when
    // raytracing is requested, GPUs that support it over that.
    VkPhysicalDevice selected = VK_NULL_HANDLE;
    uint32_t selectedQueueFamily = 0;
    bool selectedRaytracing = false;
    int selectedScore = -1;

    for (VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(device, &properties);

        uint32_t queueFamily = 0;
        std::string reason;
        if (!checkPhysicalDevice(device, queueFamily, reason))
        {
            std::cout << "Skipping Vulkan device " << properties.deviceName << ": " << reason << "." << std::endl;
            continue;
        }

        const bool isDiscrete = (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
        const bool supportsRaytracing = checkRaytracingSupport(device);
        const int score = ((m_raytracingRequested && supportsRaytracing) ? 2 : 0) + (isDiscrete ? 1 : 0);
        if (score > selectedScore)
        {
            selected = device;
            selectedQueueFamily = queueFamily;
            selectedRaytracing = supportsRaytracing;
            selectedScore = score;
        }
    }

    if (selected == VK_NULL_HANDLE)
    {
        std::cerr << "ERROR: No Vulkan device supports the required Vulkan 1.3 features." << std::endl;
        return false;
    }

    m_physicalDevice = selected;
    m_queueFamily = selectedQueueFamily;
    m_raytracingSupported = selectedRaytracing;
    m_raytracingEnabled = m_raytracingRequested && m_raytracingSupported;

    VkPhysicalDeviceProperties2 properties = {};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;

    if (m_raytracingEnabled)
    {
        m_deviceExtensions.insert(m_deviceExtensions.end(), std::begin(kRaytracingDeviceExtensions), std::end(kRaytracingDeviceExtensions));

        // Raytracing properties needed later for shader binding tables and acceleration structure builds.
        m_rayTracingProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
        m_accelerationStructureProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        m_accelerationStructureProperties.pNext = &m_rayTracingProperties;
        properties.pNext = &m_accelerationStructureProperties;
    }

    vkGetPhysicalDeviceProperties2(m_physicalDevice, &properties);

    // Don't keep pointers into this function's stack.
    m_accelerationStructureProperties.pNext = nullptr;

    std::cout << "Vulkan device: " << properties.properties.deviceName << " (Vulkan "
              << VK_API_VERSION_MAJOR(properties.properties.apiVersion) << "."
              << VK_API_VERSION_MINOR(properties.properties.apiVersion) << "."
              << VK_API_VERSION_PATCH(properties.properties.apiVersion) << ")"
              << ", hardware raytracing " << (m_raytracingEnabled ? "enabled" : (m_raytracingSupported ? "supported but not enabled" : "not supported"))
              << std::endl;

    return true;
}

// ---------------------------------------------------------------------------------------------
// Logical device and allocator
// ---------------------------------------------------------------------------------------------

bool VulkanDevice::createDevice()
{
    float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo = {};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = m_queueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &queuePriority;

    // Enable only the features we use, all of which were checked in checkPhysicalDevice() and
    // checkRaytracingSupport(). The raytracing ones only if raytracing is enabled.
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingFeatures = {};
    rayTracingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
    rayTracingFeatures.rayTracingPipeline = VK_TRUE;

    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures = {};
    accelerationStructureFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    accelerationStructureFeatures.pNext = &rayTracingFeatures;
    accelerationStructureFeatures.accelerationStructure = VK_TRUE;

    VkPhysicalDeviceVulkan13Features features13 = {};
    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features13.pNext = m_raytracingEnabled ? &accelerationStructureFeatures : nullptr;
    features13.synchronization2 = VK_TRUE;  // vkCmdPipelineBarrier2 and friends.
    features13.dynamicRendering = VK_TRUE;  // Render without VkRenderPass/VkFramebuffer objects.

    VkPhysicalDeviceVulkan12Features features12 = {};
    features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features12.pNext = &features13;
    features12.bufferDeviceAddress = VK_TRUE; // GPU pointers, used by acceleration structures and shader binding tables.
    features12.scalarBlockLayout = VK_TRUE;   // D3D style buffer layouts, see -fvk-use-dx-layout in VulkanShader.

    // Bindless scene textures: an array without a fixed size in the shader, indexed with a different
    // texture per ray, whose descriptors beyond the scene's texture count are never written.
    features12.runtimeDescriptorArray = VK_TRUE;
    features12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    features12.descriptorBindingPartiallyBound = VK_TRUE;

    VkPhysicalDeviceFeatures2 features = {};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &features12;

    VkDeviceCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    createInfo.pNext = &features;
    createInfo.queueCreateInfoCount = 1;
    createInfo.pQueueCreateInfos = &queueInfo;
    createInfo.enabledExtensionCount = (uint32_t)m_deviceExtensions.size();
    createInfo.ppEnabledExtensionNames = m_deviceExtensions.data();

    VK_CHECK(vkCreateDevice(m_physicalDevice, &createInfo, nullptr, &m_device));

    // Load device level function pointers directly from the driver, skipping the loader's dispatch.
    volkLoadDevice(m_device);

    vkGetDeviceQueue(m_device, m_queueFamily, 0, &m_queue);
    setObjectName(VK_OBJECT_TYPE_QUEUE, (uint64_t)m_queue, "Main queue");

    return true;
}

bool VulkanDevice::createAllocator()
{
    VmaAllocatorCreateInfo createInfo = {};
    createInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    createInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    createInfo.instance = m_instance;
    createInfo.physicalDevice = m_physicalDevice;
    createInfo.device = m_device;

    // VMA needs the function pointers volk loaded.
    VmaVulkanFunctions functions = {};
    VK_CHECK(vmaImportVulkanFunctionsFromVolk(&createInfo, &functions));
    createInfo.pVulkanFunctions = &functions;

    VK_CHECK(vmaCreateAllocator(&createInfo, &m_allocator));
    return true;
}

// ---------------------------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------------------------

bool VulkanDevice::createFrameResources()
{
    // Per frame command buffers, reset individually each time their frame slot comes around.
    VkCommandPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = m_queueFamily;
    VK_CHECK(vkCreateCommandPool(m_device, &poolInfo, nullptr, &m_commandPool));

    VkCommandBufferAllocateInfo allocateInfo = {};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = m_commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = kMaxFramesInFlight;
    VK_CHECK(vkAllocateCommandBuffers(m_device, &allocateInfo, m_commandBuffers));

    // Fences start signaled so the first wait on each frame slot returns immediately.
    VkFenceCreateInfo fenceInfo = {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    VkSemaphoreCreateInfo semaphoreInfo = {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
    {
        VK_CHECK(vkCreateFence(m_device, &fenceInfo, nullptr, &m_frameFences[i]));

        // Signaled by the presentation engine when an acquired swapchain image is ready to render to.
        // Per frame slot: the frame fence guarantees the submission that waited on it has finished.
        VK_CHECK(vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, &m_imageAcquiredSemaphores[i]));
    }

    // Immediate submission resources.
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    VK_CHECK(vkCreateCommandPool(m_device, &poolInfo, nullptr, &m_immediateCommandPool));

    allocateInfo.commandPool = m_immediateCommandPool;
    allocateInfo.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(m_device, &allocateInfo, &m_immediateCommandBuffer));

    fenceInfo.flags = 0;
    VK_CHECK(vkCreateFence(m_device, &fenceInfo, nullptr, &m_immediateFence));

    return true;
}

bool VulkanDevice::createRenderTargets()
{
    if (!isHeadless())
    {
        return updateSwapchain() != SwapchainStatus::Error;
    }

    // Headless: offscreen images stand in for swapchain images, one per frame in flight.
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
    {
        std::string name = "Render target " + std::to_string(i);
        // Rendered to by post processing, then copied from for frame capture.
        VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (!createImage(m_renderTargets[i], m_renderTargetExtent.width, m_renderTargetExtent.height, m_renderTargetFormat, usage, name.c_str()))
        {
            return false;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// Swapchain
// ---------------------------------------------------------------------------------------------

VulkanDevice::SwapchainStatus VulkanDevice::updateSwapchain()
{
    if (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED)
    {
        return SwapchainStatus::Unavailable;
    }

    int width = 0;
    int height = 0;
    SDL_Vulkan_GetDrawableSize(m_window, &width, &height);
    if (width <= 0 || height <= 0)
    {
        return SwapchainStatus::Unavailable;
    }

    const VkExtent2D drawableExtent = { (uint32_t)width, (uint32_t)height };
    if (m_swapchain == VK_NULL_HANDLE || m_swapchainDirty ||
        drawableExtent.width != m_swapchainDrawableExtent.width ||
        drawableExtent.height != m_swapchainDrawableExtent.height)
    {
        if (!createSwapchain(drawableExtent))
        {
            return m_swapchainDirty ? SwapchainStatus::Unavailable : SwapchainStatus::Error;
        }
        m_swapchainDrawableExtent = drawableExtent;
    }
    return SwapchainStatus::Ready;
}

bool VulkanDevice::createSwapchain(VkExtent2D drawableExtent)
{
    const bool wasDirty = m_swapchainDirty;
    m_swapchainDirty = false;

    VkSurfaceCapabilitiesKHR capabilities;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physicalDevice, m_surface, &capabilities));

    // The surface usually dictates the extent, 0xFFFFFFFF means we choose (some Wayland compositors).
    VkExtent2D extent = capabilities.currentExtent;
    if (extent.width == UINT32_MAX)
    {
        extent.width = std::clamp(drawableExtent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
        extent.height = std::clamp(drawableExtent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
    }

    // Minimized: there's nothing to present to. Try again on a later frame.
    if (extent.width == 0 || extent.height == 0)
    {
        m_swapchainDirty = true;
        return false;
    }
    if (m_swapchain != VK_NULL_HANDLE && !wasDirty &&
        extent.width == m_renderTargetExtent.width && extent.height == m_renderTargetExtent.height)
    {
        return true;
    }

    // Post processing renders into the swapchain images. Color attachment usage is the only one
    // every platform is guaranteed to support.
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    // Format: 8 bit UNORM, since the post-processing shader does its own sRGB conversion (same as D3D12).
    uint32_t formatCount = 0;
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &formatCount, nullptr));
    if (formatCount == 0)
    {
        std::cerr << "Vulkan surface has no supported formats." << std::endl;
        return false;
    }
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &formatCount, formats.data()));

    VkSurfaceFormatKHR surfaceFormat = formats[0];
    for (const VkSurfaceFormatKHR& format : formats)
    {
        if ((format.format == VK_FORMAT_B8G8R8A8_UNORM || format.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            surfaceFormat = format;
            break;
        }
    }

    // Present mode: like D3D12's tearing mode, don't wait for vsync if we can avoid it so the image
    // converges as fast as possible. IMMEDIATE may tear, MAILBOX doesn't but drops frames, FIFO
    // (vsync) is always supported.
    uint32_t presentModeCount = 0;
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &presentModeCount, nullptr));
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &presentModeCount, presentModes.data()));

    m_presentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (VkPresentModeKHR preferred : { VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR })
    {
        if (std::find(presentModes.begin(), presentModes.end(), preferred) != presentModes.end())
        {
            m_presentMode = preferred;
            break;
        }
    }

    // One more image than the minimum so we don't have to wait on the presentation engine to acquire.
    uint32_t imageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0)
    {
        imageCount = std::min(imageCount, capabilities.maxImageCount);
    }

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(capabilities.supportedCompositeAlpha & compositeAlpha))
    {
        // Some platforms only support INHERIT etc, take the lowest supported bit.
        compositeAlpha = (VkCompositeAlphaFlagBitsKHR)(capabilities.supportedCompositeAlpha & ~(capabilities.supportedCompositeAlpha - 1));
    }

    VkSwapchainCreateInfoKHR createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = m_surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = usage;
    createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createInfo.preTransform = capabilities.currentTransform;
    createInfo.compositeAlpha = compositeAlpha;
    createInfo.presentMode = m_presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = m_swapchain;

    // Wait for drawing to finish before releasing views and replacing the renderer's output images.
    // The presentation engine can still hold the swapchain and its present-wait semaphores.
    waitIdle();
    for (auto& swapchains : m_retiredAfterFrame)
    {
        destroyRetiredSwapchains(swapchains);
    }
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkResult result = vkCreateSwapchainKHR(m_device, &createInfo, nullptr, &swapchain);
    if (m_swapchain != VK_NULL_HANDLE)
    {
        // Passing oldSwapchain retires it even if creation fails.
        destroySwapchainImages();
        m_retiredSwapchains.push_back({ m_swapchain, std::move(m_renderFinishedSemaphores) });
        m_renderFinishedSemaphores.clear();
    }
    m_swapchain = VK_NULL_HANDLE;
    m_firstPresentedImage = UINT32_MAX;
    if (result != VK_SUCCESS)
    {
        std::cerr << "Failed to create Vulkan swapchain: " << vkResultToString(result) << std::endl;
        return false;
    }
    m_swapchain = swapchain;

    // The swapchain owns its images, we only create views of them.
    uint32_t swapchainImageCount = 0;
    VK_CHECK(vkGetSwapchainImagesKHR(m_device, m_swapchain, &swapchainImageCount, nullptr));
    std::vector<VkImage> images(swapchainImageCount);
    VK_CHECK(vkGetSwapchainImagesKHR(m_device, m_swapchain, &swapchainImageCount, images.data()));

    m_swapchainImages.resize(swapchainImageCount);
    for (uint32_t i = 0; i < swapchainImageCount; ++i)
    {
        Image& image = m_swapchainImages[i];
        image.image = images[i];
        image.format = surfaceFormat.format;
        image.width = extent.width;
        image.height = extent.height;

        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = image.format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.layerCount = 1;
        VK_CHECK(vkCreateImageView(m_device, &viewInfo, nullptr, &image.view));

        std::string name = "Swapchain image " + std::to_string(i);
        setObjectName(VK_OBJECT_TYPE_IMAGE, (uint64_t)image.image, name.c_str());
        setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)image.view, name.c_str());
    }

    // Each generation has its own semaphore for each presentable image.
    VkSemaphoreCreateInfo semaphoreInfo = {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    while (m_renderFinishedSemaphores.size() < swapchainImageCount)
    {
        VkSemaphore semaphore = VK_NULL_HANDLE;
        VK_CHECK(vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, &semaphore));
        m_renderFinishedSemaphores.push_back(semaphore);
    }

    m_renderTargetExtent = extent;
    m_renderTargetFormat = surfaceFormat.format;

    static const char* presentModeNames[] = { "immediate", "mailbox", "fifo", "fifo relaxed" };
    std::cout << "Vulkan swapchain: " << extent.width << "x" << extent.height << ", " << swapchainImageCount << " images, "
              << (m_presentMode <= VK_PRESENT_MODE_FIFO_RELAXED_KHR ? presentModeNames[m_presentMode] : "other")
              << " present mode." << std::endl;

    return true;
}

void VulkanDevice::destroySwapchainImages()
{
    for (Image& image : m_swapchainImages)
    {
        vkDestroyImageView(m_device, image.view, nullptr);
    }
    m_swapchainImages.clear();
}

void VulkanDevice::destroyRetiredSwapchains(std::vector<RetiredSwapchain>& swapchains)
{
    for (const RetiredSwapchain& swapchain : swapchains)
    {
        vkDestroySwapchainKHR(m_device, swapchain.handle, nullptr);
        for (VkSemaphore semaphore : swapchain.presentSemaphores)
        {
            vkDestroySemaphore(m_device, semaphore, nullptr);
        }
    }
    swapchains.clear();
}

// ---------------------------------------------------------------------------------------------
// Frame loop
// ---------------------------------------------------------------------------------------------

VkCommandBuffer VulkanDevice::beginFrame()
{
    // Wait until the GPU has finished the last submission that used this frame slot. The fence
    // isn't reset until we know this frame will be submitted, otherwise a skipped frame would
    // leave it unsignaled and the next wait on it would never return.
    VkFence fence = m_frameFences[m_frameSlot];
    VK_CHECK_FATAL(vkWaitForFences(m_device, 1, &fence, VK_TRUE, UINT64_MAX));

    if (!isHeadless())
    {
        destroyRetiredSwapchains(m_retiredAfterFrame[m_frameSlot]);
        if (m_swapchainDirty || m_swapchain == VK_NULL_HANDLE)
        {
            return VK_NULL_HANDLE;
        }

        VkResult result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, m_imageAcquiredSemaphores[m_frameSlot],
                                                VK_NULL_HANDLE, &m_swapchainImageIndex);
        if (result == VK_ERROR_OUT_OF_DATE_KHR)
        {
            // e.g. the window was resized. The semaphore wasn't signaled, so just skip this frame.
            m_swapchainDirty = true;
            return VK_NULL_HANDLE;
        }
        else if (result == VK_SUBOPTIMAL_KHR)
        {
            // Still presentable (and the semaphore will be signaled), recreate after this frame.
            m_swapchainDirty = true;
        }
        else
        {
            VK_CHECK_FATAL(result);
        }

        if (m_swapchainImageIndex == m_firstPresentedImage)
        {
            // Reacquiring the first presented image proves the previous swapchains are no longer
            // presented once the acquire semaphore has been waited on. This frame's submission
            // waits on it, so its fence tells us when the retired swapchains can be destroyed.
            m_retiredAfterFrame[m_frameSlot].swap(m_retiredSwapchains);
            m_firstPresentedImage = UINT32_MAX;
        }
    }

    VK_CHECK_FATAL(vkResetFences(m_device, 1, &fence));

    VkCommandBuffer cmd = m_commandBuffers[m_frameSlot];
    VK_CHECK_FATAL(vkResetCommandBuffer(cmd, 0));

    VkCommandBufferBeginInfo beginInfo = {};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK_FATAL(vkBeginCommandBuffer(cmd, &beginInfo));

    return cmd;
}

void VulkanDevice::endFrame(VkImageLayout renderTargetLayout, VkPipelineStageFlags2 lastStage, VkAccessFlags2 lastAccess)
{
    VkCommandBuffer cmd = m_commandBuffers[m_frameSlot];

    if (!isHeadless())
    {
        // Hand the image over to the presentation engine. Presentation waits on the render finished
        // semaphore signaled below (at ALL_COMMANDS), so no destination access is needed.
        imageBarrier(cmd, getRenderTarget().image,
            renderTargetLayout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            lastStage, lastAccess,
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
    }

    VK_CHECK_FATAL(vkEndCommandBuffer(cmd));

    VkCommandBufferSubmitInfo commandBufferInfo = {};
    commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    commandBufferInfo.commandBuffer = cmd;

    VkSubmitInfo2 submitInfo = {};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submitInfo.commandBufferInfoCount = 1;
    submitInfo.pCommandBufferInfos = &commandBufferInfo;

    VkSemaphoreSubmitInfo waitInfo = {};
    VkSemaphoreSubmitInfo signalInfo = {};
    if (!isHeadless())
    {
        // Work at or after kRenderTargetFirstUseStage waits for the swapchain image to be acquired,
        // anything earlier in the frame (e.g. raytracing) can start straight away.
        waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        waitInfo.semaphore = m_imageAcquiredSemaphores[m_frameSlot];
        waitInfo.stageMask = kRenderTargetFirstUseStage;
        submitInfo.waitSemaphoreInfoCount = 1;
        submitInfo.pWaitSemaphoreInfos = &waitInfo;

        signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        signalInfo.semaphore = m_renderFinishedSemaphores[m_swapchainImageIndex];
        signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        submitInfo.signalSemaphoreInfoCount = 1;
        submitInfo.pSignalSemaphoreInfos = &signalInfo;
    }

    // The fence signals when this frame's work completes, beginFrame() waits on it next time around.
    VK_CHECK_FATAL(vkQueueSubmit2(m_queue, 1, &submitInfo, m_frameFences[m_frameSlot]));

    if (!isHeadless())
    {
        VkPresentInfoKHR presentInfo = {};
        presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &m_renderFinishedSemaphores[m_swapchainImageIndex];
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &m_swapchain;
        presentInfo.pImageIndices = &m_swapchainImageIndex;

        VkResult result = vkQueuePresentKHR(m_queue, &presentInfo);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
        {
            m_swapchainDirty = true;
        }
        else
        {
            VK_CHECK_FATAL(result);
        }
        if (result != VK_ERROR_OUT_OF_DATE_KHR && m_firstPresentedImage == UINT32_MAX && !m_retiredSwapchains.empty())
        {
            m_firstPresentedImage = m_swapchainImageIndex;
        }
    }

    m_frameSlot = (m_frameSlot + 1) % kMaxFramesInFlight;
}

void VulkanDevice::waitIdle()
{
    if (m_device != VK_NULL_HANDLE)
    {
        VK_CHECK_FATAL(vkDeviceWaitIdle(m_device));
    }
}

VkCommandBuffer VulkanDevice::beginImmediate()
{
    VK_CHECK_FATAL(vkResetCommandPool(m_device, m_immediateCommandPool, 0));

    VkCommandBufferBeginInfo beginInfo = {};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK_FATAL(vkBeginCommandBuffer(m_immediateCommandBuffer, &beginInfo));

    return m_immediateCommandBuffer;
}

bool VulkanDevice::endImmediate()
{
    VK_CHECK(vkEndCommandBuffer(m_immediateCommandBuffer));

    VkCommandBufferSubmitInfo commandBufferInfo = {};
    commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    commandBufferInfo.commandBuffer = m_immediateCommandBuffer;

    VkSubmitInfo2 submitInfo = {};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submitInfo.commandBufferInfoCount = 1;
    submitInfo.pCommandBufferInfos = &commandBufferInfo;

    VK_CHECK(vkQueueSubmit2(m_queue, 1, &submitInfo, m_immediateFence));
    VK_CHECK(vkWaitForFences(m_device, 1, &m_immediateFence, VK_TRUE, UINT64_MAX));
    VK_CHECK(vkResetFences(m_device, 1, &m_immediateFence));
    return true;
}

// ---------------------------------------------------------------------------------------------
// Resources
// ---------------------------------------------------------------------------------------------

bool VulkanDevice::createImage(Image& image, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, const char* name)
{
    VkImageCreateInfo imageInfo = {};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = { width, height, 1 };
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = usage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocationInfo = {};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;

    VK_CHECK(vmaCreateImage(m_allocator, &imageInfo, &allocationInfo, &image.image, &image.allocation, nullptr));

    image.format = format;
    image.width = width;
    image.height = height;
    setObjectName(VK_OBJECT_TYPE_IMAGE, (uint64_t)image.image, name);

    // Views are how shaders and attachments see an image. Images only used for copies can't have one.
    const VkImageUsageFlags viewUsages = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (usage & viewUsages)
    {
        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.layerCount = 1;
        VK_CHECK(vkCreateImageView(m_device, &viewInfo, nullptr, &image.view));
        setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, (uint64_t)image.view, name);
    }

    return true;
}

void VulkanDevice::destroyImage(Image& image)
{
    if (image.view != VK_NULL_HANDLE)
    {
        vkDestroyImageView(m_device, image.view, nullptr);
    }

    if (image.image != VK_NULL_HANDLE)
    {
        vmaDestroyImage(m_allocator, image.image, image.allocation);
    }

    image = Image();
}

bool VulkanDevice::createBuffer(Buffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage, VmaAllocationCreateFlags allocationFlags,
                                const char* name, VkDeviceSize minAlignment)
{
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo = {};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocationInfo.flags = allocationFlags;

    VmaAllocationInfo allocationResult = {};
    VK_CHECK(vmaCreateBufferWithAlignment(m_allocator, &bufferInfo, &allocationInfo, minAlignment, &buffer.buffer, &buffer.allocation, &allocationResult));

    buffer.size = size;
    buffer.mappedData = allocationResult.pMappedData;

    // A buffer's GPU address, used where Vulkan takes pointers instead of descriptors: acceleration
    // structure build inputs and shader binding tables. Needs the bufferDeviceAddress feature.
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
    {
        VkBufferDeviceAddressInfo addressInfo = {};
        addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        addressInfo.buffer = buffer.buffer;
        buffer.address = vkGetBufferDeviceAddress(m_device, &addressInfo);
    }

    setObjectName(VK_OBJECT_TYPE_BUFFER, (uint64_t)buffer.buffer, name);
    return true;
}

bool VulkanDevice::createBufferFromData(Buffer& buffer, const void* data, VkDeviceSize size, VkBufferUsageFlags usage, const char* name,
                                        VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess, VkDeviceSize minAlignment)
{
    // GPU local (VMA picks it since there are no host access flags), and a copy destination.
    if (!createBuffer(buffer, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, name, minAlignment))
    {
        return false;
    }

    Buffer staging;
    std::string stagingName = std::string(name) + " upload";
    if (!createBuffer(staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, stagingName.c_str()))
    {
        return false;
    }

    memcpy(staging.mappedData, data, (size_t)size);
    VK_CHECK(vmaFlushAllocation(m_allocator, staging.allocation, 0, VK_WHOLE_SIZE));

    VkCommandBuffer cmd = beginImmediate();

    VkBufferCopy region = { 0, 0, size };
    vkCmdCopyBuffer(cmd, staging.buffer, buffer.buffer, 1, &region);

    // Make the copy visible to however the buffer will be read. This also covers reads in later
    // submissions: barriers order against everything submitted afterwards on the same queue.
    bufferBarrier(cmd, buffer.buffer,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        dstStage, dstAccess);

    bool result = endImmediate();
    destroyBuffer(staging);
    return result;
}

bool VulkanDevice::uploadImage(Image& image, const void* data, VkDeviceSize size, VkImageLayout finalLayout,
                               VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
{
    Buffer staging;
    if (!createBuffer(staging, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, "Image upload"))
    {
        return false;
    }

    memcpy(staging.mappedData, data, (size_t)size);
    VK_CHECK(vmaFlushAllocation(m_allocator, staging.allocation, 0, VK_WHOLE_SIZE));

    VkCommandBuffer cmd = beginImmediate();

    imageBarrier(cmd, image.image,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_NONE, 0,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    // The data is tightly packed rows (bufferRowLength 0).
    VkBufferImageCopy region = {};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = { image.width, image.height, 1 };
    vkCmdCopyBufferToImage(cmd, staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    imageBarrier(cmd, image.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, finalLayout,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        dstStage, dstAccess);

    bool result = endImmediate();
    destroyBuffer(staging);
    return result;
}

void VulkanDevice::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(m_allocator, buffer.buffer, buffer.allocation);
    }

    buffer = Buffer();
}

void VulkanDevice::setObjectName(VkObjectType type, uint64_t handle, const char* name)
{
    if (!m_debugUtilsEnabled || name == nullptr)
    {
        return;
    }

    VkDebugUtilsObjectNameInfoEXT nameInfo = {};
    nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    nameInfo.objectType = type;
    nameInfo.objectHandle = handle;
    nameInfo.pObjectName = name;
    vkSetDebugUtilsObjectNameEXT(m_device, &nameInfo);
}
