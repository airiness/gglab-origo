#include "shaders/SceneLayout.h"

#include <origo/render/SceneSession.h>
#include <origo/rhi/test/TestDevice.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <malloc.h>
#include <new>

namespace
{
    using namespace origo;
    using namespace origo::render;

    struct AllocationCounts
    {
        const rhi::test::TestDevice& backend;
        const uint64_t lastSubmitted;
        size_t beforeEnqueue = 0;
        size_t afterEnqueue = 0;
    };

    thread_local AllocationCounts* activeCounts = nullptr;

    void CountAllocation()
    {
        if (activeCounts)
        {
            if (activeCounts->backend.GetLastSubmittedValue() > activeCounts->lastSubmitted)
            {
                ++activeCounts->afterEnqueue;
            }
            else
            {
                ++activeCounts->beforeEnqueue;
            }
        }
    }

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            std::cerr << message << std::endl;
            std::_Exit(EXIT_FAILURE);
        }
    }

    template <typename Value, typename Error> Value Take(std::variant<Value, Error> result)
    {
        Require(std::holds_alternative<Value>(result), "Expected operation to succeed");
        return std::get<Value>(std::move(result));
    }

    std::vector<std::byte> Load(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        Require(input.good() && input.tellg() > 0, "Could not open scene shader container");
        std::vector<std::byte> bytes(static_cast<size_t>(input.tellg()));
        input.seekg(0);
        Require(static_cast<bool>(input.read(reinterpret_cast<char*>(bytes.data()), bytes.size())),
                "Could not read scene shader container");
        return bytes;
    }

    void CheckHandoff(const SceneShaderArtifacts& shaders)
    {
        rhi::test::TestDevice backend{rhi::BindlessDesc{64, 8}};
        auto scene = Take(RenderScene::Create({1, 1, 1, 1}));
        const auto material = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const std::array sections{GeometrySection{0, 1, material}};
        const auto geometry = Take(scene.CreateGeometry({3, 1, {}, {1, 1, 0}, sections}));
        const auto instance = Take(scene.CreateInstance({geometry, glm::mat4(1.0f)}));
        auto session = Take(SceneSession::Create(backend.GetDevice(), scene, shaders));
        const std::array requests{SceneProbeRequest{instance, 0}};
        AllocationCounts counts{backend, backend.GetLastSubmittedValue()};
        activeCounts = &counts;
        auto publication = session->Publish(requests, true);
        activeCounts = nullptr;

        std::cout << "Scene submission handoff allocations before enqueue: " << counts.beforeEnqueue
                  << ", after enqueue: " << counts.afterEnqueue << '\n';
        Require(counts.beforeEnqueue > 0 && counts.afterEnqueue == 0,
                "Scene submission must not allocate after successful enqueue");
        const auto first = Take(std::move(publication));
        Require(first.probeStatus == SceneProbeStatus::Submitted &&
                    first.point.GetValue() == backend.GetLastSubmittedValue() &&
                    std::holds_alternative<std::shared_ptr<const SceneGraphDiagnostics>>(
                        first.graphDiagnostics),
                "Scene submission must hand off the probe group and recorded submission");

        Require(session->Poll().probes.empty() && backend.GetMapAttempts() == 0,
                "An incomplete probe must not be mapped");
        SceneAbi::ProbeResult value{};
        value.valid = 1;
        value.revisionLow = static_cast<uint32_t>(first.revision);
        value.serialLow = static_cast<uint32_t>(first.sequence);
        value.instanceSlot = instance.GetSlot();
        value.instanceGeneration = instance.GetGeneration();
        value.geometrySlot = geometry.GetSlot();
        value.geometryGeneration = geometry.GetGeneration();
        value.materialSlot = material.GetSlot();
        value.materialGeneration = material.GetGeneration();
        value.flags = SceneAbi::kRasterEnabled;
        value.baseColor = {{1, 0, 0, 1}};
        value.transformedPoint = {{1, 2, 3, 1}};
        backend.SetNextReadbackBytes(std::as_bytes(std::span(&value, 1)));
        backend.Complete(first.point);
        const auto completed = session->Poll();
        Require(completed.probes.size() == 1 && backend.GetMapAttempts() == 1,
                "The completed probe must be delivered exactly once");
        const auto& result = completed.probes.front();
        const auto decoded = Take(result.value);
        Require(result.publication.point.GetValue() == first.point.GetValue() &&
                    result.publication.sequence == first.sequence &&
                    result.publication.revision == first.revision &&
                    result.request.instance == instance && decoded.geometry == geometry &&
                    decoded.material == material &&
                    decoded.transformedPoint == glm::vec4(1, 2, 3, 1),
                "The completed probe must keep its publication identity and data");
        Require(session->Close().canDestroy && !backend.HasBackendViolations(),
                "The published scene must close without abandoning resources");
    }
}

void* operator new(size_t bytes)
{
    CountAllocation();
    if (auto* result = std::malloc(bytes ? bytes : 1))
    {
        return result;
    }
    throw std::bad_alloc{};
}

void* operator new[](size_t bytes)
{
    return ::operator new(bytes);
}
void operator delete(void* pointer) noexcept
{
    std::free(pointer);
}
void operator delete[](void* pointer) noexcept
{
    std::free(pointer);
}
void operator delete(void* pointer, size_t) noexcept
{
    std::free(pointer);
}
void operator delete[](void* pointer, size_t) noexcept
{
    std::free(pointer);
}

void* operator new(size_t bytes, std::align_val_t alignment)
{
    CountAllocation();
    if (auto* result = _aligned_malloc(bytes ? bytes : 1, static_cast<size_t>(alignment)))
    {
        return result;
    }
    throw std::bad_alloc{};
}

void* operator new[](size_t bytes, std::align_val_t alignment)
{
    return ::operator new(bytes, alignment);
}

void operator delete(void* pointer, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}
void operator delete[](void* pointer, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}
void operator delete(void* pointer, size_t, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}
void operator delete[](void* pointer, size_t, std::align_val_t) noexcept
{
    _aligned_free(pointer);
}

int main(int argc, char** argv)
{
    Require(argc == 2, "Expected scene shader directory");
    const std::filesystem::path directory(argv[1]);
    const auto clear = Load(directory / "ClearSceneTable.orsc");
    const auto scatter = Load(directory / "ScatterSceneTable.orsc");
    const auto probe = Load(directory / "ProbeScene.orsc");
    CheckHandoff({clear, scatter, probe});
    return EXIT_SUCCESS;
}
