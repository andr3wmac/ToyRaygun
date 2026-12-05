/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "engine/Engine.h"
#include "engine/Renderer.h"
#include "engine/Shader.h"
using namespace toyraygun;

#include <bx/math.h>
#include <iostream>
#include <string>

#include "cornellBox.h"

static void printUsage(const char* exeName)
{
    std::cout << "Usage: " << exeName << " [--backend <name>]" << std::endl;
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

int main (int argc, char *args[])
{
    RenderBackend backend = Engine::getDefaultBackend();

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = args[i];
        if (arg == "--backend")
        {
            if (i + 1 >= argc)
            {
                std::cout << "Missing value for --backend." << std::endl;
                printUsage(args[0]);
                return -1;
            }

            backend = Engine::parseBackendName(args[++i]);
            if (backend == RenderBackend::None)
            {
                std::cout << "Unknown backend: " << args[i] << std::endl;
                printUsage(args[0]);
                return -1;
            }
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

    Engine* engine = Engine::instance();
    if (!engine->init(1024, 768, backend))
    {
        printUsage(args[0]);
        return -1;
    }

    std::cout << "Using rendering backend: " << Engine::getBackendName(backend) << std::endl;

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
    else {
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
    else {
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
    else {
        // Print error.
    }

    Renderer* renderer = Engine::createRenderer();
    if (!renderer->init())
    {
        std::cout << "Renderer failed to initialize." << std::endl;
        return -1;
    }

    renderer->addShader(rtShader);
    renderer->addShader(accumulateShader);
    renderer->addShader(postProcessingShader);

    renderer->setCameraPosition(bx::Vec3(0.0f, 1.0f, 3.38f));
    renderer->setCameraLookAt(bx::Vec3(0.0f, 1.0f, -1.0f));

    Scene* scene = createCornellBoxScene();
    renderer->loadScene(scene);
    
    while (!engine->hasQuit())
    {
        engine->pollEvents();
        renderer->renderFrame();
    }
    
    return 0;
}
