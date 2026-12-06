/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "Engine.h"
using namespace toyraygun;

#include <iostream>

#include <imgui.h>
#include <imgui_impl_sdl2.h>

#ifdef TOYRAYGUN_BACKEND_D3D12
#include "engine/D3D12/D3D12Shader.h"
#include "engine/D3D12/D3D12Renderer.h"
#endif

#ifdef TOYRAYGUN_BACKEND_METAL
#include "engine/Metal/MetalShader.h"
#include "engine/Metal/MetalRenderer.h"
#endif

#ifdef TOYRAYGUN_BACKEND_VULKAN
#include "engine/Vulkan/VulkanShader.h"
#include "engine/Vulkan/VulkanRenderer.h"
#endif

#ifdef PLATFORM_WINDOWS
#include <shlobj.h>
#endif

Engine* Engine::m_instance = nullptr;

Engine::Engine() :
    m_backend(RenderBackend::None),
    m_width(0),
    m_height(0),
    m_quit(false),
    m_headless(false),
    m_imguiEnabled(false),
    m_window(nullptr),
    m_renderer(nullptr),
    m_mouseLook(false),
    m_mouseLookDeltaX(0.0f),
    m_mouseLookDeltaY(0.0f)
{

}

Engine* Engine::instance()
{
    if (m_instance == nullptr)
    {
        m_instance = new Engine();
    }

    return m_instance;
}

bool Engine::isBackendAvailable(RenderBackend backend)
{
    switch (backend)
    {
#ifdef TOYRAYGUN_BACKEND_D3D12
        case RenderBackend::D3D12:
            return true;
#endif
#ifdef TOYRAYGUN_BACKEND_METAL
        case RenderBackend::Metal:
            return true;
#endif
#ifdef TOYRAYGUN_BACKEND_VULKAN
        case RenderBackend::Vulkan:
            return true;
#endif
        default:
            return false;
    }
}

RenderBackend Engine::getDefaultBackend()
{
    // Prefer the platform's native API when it's compiled in.
#if defined(TOYRAYGUN_BACKEND_D3D12)
    return RenderBackend::D3D12;
#elif defined(TOYRAYGUN_BACKEND_METAL)
    return RenderBackend::Metal;
#elif defined(TOYRAYGUN_BACKEND_VULKAN)
    return RenderBackend::Vulkan;
#else
    return RenderBackend::None;
#endif
}

RenderBackend Engine::parseBackendName(const std::string& name)
{
    for (int i = (int)RenderBackend::None + 1; i < (int)RenderBackend::Count; ++i)
    {
        RenderBackend backend = (RenderBackend)i;
        if (name == getBackendName(backend))
        {
            return backend;
        }
    }

    return RenderBackend::None;
}

const char* Engine::getBackendName(RenderBackend backend)
{
    switch (backend)
    {
        case RenderBackend::D3D12:  return "d3d12";
        case RenderBackend::Metal:  return "metal";
        case RenderBackend::Vulkan: return "vulkan";
        default:                    return "none";
    }
}

bool Engine::isHeadlessSupported(RenderBackend backend)
{
    switch (backend)
    {
        case RenderBackend::D3D12:
        case RenderBackend::Metal:
        case RenderBackend::Vulkan:
            return true;

        default:
            return false;
    }
}

Shader* Engine::createShader()
{
    switch (instance()->m_backend)
    {
#ifdef TOYRAYGUN_BACKEND_D3D12
        case RenderBackend::D3D12:
            return new D3D12Shader();
#endif
#ifdef TOYRAYGUN_BACKEND_METAL
        case RenderBackend::Metal:
            return new MetalShader();
#endif
#ifdef TOYRAYGUN_BACKEND_VULKAN
        case RenderBackend::Vulkan:
            return new VulkanShader();
#endif
        default:
            return nullptr;
    }
}

