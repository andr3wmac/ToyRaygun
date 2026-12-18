/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "engine/Engine.h"
#include "engine/FreeCamera.h"
#include "engine/Renderer.h"
#include "engine/SceneRenderData.h"
#include "engine/Shader.h"
#include "engine/SoftwareRT/Wavefront.h"
using namespace toyraygun;

#include <bx/math.h>
#include <imgui.h>
#include <initializer_list>
#include <iostream>
#include <string>
#include <cstdlib>
#include <utility>

static const int kDefaultHeadlessFrames = 256;
static const char* kDefaultScenePath = "scenes/living_room.json";

// What the renderer is built from. Changing either at runtime destroys the renderer and builds a
// new one, while the scene and camera carry over.
struct RenderSettings
{
    RenderBackend backend;
    RaytracingMode raytracingMode;

    bool operator==(const RenderSettings& other) const { return backend == other.backend && raytracingMode == other.raytracingMode; }
    bool operator!=(const RenderSettings& other) const { return !(*this == other); }
};

static void printUsage(const char* exeName)
{
    std::cout << "Usage: " << exeName << " [--scene <file.json>] [--backend <name>] [--software-rt] [--output <file.png>] [--frames <count>]" << std::endl;
    std::cout << "  --scene <file.json> Scene file to load (default " << kDefaultScenePath << ", relative to the runtime folder)." << std::endl;
    std::cout << "  --backend <name>    Rendering backend to use." << std::endl;
    std::cout << "  --software-rt       Trace rays in compute shaders even if the GPU supports hardware raytracing." << std::endl;
    std::cout << "  --output <file.png> Render without a window and save the final frame as a PNG." << std::endl;
    std::cout << "  --frames <count>    Number of frames to accumulate before exiting (default " << kDefaultHeadlessFrames << " with --output, otherwise run until closed)." << std::endl;
    
    std::cout << "Available backends in this build:";
    for (int i = (int)RenderBackend::None + 1; i < (int)RenderBackend::Count; ++i)
    {
        RenderBackend backend = (RenderBackend)i;
        if (Engine::isBackendAvailable(backend))
        {
            std::cout << " " << Engine::getBackendName(backend);
            if (backend == Engine::getDefaultBackend())
            {
                std::cout << " (default)";
            }
        }
    }
    std::cout << std::endl;
}

// Loads and compiles a shader for the engine's current backend. Returns nullptr on failure.
static Shader* loadShader(const char* name, ShaderType type, std::initializer_list<std::pair<const char*, ShaderFunctionType>> functions)
{
    Shader* shader = Engine::createShader();
    if (!shader->load(name))
    {
        std::cout << "Failed to load " << name << " shader." << std::endl;
        delete shader;
        return nullptr;
    }

    for (const auto& function : functions)
    {
        shader->addFunction(function.first, function.second);
    }

    if (!shader->compile(type))
    {
        std::cout << "Failed to compile " << name << " shader." << std::endl;
        delete shader;
        return nullptr;
    }

    return shader;
}

static void destroyRenderer(Renderer*& renderer)
{
    if (renderer != nullptr)
    {
        renderer->destroy();
        delete renderer; // Also deletes its shaders.
        renderer = nullptr;
    }
}

// Creates a renderer for the engine's current backend: device, shaders and the GPU copy of the
// scene. raytracingMode is a request, the renderer falls back to software if the GPU can't do
// hardware raytracing. Returns nullptr on failure.
static Renderer* createRenderer(RaytracingMode raytracingMode, const SceneRenderData& scene, const FreeCamera& camera)
{
    const char* backendName = Engine::getBackendName(Engine::instance()->getBackend());

    Renderer* renderer = Engine::createRenderer();
    if (renderer == nullptr)
    {
        std::cout << "No renderer implemented for backend '" << backendName << "' yet." << std::endl;
        return nullptr;
    }

    renderer->setRaytracingMode(raytracingMode);
    if (!renderer->init())
    {
        std::cout << "The " << backendName << " renderer failed to initialize." << std::endl;
        destroyRenderer(renderer);
        return nullptr;
    }

    // The raytracing pipeline's shader is only used in hardware mode, and on Vulkan it can't even
    // be loaded without the raytracing extensions. Software mode traces rays in a compute shader.
    std::vector<Shader*> shaders;
    if (renderer->getRaytracingMode() == RaytracingMode::Hardware)
    {
        shaders.push_back(loadShader("Raytracing", ShaderType::Raytrace, {
            { "raygen",     ShaderFunctionType::RayGen },
            { "primaryHit", ShaderFunctionType::ClosestHit },
            { "primaryMiss", ShaderFunctionType::Miss },
            { "shadowHit",  ShaderFunctionType::ShadowHit },
            { "shadowMiss", ShaderFunctionType::ShadowMiss },
        }));
    }
    else
    {
        for (int i = 0; i < (int)WavefrontKernel::Count; ++i)
        {
            const WavefrontKernelInfo& kernel = getWavefrontKernelInfo((WavefrontKernel)i);
            shaders.push_back(loadShader(kernel.shaderName, ShaderType::Compute, { { kernel.entryPoint, ShaderFunctionType::Compute } }));
        }
    }
    shaders.push_back(loadShader("Accumulate", ShaderType::Compute, { { "accumulate", ShaderFunctionType::Compute } }));
    shaders.push_back(loadShader("PostProcessing", ShaderType::Graphics, {
        { "vert", ShaderFunctionType::Vertex },
        { "frag", ShaderFunctionType::Fragment },
    }));

    bool shadersLoaded = true;
    for (Shader* shader : shaders)
    {
        if (shader != nullptr)
        {
            renderer->addShader(shader);
        }
        shadersLoaded &= (shader != nullptr);
    }

    if (!shadersLoaded)
    {
        destroyRenderer(renderer);
        return nullptr;
    }

    renderer->setCamera(camera.getPosition(), camera.getLookAt());
    renderer->loadScene(scene);

    std::cout << "Using rendering backend: " << backendName << ", " << Renderer::getRaytracingModeName(renderer->getRaytracingMode())
              << " raytracing" << (Engine::instance()->isHeadless() ? " (headless)" : "") << std::endl;
    return renderer;
}

