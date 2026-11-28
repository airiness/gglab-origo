#include <origo/math/Math.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace
{
    bool Near(float actual, float expected, const char* label)
    {
        if (std::abs(actual - expected) <= 1e-6f)
        {
            return true;
        }
        std::fprintf(stderr, "%s: expected %.8g, got %.8g\n", label, expected, actual);
        return false;
    }

    bool CheckProjection()
    {
        constexpr float nearPlane = 0.5f;
        constexpr float aspectRatio = 2.0f;
        const auto projection = origo::math::PerspectiveReverseZInfinite(
            std::numbers::pi_v<float> * 0.5f, aspectRatio, nearPlane);
        const auto nearClip = projection * glm::vec4{0.0f, 0.0f, -nearPlane, 1.0f};
        const auto fourNearClip = projection * glm::vec4{0.0f, 0.0f, -4.0f * nearPlane, 1.0f};
        const auto farClip = projection * glm::vec4{0.0f, 0.0f, -8192.0f * nearPlane, 1.0f};
        const auto corner =
            projection * glm::vec4{aspectRatio * nearPlane, nearPlane, -nearPlane, 1.0f};
        return Near(nearClip.w, nearPlane, "near clip w") &&
               Near(nearClip.z / nearClip.w, 1.0f, "near depth") &&
               Near(fourNearClip.w, 4.0f * nearPlane, "four-near clip w") &&
               Near(fourNearClip.z / fourNearClip.w, 0.25f, "four-near depth") &&
               Near(farClip.z / farClip.w, 1.0f / 8192.0f, "distant depth") &&
               Near(corner.x / corner.w, 1.0f, "right edge") &&
               Near(corner.y / corner.w, 1.0f, "top edge stays positive");
    }

    constexpr glm::mat4 kAsymmetricMatrix{glm::vec4{1, 2, 3, 4}, glm::vec4{5, 6, 7, 8},
                                          glm::vec4{9, 10, 11, 12}, glm::vec4{13, 14, 15, 16}};
    constexpr std::array<float, 16> kExpectedColumns{1, 2,  3,  4,  5,  6,  7,  8,
                                                     9, 10, 11, 12, 13, 14, 15, 16};
    static_assert(origo::math::ToColumnMajorArray(kAsymmetricMatrix) == kExpectedColumns);
}

int main()
{
    return CheckProjection() ? 0 : 1;
}