Renderer* Engine::createRenderer()
{
    switch (instance()->m_backend)
    {
#ifdef TOYRAYGUN_BACKEND_D3D12
        case RenderBackend::D3D12:
            return new D3D12Renderer();
#endif
#ifdef TOYRAYGUN_BACKEND_METAL
        case RenderBackend::Metal:
            return new MetalRenderer();
#endif
#ifdef TOYRAYGUN_BACKEND_VULKAN
        case RenderBackend::Vulkan:
            return new VulkanRenderer();
#endif
        default:
            return nullptr;
    }
}

std::string Engine::getRuntimeShaderPath()
{
    switch (instance()->m_backend)
    {
        case RenderBackend::Metal:
            return "shaders/metal/";

        // Vulkan and D3D12 share the HLSL shaders (compiled to SPIR-V by DXC).
        case RenderBackend::D3D12:
        case RenderBackend::Vulkan:
            return "shaders/hlsl/";

        default:
            return "";
    }
}

std::string Engine::getRuntimeShaderExt()
{
    switch (instance()->m_backend)
    {
        case RenderBackend::Metal:
            return "metal";

        case RenderBackend::D3D12:
        case RenderBackend::Vulkan:
            return "hlsl";

        default:
            return "";
    }
}

bool Engine::init(int width, int height, RenderBackend backend, bool headless)
{
    if (!isBackendAvailable(backend))
    {
        std::cout << "Rendering backend '" << getBackendName(backend) << "' is not available in this build." << std::endl;
        return false;
    }

    if (headless && !isHeadlessSupported(backend))
    {
        std::cout << "Rendering backend '" << getBackendName(backend) << "' does not support headless rendering." << std::endl;
        return false;
    }

    m_backend = backend;
    m_headless = headless;
    m_quit = false;
    m_width = width;
    m_height = height;

    // No window or SDL video needed, the renderer draws to offscreen targets.
    if (m_headless)
    {
        return true;
    }

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
    {
        std::cout << "Failed to initialize SDL video: " << SDL_GetError() << std::endl;
        return false;
    }

    if (!createWindow(32, 32))
    {
        return false;
    }

    // Dear ImGui context and its SDL2 platform backend (input, window size, DPI, clipboard). 
    // The renderer sets up the matching renderer backend for its API in Renderer::init().
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // Don't write imgui.ini into the runtime folder.
    ImGui::StyleColorsDark();

    if (!initImGuiPlatform())
    {
        ImGui::DestroyContext();
        return false;
    }

    m_imguiEnabled = true;
    return true;
}

bool Engine::createWindow(int x, int y)
{
    // Vulkan needs SDL_WINDOW_VULKAN to create a surface.
    Uint32 windowFlags = SDL_WINDOW_ALLOW_HIGHDPI;
    if (m_backend == RenderBackend::D3D12)
    {
        windowFlags |= SDL_WINDOW_RESIZABLE;
    }
    else if (m_backend == RenderBackend::Vulkan)
    {
        windowFlags |= SDL_WINDOW_VULKAN;
#ifdef PLATFORM_WINDOWS
        windowFlags |= SDL_WINDOW_RESIZABLE;
#endif
    }

    m_window = SDL_CreateWindow("Toy Raygun", x, y, m_width, m_height, windowFlags);
    if (m_window == nullptr)
    {
        std::cout << "Failed to create window: " << SDL_GetError() << std::endl;
        return false;
    }

    // Metal gets its CAMetalLayer through an SDL renderer. The other backends create their
    // own swapchain on the native window, and an SDL renderer would compete for it.
    if (m_backend == RenderBackend::Metal)
    {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "metal");
        m_renderer = SDL_CreateRenderer(m_window, -1, SDL_RENDERER_PRESENTVSYNC);
        if (m_renderer == nullptr)
        {
            std::cout << "Failed to create SDL Metal renderer: " << SDL_GetError() << std::endl;
            return false;
        }
    }

    return true;
}

