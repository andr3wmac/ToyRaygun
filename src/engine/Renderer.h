/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef RENDERER_HEADER_GUARD
#define RENDERER_HEADER_GUARD

#include "engine/Engine.h"
#include "engine/Scene.h"
#include "engine/Shader.h"
#include "engine/Uniforms.h"

#include <bx/math.h>

#define MATERIAL_DEFAULT  1
#define MATERIAL_EMISSIVE 2

namespace toyraygun
{
    class Renderer
    {
        protected:
            int m_frameIndex;
            int m_framesRendered;

            // Number of accumulated rays/frames.
            int m_sampleCount;
            int m_accumulatedSamples;

            std::vector<Shader*> m_shaders;

            // Set by requestCapture(), backends copy the final image of the next frame for CPU readback and clear it.
            bool m_captureRequested;

            // Set once the backend's Dear ImGui renderer backend is initialized. That only happens with
            // a window, so headless renders never contain UI.
            bool m_imguiInitialized;

            // Viewport dimensions.
            int m_width;
            int m_height;
            float m_aspectRatio;

            // Camera
            bx::Vec3 m_eye;
            bx::Vec3 m_up;
            bx::Vec3 m_at;
            float m_viewMtx[16];
            float m_projMtx[16];
            float m_viewProjMtx[16];

            // Fills in the shader uniforms for the current frame (camera, light, frame index), the same
            // for every backend. Backends copy the result into their own GPU buffers.
            void fillUniforms(Uniforms& uniforms);

        public:
            Renderer();

            virtual bool init();
            virtual void destroy();
            virtual void loadScene(Scene* scene);

            // Backends call the base version at the start of each frame they actually render, before
            // filling uniforms. It sets the frame index and sample count.
            virtual void renderFrame();

            // Discards the accumulated image: the next rendered frame starts a new running average.
            // Called automatically when the camera changes.
            void resetAccumulation();

            // Dear ImGui. The Engine owns the ImGui context and the SDL2 platform backend, each renderer
            // owns its API's ImGui renderer backend: it's initialized in init() when there's a window and
            // shut down in destroy(). renderFrame() draws ImGui's draw data (from ImGui::Render()) on top
            // of the post processed image. Call beginImGuiFrame() before ImGui::NewFrame().
            virtual void beginImGuiFrame();
            bool isImGuiInitialized() const { return m_imguiInitialized; }

            // Camera. Changing it resets accumulation.
            void getViewProjMtx(float* mtxOut);
            bx::Vec3 getCameraPosition();
            void setCamera(bx::Vec3 position, bx::Vec3 lookAt);
            void setCameraPosition(bx::Vec3 position);
            void setCameraLookAt(bx::Vec3 position);
            void updateCamera();

            virtual void addShader(Shader* shader);
            virtual Shader* getShader(std::string path);

            // Frame capture. Call requestCapture() before renderFrame() and the final (post-processed)
            // image of that frame is copied back for the CPU. readCapture() blocks until the GPU has
            // finished and returns it as tightly packed 8-bit RGBA, width * height * 4 bytes.
            void requestCapture();
            virtual bool readCapture(std::vector<uint8_t>& rgbaOut);
            bool saveCapturePNG(const std::string& path);

            int getWidth() { return m_width; }
            int getHeight() { return m_height; }

            int getFrameIndex() { return m_frameIndex; }
            int getSampleCount() { return m_sampleCount; }
            int getAccumulatedSamples() { return m_accumulatedSamples; }
    };
}

#endif // RENDERER_HEADER_GUARD
