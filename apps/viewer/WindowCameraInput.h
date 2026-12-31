#pragma once

#include "OrbitCamera.h"
#include "WindowOutput.h"

#include <origo/platform/WindowEvent.h>

namespace origo::viewer
{
    // A drag belongs to the displayed image. A skipped acquire has no presentation callback.
    class WindowCameraInput
    {
    public:
        void Invalidate()
        {
            m_Image = {};
            m_Drag.reset();
        }

        void OnAcquireSkipped(rhi::AcquireStatus status)
        {
            if (status == rhi::AcquireStatus::OutOfDate)
            {
                Invalidate();
            }
        }

        void OnOutputSettled(const OutputSubmission& output)
        {
            if (output.presentation && output.presentation != rhi::PresentStatus::OutOfDate)
            {
                m_Image = render::FitScene(output.sceneExtent, output.target.extent).value();
            }
            else
            {
                Invalidate();
            }
        }

        [[nodiscard]] std::optional<platform::PointerButton> Drag() const { return m_Drag; }
        void EndDrag() { m_Drag.reset(); }

        [[nodiscard]] bool BeginDrag(platform::PointerButton button, glm::vec2 point)
        {
            if (!SceneCoordinates(m_Image, point))
            {
                return false;
            }
            m_Drag = button;
            m_DragPoint = point;
            return true;
        }

        [[nodiscard]] bool Zoom(OrbitCamera& camera, glm::vec2 point, float detents) const
        {
            if (!SceneCoordinates(m_Image, point))
            {
                return false;
            }
            camera.Zoom(detents);
            return true;
        }

        [[nodiscard]] bool Move(OrbitCamera& camera, glm::vec2 point)
        {
            if (!m_Drag)
            {
                return false;
            }
            const auto delta = point - m_DragPoint;
            m_DragPoint = point;
            if (*m_Drag == platform::PointerButton::Left)
            {
                camera.Orbit(delta);
            }
            else
            {
                camera.Pan(delta, m_Image.height);
            }
            return true;
        }

    private:
        rhi::Scissor m_Image{};
        glm::vec2 m_DragPoint{};
        std::optional<platform::PointerButton> m_Drag;
    };
}
