#include "WriteBuffer.h"

#include <origo/shader/ShaderContainer.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int wmain(int argc, wchar_t** argv)
{
    using namespace origo::shader;
    namespace fs = std::filesystem;
    const auto path = argc > 1
                          ? fs::path(argv[1])
                          : fs::absolute(argv[0]).parent_path() / "shaders" / "WriteBuffer.orsc";
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        std::wcerr << L"Cannot open shader container: " << path.c_str() << L'\n';
        return 1;
    }
    const std::string bytes{std::istreambuf_iterator<char>{stream},
                            std::istreambuf_iterator<char>{}};
    const auto parsed = ShaderContainer::Open(std::as_bytes(std::span(bytes)));
    if (const auto* error = std::get_if<ContainerError>(&parsed))
    {
        std::cerr << DescribeContainerError(*error) << '\n';
        return 1;
    }
    const auto& container = std::get<ShaderContainer>(parsed);
    constexpr ShaderIdentity expected{WriteBuffer::kProgramId, WriteBuffer::kLayoutSignature};
    constexpr TargetProfile profiles[]{
#if ORIGO_SHADER_SAMPLE_SPIRV
        TargetProfile::VulkanSpirv16,
#endif
#if ORIGO_SHADER_SAMPLE_DXIL
        TargetProfile::D3d12Sm66,
#endif
    };
    for (const auto profile : profiles)
    {
        const auto result = container.FindEntry(
            expected, {profile, BindingStrategy::Default, 0, ShaderStage::Compute});
        if (const auto* error = std::get_if<ContainerError>(&result))
        {
            std::cerr << DescribeContainerError(*error) << '\n';
            return 1;
        }
        const auto& entry = std::get<ShaderEntry>(result);
        if (entry.entryPoint != WriteBuffer::kEntryPoint ||
            entry.threadGroupSize != WriteBuffer::kThreadGroupSize)
        {
            std::cerr << "Shader entry metadata does not match the generated header\n";
            return 1;
        }
    }
    const auto [x, y, z] = WriteBuffer::kThreadGroupSize;
    std::printf("%s (%u, %u, %u)\n", WriteBuffer::kEntryPoint, x, y, z);
}