bool Engine::initImGuiPlatform()
{
    bool initialized = false;
    switch (m_backend)
    {
        case RenderBackend::D3D12:  initialized = ImGui_ImplSDL2_InitForD3D(m_window);    break;
        case RenderBackend::Metal:  initialized = ImGui_ImplSDL2_InitForMetal(m_window);  break;
        case RenderBackend::Vulkan: initialized = ImGui_ImplSDL2_InitForVulkan(m_window); break;
        default: break;
    }

    if (!initialized)
    {
        std::cout << "Failed to initialize the ImGui SDL2 backend." << std::endl;
    }
    return initialized;
}

void Engine::destroy()
{
    // The renderer must have shut down its ImGui renderer backend already (Renderer::destroy()).
    if (m_imguiEnabled)
    {
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        m_imguiEnabled = false;
    }

    if (m_renderer != nullptr)
    {
        SDL_DestroyRenderer(m_renderer);
        m_renderer = nullptr;
    }

    if (m_window != nullptr)
    {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
    }

    SDL_Quit();
}

bool Engine::canSwitchToBackend(RenderBackend backend)
{
    return isBackendAvailable(backend) && backend != RenderBackend::Metal && m_backend != RenderBackend::Metal;
}

bool Engine::setBackend(RenderBackend backend)
{
    if (!canSwitchToBackend(backend))
    {
        return false;
    }

    if (backend == m_backend || m_window == nullptr)
    {
        m_backend = backend;
        return true;
    }

    // Each backend gets a new window. Windows can't hand a window over from D3D12 to Vulkan: once
    // a DXGI flip model swap chain has presented to a window, the compositor keeps showing that
    // swap chain's last frame, and frames Vulkan presents (through the driver's own path) never
    // appear, even after the swap chain is released.
    int x = 0;
    int y = 0;
    SDL_GetWindowPosition(m_window, &x, &y);

    int width = 0;
    int height = 0;
    SDL_GetWindowSize(m_window, &width, &height);
    if (width > 0 && height > 0)
    {
        m_width = width;
        m_height = height;
    }

    setMouseLook(false);
    if (m_imguiEnabled)
    {
        ImGui_ImplSDL2_Shutdown();
    }
    SDL_DestroyWindow(m_window);
    m_window = nullptr;

    const RenderBackend previous = m_backend;
    m_backend = backend;
    bool created = createWindow(x, y);
    if (!created)
    {
        // E.g. no Vulkan loader for a Vulkan window. Put the previous backend's window back.
        m_backend = previous;
        if (!createWindow(x, y))
        {
            m_quit = true;
        }
    }

    if (m_window != nullptr && m_imguiEnabled && !initImGuiPlatform())
    {
        m_quit = true;
    }

    return created;
}

RenderBackend Engine::getBackend()
{
    return m_backend;
}

bool Engine::isHeadless()
{
    return m_headless;
}

int Engine::getWidth()
{
    return m_width;
}

int Engine::getHeight()
{
    return m_height;
}

bool Engine::hasQuit()
{
    return m_quit;
}

void Engine::pollEvents()
{
    m_mouseLookDeltaX = 0.0f;
    m_mouseLookDeltaY = 0.0f;

    SDL_Event e;
    while (SDL_PollEvent(&e) != 0)
    {
        // ImGui sees every event. While mouse look is active it ignores the mouse (see setMouseLook()).
        if (m_imguiEnabled)
        {
            ImGui_ImplSDL2_ProcessEvent(&e);
        }

        switch (e.type)
        {
            case SDL_QUIT:
                m_quit = true;
                break;

            case SDL_MOUSEBUTTONDOWN:
                // Clicks on ImGui windows are ImGui's. WantCaptureMouse is from the last ImGui frame,
                // i.e. what was under the cursor when the button went down.
                if (e.button.button == SDL_BUTTON_RIGHT && !(m_imguiEnabled && ImGui::GetIO().WantCaptureMouse))
                {
                    setMouseLook(true);
                }
                break;

            case SDL_MOUSEBUTTONUP:
                if (e.button.button == SDL_BUTTON_RIGHT)
                {
                    setMouseLook(false);
                }
                break;

            case SDL_MOUSEMOTION:
                if (m_mouseLook)
                {
                    m_mouseLookDeltaX += (float)e.motion.xrel;
                    m_mouseLookDeltaY += (float)e.motion.yrel;
                }
                break;

            case SDL_WINDOWEVENT:
                // The button up may never arrive (e.g. alt-tab while looking).
                if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                {
                    setMouseLook(false);
                }
                break;
        }
    }
}

