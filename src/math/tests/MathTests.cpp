#include <origo/math/Math.h>

#include <glm/mat3x2.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>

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

    bool CheckFiniteValues()
    {
        using origo::math::IsFinite;

        constexpr std::array finiteValues{0.0f, -1.0f, std::numeric_limits<float>::max()};
        if (!IsFinite(glm::vec3{1.0f}) || !IsFinite(glm::vec4{-1.0f}) ||
            !IsFinite(glm::mat4{0.0f}) || !IsFinite(finiteValues) ||
            !IsFinite(std::span<const float>{}))
        {
            std::fputs("Expected finite vectors, a finite singular matrix, and finite spans\n",
                       stderr);
            return false;
        }

        constexpr float infinity = std::numeric_limits<float>::infinity();
        constexpr std::array invalidValues{std::numeric_limits<float>::quiet_NaN(), infinity,
                                           -infinity};
        for (float value : invalidValues)
        {
            glm::mat4 matrix{1.0f};
            matrix[3][2] = value;
            std::array spanValues{1.0f, value};
            if (IsFinite(glm::vec3{0.0f, 0.0f, value}) ||
                IsFinite(glm::vec4{0.0f, 0.0f, 0.0f, value}) || IsFinite(matrix) ||
                IsFinite(spanValues) || IsFinite(std::span{spanValues}) ||
                !IsFinite(std::span{spanValues}.first(1)))
            {
                std::fputs("Expected finite checks to reject NaN and both infinities in range\n",
                           stderr);
                return false;
            }
        }

        glm::mat3x2 rectangular{glm::vec2{1.0f, 2.0f}, glm::vec2{3.0f, 4.0f},
                                glm::vec2{5.0f, 6.0f}};
        if (!IsFinite(rectangular))
        {
            std::fputs("Expected a finite three-column, two-row matrix\n", stderr);
            return false;
        }
        rectangular[2][1] = std::numeric_limits<float>::quiet_NaN();
        if (IsFinite(rectangular))
        {
            std::fputs(
                "Expected the NaN in the final column of a rectangular matrix to be rejected\n",
                stderr);
            return false;
        }
        return true;
    }

    bool CheckInvertibleAffine()
    {
        glm::mat4 singular{1.0f};
        singular[1][1] = 0.0f;
        // The third row is exactly the sum of the first two. A rounded double determinant
        // can leave a nonzero residual after cancellation of the large triple products.
        const glm::mat4 dependentRows{glm::vec4{1000000, 1, 1000001, 0},
                                      glm::vec4{1000001, 1000000, 2000001, 0},
                                      glm::vec4{2, 999999, 1000001, 0}, glm::vec4{0, 0, 0, 1}};
        auto independentRows = dependentRows;
        independentRows[2][2] += 1.0f;
        glm::mat4 nonAffine{1.0f};
        nonAffine[0][3] = 0.25f;
        glm::mat4 mirror{1.0f};
        mirror[0][0] = -1.0f;
        glm::mat4 tinyScale{1e-20f};
        tinyScale[3][3] = 1.0f;

        struct AffineCase
        {
            glm::mat4 matrix;
            bool invertibleAffine;
            const char* label;
        };
        const std::array cases{AffineCase{singular, false, "singular matrix"},
                               AffineCase{dependentRows, false, "non-diagonal singular matrix"},
                               AffineCase{independentRows, true, "perturbed dependent rows"},
                               AffineCase{nonAffine, false, "non-affine matrix"},
                               AffineCase{mirror, true, "invertible mirror"},
                               AffineCase{tinyScale, true, "invertible tiny scale"}};
        for (const auto& test : cases)
        {
            if (origo::math::IsInvertibleAffine(test.matrix) != test.invertibleAffine)
            {
                std::fprintf(stderr, "Expected %s to %s the affine check\n", test.label,
                             test.invertibleAffine ? "pass" : "fail");
                return false;
            }
        }
        return true;
    }

    constexpr glm::mat4 kAsymmetricMatrix{glm::vec4{1, 2, 3, 4}, glm::vec4{5, 6, 7, 8},
                                          glm::vec4{9, 10, 11, 12}, glm::vec4{13, 14, 15, 16}};
    constexpr std::array<float, 16> kExpectedColumns{1, 2,  3,  4,  5,  6,  7,  8,
                                                     9, 10, 11, 12, 13, 14, 15, 16};
    static_assert(origo::math::ToColumnMajorArray(kAsymmetricMatrix) == kExpectedColumns);
}

int main()
{
    return CheckProjection() && CheckFiniteValues() && CheckInvertibleAffine() ? 0 : 1;
}
