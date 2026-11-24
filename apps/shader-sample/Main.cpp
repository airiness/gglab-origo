#include "WriteBuffer.h"

#include <cstdio>

int main()
{
    const auto [x, y, z] = origo::shader::WriteBuffer::kThreadGroupSize;
    std::printf("%s (%u, %u, %u)\n", origo::shader::WriteBuffer::kEntryPoint, x, y, z);
}
