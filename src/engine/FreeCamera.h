/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef FREE_CAMERA_HEADER_GUARD
#define FREE_CAMERA_HEADER_GUARD

#include <bx/math.h>

namespace toyraygun
{
    class Engine;

    // Fly-through camera driven by the Engine's input:
    //  - Right mouse button + drag: look around (yaw and pitch, no roll).
    //  - W/A/S/D: move forward/left/back/right along the view direction.
    //  - Q/E: move down/up along world Y.
    //  - Shift: move faster.
    // It only tracks position and orientation, pass getPosition() and getLookAt() to the renderer.
    class FreeCamera
    {
        public:
            FreeCamera();

            // Places the camera at position facing lookAt.
            void setPose(bx::Vec3 position, bx::Vec3 lookAt);

            // Applies this frame's input. Returns true if the camera moved or turned.
            bool update(Engine* engine, float deltaSeconds);

            bx::Vec3 getPosition() const { return m_position; }
            bx::Vec3 getForward() const;
            bx::Vec3 getLookAt() const;

        private:
            bx::Vec3 m_position;

            // Radians. Yaw 0 faces -Z, positive turns right (towards +X). Pitch 0 is level, positive looks up.
            float m_yaw;
            float m_pitch;
    };
}

#endif // FREE_CAMERA_HEADER_GUARD
