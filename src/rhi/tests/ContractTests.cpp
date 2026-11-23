#include "FakeBackend.h"

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

// Contracts of the shared RHI code, checked on the fake backend without a GPU.
namespace
{
    namespace rhi = origo::rhi;
    namespace fake = rhi::fake;
    using rhi::CompletionStatus;

    constexpr rhi::TextureDesc kTarget{4, 4};
    constexpr rhi::TextureTransition kToColorTarget{
        rhi::ImageLayout::Undefined,
        rhi::ImageLayout::ColorAttachment,
        {rhi::PipelineStage::None, rhi::Access::None},
        {rhi::PipelineStage::ColorAttachmentOutput, rhi::Access::ColorAttachmentWrite}};

    void Require(bool condition, const std::string& message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void CheckError(const rhi::RhiError& error)
    {
        throw std::runtime_error(error.operation + ": " + error.message);
    }

    void Check(const std::optional<rhi::RhiError>& error)
    {
        if (error)
        {
            CheckError(*error);
        }
    }

    template <class T, class... Results> T Take(std::variant<T, Results...> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            CheckError(*error);
        }
        if (auto* value = std::get_if<T>(&result))
        {
            return std::move(*value);
        }
        throw std::runtime_error("unexpected RHI result");
    }

    rhi::Device CreateDevice(rhi::Instance& instance)
    {
        const auto candidates = Take(instance.EnumerateAdapters());
        Require(candidates.size() == 1 && candidates.front().rejectionReasons.empty(),
                "the fake adapter is not usable");
        return Take(instance.CreateDevice(candidates.front().id));
    }

    // The shared code broke no native rule, and teardown destroyed every native object.
    void RequireClean(const fake::Gpu& gpu)
    {
        if (!gpu.violations.empty())
        {
            throw std::runtime_error("native rule broken: " + gpu.violations.front());
        }
        const auto& live = gpu.live;
        Require(!live.instances && !live.devices && !live.storages && !live.textures &&
                    !live.buffers,
                "native objects remained after teardown");
    }

    // A submitted batch keeps its texture until the GPU completes the batch, then releases it.
    void CheckSmoke()
    {
        fake::Gpu gpu;
        {
            auto instance = fake::CreateInstance(gpu);
            Require(gpu.live.instances == 1, "the fake native instance was not created");
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            auto texture = Take(device.CreateTexture(kTarget));
            auto list = Take(queue.Begin());
            Check(list.Barrier(texture, kToColorTarget));
            const auto point = Take(queue.Submit(std::move(list)));
            Require(gpu.submitted == point.GetValue(), "the batch did not reach the fake queue");
            {
                // Dropping the public handle leaves the texture with the submitted batch.
                auto dropped = std::move(texture);
            }
            Require(gpu.live.textures == 1, "the texture was released before its batch completed");
            Require(Take(queue.Query(point)) == CompletionStatus::Pending,
                    "an unfinished batch was reported complete");
            Require(gpu.live.textures == 1, "a poll released the texture of an unfinished batch");

            gpu.Complete(point.GetValue());
            Require(Take(queue.Query(point)) == CompletionStatus::Completed,
                    "a finished batch was not reported complete");
            Require(gpu.live.textures == 0, "the texture outlived its completed batch");
            Check(std::move(device).Shutdown());
        }
        Require(gpu.CountCalls(fake::Operation::Submit) == 1, "expected one native submission");
        Require(gpu.CountCalls(fake::Operation::ShutdownWait) == 1,
                "shutdown did not confirm the last submission");
        RequireClean(gpu);
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "expected a contract test name");
        const std::string_view name = argv[1];
        if (name == "smoke")
        {
            CheckSmoke();
            return 0;
        }
        throw std::runtime_error("unknown contract test: " + std::string(name));
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
