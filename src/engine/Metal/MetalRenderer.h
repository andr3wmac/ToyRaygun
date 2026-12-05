/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef _RENDERERS_METAL_
#define _RENDERERS_METAL_

#include "engine/Renderer.h"

namespace toyraygun
{
    class MetalRenderer : public Renderer
    {
    protected:
        void* _swapchain;
        void* _renderer;
        std::vector<uint8_t> m_capturedPixels;
        
    public:
        bool init() override;
        void destroy() override;
        
        void loadScene(Scene* scene) override;
        
        void renderFrame() override;
        bool readCapture(std::vector<uint8_t>& rgbaOut) override;
    };
}

#endif
