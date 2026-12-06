/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "FreeCamera.h"
#include "Engine.h"

using namespace toyraygun;

// Scene units per second. The Cornell box is about 2 units across.
static const float kMoveSpeed = 1.5f;
static const float kFastMultiplier = 4.0f;

// Radians of rotation per pixel of mouse movement.
static const float kLookSensitivity = 0.0025f;

// Just short of straight up/down, where the view direction would be parallel to the up vector
// and the look-at matrix (and the yaw) would become undefined.
static const float kMaxPitch = bx::toRad(89.0f);

static const bx::Vec3 kWorldUp(0.0f, 1.0f, 0.0f);

FreeCamera::FreeCamera() :
    m_position(bx::InitZero),
    m_yaw(0.0f),
    m_pitch(0.0f)
{

}

void FreeCamera::setPose(bx::Vec3 position, bx::Vec3 lookAt)
{
    m_position = position;

    // Inverse of getForward().
    const bx::Vec3 dir = bx::normalize(bx::sub(lookAt, position));
    m_yaw = bx::atan2(dir.x, -dir.z);
    m_pitch = bx::clamp(bx::asin(dir.y), -kMaxPitch, kMaxPitch);
}

bx::Vec3 FreeCamera::getForward() const
{
    const float cosPitch = bx::cos(m_pitch);
    return bx::Vec3(
        bx::sin(m_yaw) * cosPitch,
        bx::sin(m_pitch),
        -bx::cos(m_yaw) * cosPitch);
}

bx::Vec3 FreeCamera::getLookAt() const
{
    return bx::add(m_position, getForward());
}

bool FreeCamera::update(Engine* engine, float deltaSeconds)
{
    bool changed = false;

    // Look. Moving the mouse right turns right, moving it down looks down.
    if (engine->isMouseLookActive())
    {
        float dx, dy;
        engine->getMouseLookDelta(dx, dy);
        if (dx != 0.0f || dy != 0.0f)
        {
            m_yaw += dx * kLookSensitivity;
            m_pitch = bx::clamp(m_pitch - dy * kLookSensitivity, -kMaxPitch, kMaxPitch);
            changed = true;
        }
    }

    // Move. Forward includes pitch (fly where you look), right stays horizontal.
    const bx::Vec3 forward = getForward();
    const bx::Vec3 right = bx::normalize(bx::cross(forward, kWorldUp));

    bx::Vec3 move(bx::InitZero);
    if (engine->isKeyDown(SDL_SCANCODE_W)) move = bx::add(move, forward);
    if (engine->isKeyDown(SDL_SCANCODE_S)) move = bx::sub(move, forward);
    if (engine->isKeyDown(SDL_SCANCODE_D)) move = bx::add(move, right);
    if (engine->isKeyDown(SDL_SCANCODE_A)) move = bx::sub(move, right);
    if (engine->isKeyDown(SDL_SCANCODE_E)) move = bx::add(move, kWorldUp);
    if (engine->isKeyDown(SDL_SCANCODE_Q)) move = bx::sub(move, kWorldUp);

    // Zero when nothing is held or opposite keys cancel out.
    if (bx::length(move) > 0.0f)
    {
        const bool fast = engine->isKeyDown(SDL_SCANCODE_LSHIFT) || engine->isKeyDown(SDL_SCANCODE_RSHIFT);
        const float speed = kMoveSpeed * (fast ? kFastMultiplier : 1.0f);

        // Normalized so diagonals aren't faster.
        m_position = bx::add(m_position, bx::mul(bx::normalize(move), speed * deltaSeconds));
        changed = true;
    }

    return changed;
}
