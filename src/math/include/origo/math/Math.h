#pragma once

#include <origo/core/DevAssert.h>

#include <glm/common.hpp>
#include <glm/mat4x4.hpp>
#include <glm/matrix.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <glm/vector_relational.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>

#if GLM_VERSION_MAJOR != 1 || GLM_VERSION_MINOR != 0 || GLM_VERSION_PATCH != 3
#error "Origo requires the pinned GLM 1.0.3 headers."
#endif

#if GLM_CONFIG_CLIP_CONTROL != GLM_CLIP_CONTROL_RH_NO ||                                           \
    GLM_CONFIG_ALIGNED_GENTYPES != GLM_DISABLE || GLM_CONFIG_CTOR_INIT != GLM_CTOR_INIT_DISABLE || \
    GLM_CONFIG_SWIZZLE != GLM_SWIZZLE_DISABLED || defined(GLM_FORCE_SIZE_T_LENGTH) ||              \
    defined(GLM_FORCE_EXPLICIT_CTOR) || defined(GLM_FORCE_XYZW_ONLY)
#error "Origo and its consumers must use the default GLM configuration."
#endif

namespace origo::math
{
    static_assert(sizeof(glm::vec3) == 3 * sizeof(float) && alignof(glm::vec3) == alignof(float));
    static_assert(sizeof(glm::vec4) == 4 * sizeof(float) && alignof(glm::vec4) == alignof(float));
    static_assert(sizeof(glm::mat4) == 16 * sizeof(float) && alignof(glm::mat4) == alignof(float));

    // A vector, matrix, or span is finite when every component is finite.
    [[nodiscard]] inline bool IsFinite(std::span<const float> values) noexcept
    {
        return std::ranges::all_of(values,
                                   [](float component) { return std::isfinite(component); });
    }

    template <glm::length_t Length, glm::qualifier Qualifier>
    [[nodiscard]] bool IsFinite(const glm::vec<Length, float, Qualifier>& value) noexcept
    {
        return !glm::any(glm::isnan(value)) && !glm::any(glm::isinf(value));
    }

    template <glm::length_t Columns, glm::length_t Rows, glm::qualifier Qualifier>
    [[nodiscard]] bool IsFinite(const glm::mat<Columns, Rows, float, Qualifier>& matrix) noexcept
    {
        for (glm::length_t column = 0; column < Columns; ++column)
        {
            if (!IsFinite(matrix[column]))
            {
                return false;
            }
        }
        return true;
    }

    // Check finite affine form and a nonzero determinant of the linear part.
    [[nodiscard]] inline bool IsInvertibleAffine(const glm::mat4& matrix) noexcept
    {
        if (matrix[0][3] != 0 || matrix[1][3] != 0 || matrix[2][3] != 0 || matrix[3][3] != 1 ||
            !IsFinite(matrix))
        {
            return false;
        }

        // Double intermediates keep the determinant in range for finite float inputs.
        return glm::determinant(glm::dmat3{glm::dmat4{matrix}}) != 0.0;
    }

    // Right-handed, Y up, w = -z. Near maps to 1 and infinite distance tends to 0.
    // The field of view is in (0, pi); aspect ratio and near plane are finite and positive.
    [[nodiscard]] inline glm::mat4 PerspectiveReverseZInfinite(float verticalFovRadians,
                                                               float aspectRatio,
                                                               float nearPlane) noexcept
    {
        ORIGO_DEV_ASSERT(verticalFovRadians > 0.0f &&
                         verticalFovRadians < std::numbers::pi_v<float>);
        ORIGO_DEV_ASSERT(std::isfinite(aspectRatio) && aspectRatio > 0.0f);
        ORIGO_DEV_ASSERT(std::isfinite(nearPlane) && nearPlane > 0.0f);

        const float scale = 1.0f / std::tan(verticalFovRadians * 0.5f);
        glm::mat4 projection{0.0f};
        projection[0][0] = scale / aspectRatio;
        projection[1][1] = scale;
        projection[2][3] = -1.0f;
        projection[3][2] = nearPlane;
        return projection;
    }

    // Serialize scalar values in column order, without relying on GLM's object representation.
    [[nodiscard]] constexpr std::array<float, 16>
    ToColumnMajorArray(const glm::mat4& matrix) noexcept
    {
        std::array<float, 16> values{};
        for (glm::length_t column = 0; column < 4; ++column)
        {
            for (glm::length_t row = 0; row < 4; ++row)
            {
                values[static_cast<std::size_t>(4 * column + row)] = matrix[column][row];
            }
        }
        return values;
    }
}