void Engine::setMouseLook(bool active)
{
    if (m_mouseLook == active)
    {
        return;
    }

    m_mouseLook = active;

    // Relative mode hides the cursor and reports unbounded motion, so looking isn't stopped by the
    // cursor reaching the edge of the window or screen.
    SDL_SetRelativeMouseMode(active ? SDL_TRUE : SDL_FALSE);

    // Keep ImGui from reacting to the (hidden) cursor sweeping over its windows meanwhile.
    if (m_imguiEnabled)
    {
        const ImGuiConfigFlags flags = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags = active ? (io.ConfigFlags | flags) : (io.ConfigFlags & ~flags);
    }
}

bool Engine::isKeyDown(SDL_Scancode key)
{
    // Keys typed into ImGui (e.g. a focused text field) aren't for anything else.
    if (m_imguiEnabled && ImGui::GetIO().WantCaptureKeyboard)
    {
        return false;
    }

    // Updated by SDL_PollEvent() in pollEvents().
    const Uint8* state = SDL_GetKeyboardState(nullptr);
    return state[key] != 0;
}

void Engine::getMouseLookDelta(float& dxOut, float& dyOut)
{
    dxOut = m_mouseLookDeltaX;
    dyOut = m_mouseLookDeltaY;
}

void Engine::beginImGuiFrame()
{
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
}

void Engine::endImGuiFrame()
{
    // Finalizes the draw data, the renderer draws it in renderFrame() via ImGui::GetDrawData().
    ImGui::Render();
}

#ifdef PLATFORM_WINDOWS
static std::wstring GetLatestWinPixGpuCapturerPath()
{
    LPWSTR programFilesPath = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &programFilesPath);
    if (FAILED(result))
    {
        CoTaskMemFree(programFilesPath);
        return {};
    }

    const std::wstring pixDirectory = std::wstring(programFilesPath) + L"\\Microsoft PIX\\";
    CoTaskMemFree(programFilesPath);

    WIN32_FIND_DATAW findData;
    const HANDLE findHandle = FindFirstFileW((pixDirectory + L"*").c_str(), &findData);
    if (findHandle == INVALID_HANDLE_VALUE)
    {
        return {};
    }

    std::wstring newestVersion;
    do
    {
        if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && findData.cFileName[0] != L'.' &&
            newestVersion < findData.cFileName)
        {
            newestVersion = findData.cFileName;
        }
    } while (FindNextFileW(findHandle, &findData));
    FindClose(findHandle);

    if (newestVersion.empty())
    {
        return {};
    }

    return pixDirectory + newestVersion + L"\\WinPixGpuCapturer.dll";
}
#endif

void Engine::initPIXDebugger()
{
#ifdef PLATFORM_WINDOWS
    // Check to see if a copy of WinPixGpuCapturer.dll has already been injected into the application.
    // This may happen if the application is launched through the PIX UI.
    if (GetModuleHandleW(L"WinPixGpuCapturer.dll") == nullptr)
    {
        const std::wstring capturerPath = GetLatestWinPixGpuCapturerPath();
        if (!capturerPath.empty())
        {
            LoadLibraryW(capturerPath.c_str());
        }
    }
#endif
}
