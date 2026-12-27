#include <origo/render/SceneSession.h>

#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>

#include <cstdio>

namespace
{
    // Force the final executable to resolve the session implementation without a device.
    auto* volatile createSession = &origo::render::SceneSession::Create;

    bool CheckCompute(const char* path)
    {
        using namespace origo::shader;
        const auto file = origo::core::ReadBinaryFile(path);
        const auto* bytes = std::get_if<std::vector<std::byte>>(&file);
        if (!bytes)
        {
            return false;
        }
        const auto result = ShaderContainer::Open(*bytes);
        const auto* container = std::get_if<ShaderContainer>(&result);
        if (!container || !container->GetEntryCount())
        {
            return false;
        }
        for (size_t i = 0; i < container->GetEntryCount(); ++i)
        {
            const auto entry = container->GetEntry(i);
            if (!entry || entry->bytecode.empty() ||
                entry->key.profile != TargetProfile::VulkanSpirv16 ||
                entry->key.binding != BindingStrategy::VulkanMutableV1 ||
                entry->key.stage != ShaderStage::Compute)
            {
                return false;
            }
        }
        std::printf("%s: %zu Vulkan compute entries\n", path, container->GetEntryCount());
        return true;
    }
}

int main()
{
    if (!createSession)
    {
        return 1;
    }
    for (const auto* path : {"SceneShaders/ClearSceneTable.orsc",
                             "SceneShaders/ScatterSceneTable.orsc", "SceneShaders/ProbeScene.orsc"})
    {
        if (!CheckCompute(path))
        {
            std::fprintf(stderr, "Missing or incompatible Vulkan compute container: %s\n", path);
            return 1;
        }
    }
    return 0;
}