// Replaces the renderer with one built from the requested settings. If that fails, the previous
// settings are restored. Returns false if even that fails and there's no renderer left.
static bool switchRenderer(Renderer*& renderer, RenderSettings& active, const RenderSettings& requested, const SceneRenderData& scene, const FreeCamera& camera)
{
    Engine* engine = Engine::instance();
    const RenderSettings previous = active;

    // The old device has to be gone completely before the new one takes over the window: a window
    // can only have one swap chain at a time.
    destroyRenderer(renderer);

    if (engine->setBackend(requested.backend))
    {
        renderer = createRenderer(requested.raytracingMode, scene, camera);
    }

    if (renderer == nullptr)
    {
        std::cout << "Switching to " << Engine::getBackendName(requested.backend) << " with " << Renderer::getRaytracingModeName(requested.raytracingMode)
                  << " raytracing failed, going back to " << Engine::getBackendName(previous.backend) << "." << std::endl;
        engine->setBackend(previous.backend);
        renderer = createRenderer(previous.raytracingMode, scene, camera);
        if (renderer == nullptr)
        {
            return false;
        }
    }

    // The renderer may have fallen back to software raytracing.
    active.backend = engine->getBackend();
    active.raytracingMode = renderer->getRaytracingMode();
    return true;
}

// requested: the UI writes the settings the user picks here. They're applied after the frame.
static void drawUI(Engine* engine, Renderer* renderer, const FreeCamera& camera, RenderSettings& requested)
{
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.75f);
    if (ImGui::Begin("Toy Raygun", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("Backend: %s", Engine::getBackendName(engine->getBackend()));
        ImGui::Text("Resolution: %d x %d", renderer->getWidth(), renderer->getHeight());
        ImGui::Text("Samples accumulated: %d", renderer->getAccumulatedSamples());
        ImGui::Text("Frame time: %.2f ms (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);

        // Switching rebuilds the renderer after this frame, which takes a moment.
        ImGui::Separator();
        ImGui::TextUnformatted("Backend:");
        for (int i = (int)RenderBackend::None + 1; i < (int)RenderBackend::Count; ++i)
        {
            RenderBackend backend = (RenderBackend)i;
            if (!Engine::isBackendAvailable(backend))
            {
                continue;
            }

            ImGui::SameLine();
            ImGui::BeginDisabled(backend != engine->getBackend() && !engine->canSwitchToBackend(backend));
            if (ImGui::RadioButton(Engine::getBackendName(backend), requested.backend == backend))
            {
                requested.backend = backend;
            }
            ImGui::EndDisabled();
        }

        ImGui::TextUnformatted("Raytracing:");
        for (RaytracingMode mode : { RaytracingMode::Hardware, RaytracingMode::Software })
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(mode == RaytracingMode::Hardware && !renderer->isHardwareRaytracingSupported());
            if (ImGui::RadioButton(Renderer::getRaytracingModeName(mode), requested.raytracingMode == mode))
            {
                requested.raytracingMode = mode;
            }
            ImGui::EndDisabled();
        }

        ImGui::Separator();

        const bx::Vec3 position = camera.getPosition();
        ImGui::Text("Camera: %.2f, %.2f, %.2f", position.x, position.y, position.z);

        ImGui::Separator();
        ImGui::TextDisabled("Right drag: look   WASD: move");
        ImGui::TextDisabled("Q/E: down/up       Shift: faster");
    }
    ImGui::End();
}

