#pragma once

#include <origo/rhi/Device.h>

#include <filesystem>

namespace origo::shader::tests
{
    using SubmitWriteBuffer = void (*)(rhi::Device&, rhi::CommandList, rhi::BufferHandle,
                                       rhi::OwnedComputePipeline&, const rhi::BindingArguments&);

    void CheckWriteBuffer(rhi::Device& device, const std::filesystem::path& artifact,
                          SubmitWriteBuffer submit);
}
