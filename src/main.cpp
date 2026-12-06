/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "engine/Engine.h"
#include "engine/FreeCamera.h"
#include "engine/Renderer.h"
#include "engine/Shader.h"
using namespace toyraygun;

#include <bx/math.h>
#include <imgui.h>
#include <iostream>
#include <string>
#include <cstdlib>

#include "cornellBox.h"

static const int kDefaultHeadlessFrames = 256;

static void printUsage(const char* exeName)
{
    std::cout << "Usage: " << exeName << " [--backend <name>] [--output <file.png>] [--frames <count>]" << std::endl;
    std::cout << "  --backend <name>    Rendering backend to use." << std::endl;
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

static void drawUI(Engine* engine, Renderer* renderer, const FreeCamera& camera)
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
    std::string outputPath;
    int frameCount = 0; // 0 runs until the window is closed.

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = args[i];
        bool takesValue = (arg == "--backend" || arg == "--output" || arg == "--frames");
        if (takesValue && i + 1 >= argc)
        {
            std::cout << "Missing value for " << arg << "." << std::endl;
            printUsage(args[0]);
            return -1;
        }

        if (arg == "--backend")
        {
            backend = Engine::parseBackendName(args[++i]);
            if (backend == RenderBackend::None)
            {
                std::cout << "Unknown backend: " << args[i] << std::endl;
                printUsage(args[0]);
                return -1;
            }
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

    std::cout << "Using rendering backend: " << Engine::getBackendName(backend) << (headless ? " (headless)" : "") << std::endl;

    Shader* rtShader = Engine::createShader();
    if (rtShader->load("Raytracing"))
    {
        rtShader->addFunction("raygen", ShaderFunctionType::RayGen);
        rtShader->addFunction("primaryHit", ShaderFunctionType::ClosestHit);
        rtShader->addFunction("primaryMiss", ShaderFunctionType::Miss);
        rtShader->addFunction("shadowHit", ShaderFunctionType::ShadowHit);
        rtShader->addFunction("shadowMiss", ShaderFunctionType::ShadowMiss);

        if (!rtShader->compile(ShaderType::Raytrace))
        {
            std::cout << "Failed to compile Raytracing shader." << std::endl;
            return -1;
        }
    }
    else 
    {
        // Print error.
    }

    Shader* accumulateShader = Engine::createShader();
    if (accumulateShader->load("Accumulate"))
    {
        accumulateShader->addFunction("accumulate", ShaderFunctionType::Compute);

        if (!accumulateShader->compile(ShaderType::Compute))
        {
            std::cout << "Failed to compile Accumulate shader." << std::endl;
            return -1;
        }
    }
    else 
    {
        // Print error.
    }

    Shader* postProcessingShader = Engine::createShader();
    if (postProcessingShader->load("PostProcessing"))
    {
        postProcessingShader->addFunction("vert", ShaderFunctionType::Vertex);
        postProcessingShader->addFunction("frag", ShaderFunctionType::Fragment);

        if (!postProcessingShader->compile(ShaderType::Graphics))
        {
            std::cout << "Failed to compile PostProcessing shader." << std::endl;
            return -1;
        }
    }
    else 
    {
        // Print error.
    }

    Renderer* renderer = Engine::createRenderer();
    if (renderer == nullptr)
    {
        std::cout << "No renderer implemented for backend '" << Engine::getBackendName(backend) << "' yet." << std::endl;
        return -1;
    }

    if (!renderer->init())
    {
        std::cout << "Renderer failed to initialize." << std::endl;
        return -1;
    }

    renderer->addShader(rtShader);
    renderer->addShader(accumulateShader);
    renderer->addShader(postProcessingShader);

    FreeCamera camera;
    camera.setPose(bx::Vec3(0.0f, 1.0f, 3.38f), bx::Vec3(0.0f, 1.0f, -1.0f));
    renderer->setCamera(camera.getPosition(), camera.getLookAt());

    Scene* scene = createCornellBoxScene();
    renderer->loadScene(scene);

    Uint64 lastTime = SDL_GetPerformanceCounter();

    for (int frame = 0; frameCount == 0 || frame < frameCount; ++frame)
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
            drawUI(engine, renderer, camera);
            engine->endImGuiFrame();
        }

        // Capture the last frame when rendering to a file.
        if (headless && frame == frameCount - 1)
        {
            renderer->requestCapture();
        }

        renderer->renderFrame();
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
    renderer->destroy();
    engine->destroy();

    return 0;
}