int main (int argc, char *args[])
{
    RenderBackend backend = Engine::getDefaultBackend();
    RaytracingMode raytracingMode = RaytracingMode::Hardware;
    std::string scenePath = kDefaultScenePath;
    std::string outputPath;
    int frameCount = 0; // 0 runs until the window is closed.

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = args[i];
        bool takesValue = (arg == "--scene" || arg == "--backend" || arg == "--output" || arg == "--frames");
        if (takesValue && i + 1 >= argc)
        {
            std::cout << "Missing value for " << arg << "." << std::endl;
            printUsage(args[0]);
            return -1;
        }

        if (arg == "--scene")
        {
            scenePath = args[++i];
        }
        else if (arg == "--backend")
        {
            backend = Engine::parseBackendName(args[++i]);
            if (backend == RenderBackend::None)
            {
                std::cout << "Unknown backend: " << args[i] << std::endl;
                printUsage(args[0]);
                return -1;
            }
        }
        else if (arg == "--software-rt")
        {
            raytracingMode = RaytracingMode::Software;
        }
        else if (arg == "--output")
        {
            outputPath = args[++i];
        }
        else if (arg == "--frames")
        {
            char* end = nullptr;
            long value = std::strtol(args[++i], &end, 10);
            if (end == args[i] || *end != '\0' || value <= 0 || value > 1000000)
            {
                std::cout << "Invalid frame count: " << args[i] << std::endl;
                printUsage(args[0]);
                return -1;
            }
            frameCount = (int)value;
        }
        else if (arg == "--help" || arg == "-h")
        {
            printUsage(args[0]);
            return 0;
        }
        else
        {
            std::cout << "Unknown argument: " << arg << std::endl;
            printUsage(args[0]);
            return -1;
        }
    }

    // Uncomment to load PIX debugging DLL.
    // Engine::initPIXDebugger();

    const bool headless = !outputPath.empty();
    if (headless && frameCount == 0)
    {
        frameCount = kDefaultHeadlessFrames;
    }

    Engine* engine = Engine::instance();
    if (!engine->init(1024, 768, backend, headless))
    {
        printUsage(args[0]);
        return -1;
    }

    // The scene and camera outlive the renderer, which is rebuilt when switching backend or raytracing mode.
    // The scene is what gets edited, sceneRenderData is the flattened copy the renderers upload.
    Scene scene;
    SceneRenderData sceneRenderData;
    if (!scene.loadFromFile(scenePath))
    {
        engine->destroy();
        return -1;
    }
    if (!sceneRenderData.build(scene))
    {
        std::cout << "Failed to build the scene." << std::endl;
        engine->destroy();
        return -1;
    }

    FreeCamera camera;
    camera.setPose(scene.camera.position, scene.camera.lookAt);

    Renderer* renderer = createRenderer(raytracingMode, sceneRenderData, camera);
    if (renderer == nullptr)
    {
        engine->destroy();
        return -1;
    }

    RenderSettings activeSettings = { engine->getBackend(), renderer->getRaytracingMode() };
    RenderSettings requestedSettings = activeSettings;

    Uint64 lastTime = SDL_GetPerformanceCounter();

    for (int frame = 0; frameCount == 0 || frame < frameCount;)
    {
        if (!headless)
        {
            engine->pollEvents();
            if (engine->hasQuit())
            {
                break;
            }

            // Clamped so a stall (e.g. dragging the window) doesn't teleport the camera.
            const Uint64 now = SDL_GetPerformanceCounter();
            const float deltaSeconds = bx::min((float)(now - lastTime) / (float)SDL_GetPerformanceFrequency(), 0.1f);
            lastTime = now;

            if (!renderer->prepareWindowFrame())
            {
                SDL_Delay(10);
                continue;
            }

            // Any camera change restarts accumulation (Renderer::updateCamera()).
            if (camera.update(engine, deltaSeconds))
            {
                renderer->setCamera(camera.getPosition(), camera.getLookAt());
            }
        }

        if (engine->isImGuiEnabled())
        {
            renderer->beginImGuiFrame();
            engine->beginImGuiFrame();
            drawUI(engine, renderer, camera, requestedSettings);
            engine->endImGuiFrame();
        }

        // Capture the last frame when rendering to a file.
        if (headless && frame == frameCount - 1)
        {
            renderer->requestCapture();
        }

        renderer->renderFrame();
        ++frame;

        if (requestedSettings != activeSettings)
        {
            if (!switchRenderer(renderer, activeSettings, requestedSettings, sceneRenderData, camera))
            {
                std::cout << "No working renderer left, exiting." << std::endl;
                engine->destroy();
                return -1;
            }
            requestedSettings = activeSettings;

            // Don't count the rebuild as frame time, or the camera would jump.
            lastTime = SDL_GetPerformanceCounter();
        }
    }

    if (headless)
    {
        if (!renderer->saveCapturePNG(outputPath))
        {
            std::cout << "Failed to capture and write " << outputPath << std::endl;
            return -1;
        }

        std::cout << "Wrote " << outputPath << " (" << renderer->getWidth() << "x" << renderer->getHeight() << ", " << frameCount << " frames)" << std::endl;
    }

    // Release GPU resources before exit. Vulkan's validation layer reports anything left alive.
    destroyRenderer(renderer);
    engine->destroy();

    return 0;
}
