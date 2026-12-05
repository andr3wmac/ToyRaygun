/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "Engine.h"
using namespace toyraygun;

#ifdef PLATFORM_WINDOWS
#include "engine/D3D12/D3D12Shader.h"
#include "engine/D3D12/D3D12Renderer.h"

#include <shlobj.h>
#else
#include "engine/Metal/MetalShader.h"
#include "engine/Metal/MetalRenderer.h"
#endif

Engine* Engine::m_instance = nullptr;

Engine* Engine::instance()
{
    if (m_instance == nullptr)
    {
        m_instance = new Engine();
    }
    
    return m_instance;
}

Shader* Engine::createShader()
{
#ifdef PLATFORM_WINDOWS
    D3D12Shader* newShader = new D3D12Shader();
    return newShader;
#else
    MetalShader* newShader = new MetalShader();
    return newShader;
#endif
}

Renderer* Engine::createRenderer()
{
#ifdef PLATFORM_WINDOWS
    D3D12Renderer* newRenderer = new D3D12Renderer();
    return newRenderer;
#else
    MetalRenderer* newRenderer = new MetalRenderer();
    return newRenderer;
#endif
}

std::string Engine::getRuntimeShaderPath()
{
#ifdef PLATFORM_WINDOWS
    return "shaders/d3d12/";
#else
    return "shaders/metal/";
#endif
}

std::string Engine::getRuntimeShaderExt()
{
#ifdef PLATFORM_WINDOWS
    return "hlsl";
#else
    return "metal";
#endif
}

void Engine::init(int width, int height)
{
    m_quit = false;
    m_width = width;
    m_height = height;
    
#ifdef __APPLE__
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "metal");
#endif
    
    SDL_InitSubSystem(SDL_INIT_VIDEO);
    m_window = SDL_CreateWindow("Toy Raygun", 32, 32, m_width, m_height, SDL_WINDOW_ALLOW_HIGHDPI);
    m_renderer = SDL_CreateRenderer(m_window, -1, SDL_RENDERER_PRESENTVSYNC);
}

void Engine::destroy()
{
    SDL_DestroyRenderer(m_renderer);
    SDL_DestroyWindow(m_window);
    SDL_Quit();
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
    SDL_Event e;
    while (SDL_PollEvent(&e) != 0)
    {
        switch (e.type)
        {
            case SDL_QUIT:
                m_quit = true;
                break;
        }
    }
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
