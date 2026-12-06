/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "Renderer.h"
#include "Texture.h"

#include <cstring>

using namespace toyraygun;

Renderer::Renderer() :
    m_raytracingMode(RaytracingMode::Hardware),
    m_hardwareRaytracingSupported(false),
    m_frameIndex(0),
    m_sampleCount(0),
    m_framesRendered(0),
    m_accumulatedSamples(0),
    m_captureRequested(false),
    m_imguiInitialized(false),
    m_eye(0.0f, 0.0, 0.0f),
    m_up(0.0f, 1.0, 0.0f),
    m_at(0.0f, 0.0, 0.0f)
{

}

Renderer::~Renderer()
{
    for (Shader* shader : m_shaders)
    {
        delete shader;
    }
}

const char* Renderer::getRaytracingModeName(RaytracingMode mode)
{
    return (mode == RaytracingMode::Hardware) ? "Hardware" : "Software";
}

bool Renderer::init()
{
    Engine* engine = Engine::instance();
    setViewportSize(engine->getWidth(), engine->getHeight());

	return false;
}

void Renderer::setViewportSize(int width, int height)
{
    m_width = width;
    m_height = height;
    m_aspectRatio = float(width) / float(height);
}

void Renderer::destroy()
{

}

void Renderer::loadScene(Scene* scene)
{

}

void Renderer::addShader(Shader* shader)
{
    m_shaders.push_back(shader);
}

Shader* Renderer::getShader(std::string path)
{
    for (int i = 0; i < m_shaders.size(); ++i)
    {
        if (m_shaders[i]->m_path == path)
        {
            return m_shaders[i];
        }
    }

    return nullptr;
}

bool Renderer::prepareWindowFrame()
{
    return true;
}

void Renderer::renderFrame()
{
    m_frameIndex = m_framesRendered++;
    m_sampleCount = m_accumulatedSamples++;
}

void Renderer::resetAccumulation()
{
    m_accumulatedSamples = 0;
}

void Renderer::beginImGuiFrame()
{
    // Nothing by default. Backends whose ImGui renderer backend needs per frame setup override this.
}

void Renderer::fillUniforms(Uniforms& uniforms)
{
    uniforms.frameIndex = m_frameIndex;
    uniforms.sampleCount = m_sampleCount;
    uniforms.width = m_width;
    uniforms.height = m_height;

    uniforms.camera.position.set(m_eye);

    float invViewProjMtx[16];
    bx::mtxInverse(invViewProjMtx, m_viewProjMtx);
    uniforms.camera.invViewProjMtx.set(invViewProjMtx);

    uniforms.light.position.set(bx::Vec3(0.0f, 1.98f, 0.0f));
    uniforms.light.forward.set(bx::Vec3(0.0f, -1.0f, 0.0f));
    uniforms.light.right.set(bx::Vec3(0.25f, 0.0f, 0.0f));
    uniforms.light.up.set(bx::Vec3(0.0f, 0.0f, 0.25f));
    uniforms.light.color.set(bx::Vec3(1.0f, 1.0f, 1.0f));
}

void Renderer::requestCapture()
{
    m_captureRequested = true;
}

bool Renderer::readCapture(std::vector<uint8_t>& rgbaOut)
{
    // Not supported by this backend.
    return false;
}

bool Renderer::saveCapturePNG(const std::string& path)
{
    std::vector<uint8_t> rgba;
    if (!readCapture(rgba))
    {
        return false;
    }

    return Texture::writePNG(path, m_width, m_height, 4, rgba.data());
}

void Renderer::getViewProjMtx(float* mtxOut)
{
    std::memcpy(mtxOut, m_viewProjMtx, sizeof(m_viewProjMtx));
}

bx::Vec3 Renderer::getCameraPosition()
{
    return m_eye;
}

void Renderer::setCamera(bx::Vec3 position, bx::Vec3 lookAt)
{
    m_eye = position;
    m_at = lookAt;
    updateCamera();
}

void Renderer::setCameraPosition(bx::Vec3 position)
{
    m_eye = position;
    updateCamera();
}

void Renderer::setCameraLookAt(bx::Vec3 position)
{
    m_at = position;
    updateCamera();
}

void Renderer::updateCamera()
{
    bx::mtxLookAt(m_viewMtx, m_eye, m_at, m_up, bx::Handedness::Right);
    bx::mtxProj(m_projMtx, 45.0f, m_aspectRatio, 1.0f, 125.0f, true, bx::Handedness::Right);
    bx::mtxMul(m_viewProjMtx, m_viewMtx, m_projMtx);

    // The accumulated image was rendered from the old viewpoint.
    resetAccumulation();
}
