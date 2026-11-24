#pragma once

#include <cstddef>

namespace origo::shader
{
    template <typename Scalar, std::size_t Components>
    struct alignas(Components == 3 ? alignof(Scalar) : sizeof(Scalar) * Components) SharedVector
    {
        static_assert(Components >= 2 && Components <= 4);
        Scalar components[Components];
    };

    struct alignas(16) ColumnMajorFloat4x4
    {
        SharedVector<float, 4> columns[4];
    };
}
