#include <origo/shader/ShaderContainer.h>

int main()
{
    using namespace origo::shader;
    const auto result = ShaderContainer::Open({});
    const auto* error = std::get_if<ContainerError>(&result);
    return error && *error == ContainerError::Truncated ? 0 : 1;
}
