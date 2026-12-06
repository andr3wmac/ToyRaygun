/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef ENGINE_HEADER_GUARD
#define ENGINE_HEADER_GUARD

#include <string>
#include <stdio.h>
#include <SDL.h>
#undef main

#if defined(_WIN32)
#    define PLATFORM_WINDOWS 1
#    if defined(_WIN64)
#       define PLATFORM_WINDOWS_64 1
#    endif
#elif defined(__APPLE__)
#    define PLATFORM_OSX 1
#elif defined(__linux__)
#    define PLATFORM_LINUX 1
#endif
 
// Which rendering backends are compiled into this build is decided by the build system (see premake5.lua), not by the platform.
// A single build can contain several backends and the one used is selected at runtime.
#if !defined(TOYRAYGUN_BACKEND_D3D12) && !defined(TOYRAYGUN_BACKEND_METAL) && !defined(TOYRAYGUN_BACKEND_VULKAN)
#    error "No rendering backend enabled. Define TOYRAYGUN_BACKEND_D3D12, TOYRAYGUN_BACKEND_METAL and/or TOYRAYGUN_BACKEND_VULKAN."
#endif

namespace toyraygun
{
    class Shader;
    class Renderer;

    enum class RenderBackend
    {
        None = 0,
        D3D12,
        Metal,
        Vulkan,
        Count
    };

    class Engine
    {
        protected:
            static Engine* m_instance;

            RenderBackend m_backend;
            int m_width;
            int m_height;
            bool m_quit;
            bool m_headless;
            bool m_imguiEnabled;
            SDL_Window* m_window;
            SDL_Renderer* m_renderer;

            // Mouse look state, see isMouseLookActive().
            bool m_mouseLook;
            float m_mouseLookDeltaX;
            float m_mouseLookDeltaY;

            Engine();
            void setMouseLook(bool active);

            // Window and the ImGui SDL2 platform backend attached to it, for the current backend.
            bool createWindow(int x, int y);
            bool initImGuiPlatform();

        public:
            static Engine* instance();
            static void initPIXDebugger();

            // Backend selection.
            static bool isBackendAvailable(RenderBackend backend);
            static RenderBackend getDefaultBackend();
            static RenderBackend parseBackendName(const std::string& name);
            static const char* getBackendName(RenderBackend backend);

            // Whether the backend can render offscreen without a window.
            static bool isHeadlessSupported(RenderBackend backend);

            // Factories and paths, these depend on the backend passed to init().
            static Shader* createShader();
            static Renderer* createRenderer();
            static std::string getRuntimeShaderPath();
            static std::string getRuntimeShaderExt();

            // When headless no window is created and the renderer draws to offscreen targets.
            virtual bool init(int width, int height, RenderBackend backend, bool headless = false);
            virtual void destroy();

            // Switching backend at runtime. The caller destroys and deletes the renderer (and so its shaders) first, 
            // then calls setBackend() and creates new ones with createRenderer() and createShader(). setBackend() 
            // replaces the window with a new one in the same place, the ImGui context carries over. D3D12 and Vulkan 
            // can switch between each other, Metal is the only backend on its platform.
            bool canSwitchToBackend(RenderBackend backend);
            bool setBackend(RenderBackend backend);

            virtual RenderBackend getBackend();
            virtual bool isHeadless();
            virtual int getWidth();
            virtual int getHeight();
            virtual bool hasQuit();
            virtual void pollEvents();

            // Input, gathered by pollEvents(). Input that ImGui is using (hovering or dragging one of
            // its windows, typing into a text field) isn't reported here.
            bool isKeyDown(SDL_Scancode key);

            // Mouse look: active while the right mouse button is held after being pressed outside of
            // any ImGui window. The cursor is hidden and locked (SDL relative mode) meanwhile, and the
            // delta is the mouse movement in pixels since the previous pollEvents().
            bool isMouseLookActive() { return m_mouseLook; }
            void getMouseLookDelta(float& dxOut, float& dyOut);

            // Dear ImGui frame, only valid when isImGuiEnabled(). Build the UI between these, after
            // the renderer's beginImGuiFrame() and before its renderFrame().
            bool isImGuiEnabled() { return m_imguiEnabled; }
            void beginImGuiFrame();
            void endImGuiFrame();

            // nullptr when headless.
            SDL_Window* getWindow() { return m_window; }

            // Only created for backends that present through SDL's renderer (Metal), otherwise nullptr.
            SDL_Renderer* getRenderer() { return m_renderer; }
    };
}

#endif // ENGINE_HEADER_GUARD
