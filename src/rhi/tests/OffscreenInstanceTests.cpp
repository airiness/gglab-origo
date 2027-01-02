#include <origo/core/Require.h>
#include <origo/rhi/Surface.h>

#include <iostream>

namespace
{
    using namespace origo::rhi;

    template <typename T>
    concept HasSurfaceCreation = requires(Instance& instance) { T::Create(instance, {}); };

    static_assert(!HasSurfaceCreation<Surface>);

    void CheckRejection(BackendKind backend)
    {
        const auto result = Instance::Create({backend, true});
        const auto& error = std::get<RhiError>(result);
        origo::core::Require(error.kind == RhiErrorKind::Backend && !error.backendCode &&
                                 error.operation == "instance creation" &&
                                 error.message.find("window implementation") != std::string::npos,
                             FormatError(error));
        std::cout << FormatError(error) << '\n';
    }
}

int main()
{
    try
    {
#if ORIGO_RHI_HAS_VULKAN
        CheckRejection(BackendKind::Vulkan);
#endif
#if ORIGO_RHI_HAS_D3D12
        CheckRejection(BackendKind::D3D12);
#endif
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
