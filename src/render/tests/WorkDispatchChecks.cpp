#include "WorkDispatchChecks.h"

#include "shaders/SceneLayout.h"

#include <origo/core/Require.h>
#include <origo/render/test/WorkBudget.h>
#include <origo/shader/ShaderContainer.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iostream>

namespace origo::render::test
{
    namespace
    {
        using core::Require;
        using Dispatch = rhi::test::RecordedDispatch;
        using Bytes = std::span<const std::byte>;
        namespace rg = rendergraph;

        bool MatchesKernel(const Dispatch& command, Bytes artifact)
        {
            const auto container =
                std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(artifact));
            for (size_t i = 0; i < container.GetEntryCount(); ++i)
            {
                const auto entry = container.GetEntry(i).value();
                if (entry.key.profile == shader::TargetProfile::VulkanSpirv16 &&
                    entry.key.binding == shader::BindingStrategy::VulkanMutableV1 &&
                    entry.key.stage == shader::ShaderStage::Compute &&
                    entry.entryPoint == command.entryPoint &&
                    entry.threadGroupSize == command.threadGroupSize &&
                    std::ranges::equal(entry.bytecode, command.bytecode))
                {
                    return true;
                }
            }
            return false;
        }

        template <typename T> T Decode(Bytes bytes)
        {
            Require(bytes.size() == sizeof(T), "Incorrect work argument size");
            T value;
            std::memcpy(&value, bytes.data(), sizeof(value));
            return value;
        }

        uint64_t ExpectedStride(std::string_view name)
        {
            if (name == "Scene geometry")
            {
                return 0;
            }
            if (name == "instances")
            {
                return sizeof(SceneAbi::InstanceRecord);
            }
            if (name == "geometries")
            {
                return sizeof(SceneAbi::GeometryRecord);
            }
            if (name == "materials")
            {
                return sizeof(SceneAbi::MaterialRecord);
            }
            if (name == "material maps")
            {
                return sizeof(SceneAbi::MaterialMapRecord);
            }
            if (name == "Work checks")
            {
                return kCheckBytes;
            }
            return name == "Compact work" || name == "Fixed geometry work" ? kItemBytes
                                                                           : kMetadataBytes;
        }

        // Descriptor indices are local to a recording. Compare the resources behind the indices
        // across passes, including UAV -> SRV transitions, rather than comparing slot numbers.
        struct Bindings
        {
            const SceneGraphDiagnostics& snapshot;
            const ScenePublishReceipt& receipt;
            uint32_t maps;
            std::map<rg::ResourceIndex, uint64_t> targets;
            std::vector<std::byte> view;

            ResidentWorkInputs ResidentInputs() const
            {
                ResidentWorkInputs inputs;
                for (const auto& [id, buffer] : targets)
                {
                    const auto& resource = snapshot.graph.resources.at(id);
                    if (resource.origin == rg::ResourceOrigin::Imported)
                    {
                        inputs.buffers.emplace(resource.name, buffer);
                    }
                }
                // The root is checked per submission: the serial and descriptor slots can change.
                using View = SceneAbi::SceneViewConstants;
                Require(view.size() == sizeof(View), "Missing resident scene view");
                inputs.view.assign(view.begin() + offsetof(View, worldToClip),
                                   view.begin() + offsetof(View, padding1));
                return inputs;
            }

            void Check(const Dispatch& actual, const rg::RecordedCommand& expected, Bytes shader,
                       std::initializer_list<uint32_t> indices, bool shared = false)
            {
                Require(MatchesKernel(actual, shader), "Wrong work compute program");
                Require(actual.groups == std::get<std::array<uint32_t, 3>>(expected.arguments),
                        "Backend and graph disagree on work groups");
                const auto& pass = snapshot.graph.passes.at(expected.pass);
                size_t binding = 0;
                size_t descriptor = 0;
                uint32_t geometryBytes = 0;
                const auto check = [&](uint32_t index)
                {
                    const auto& access = pass.accesses.at(expected.accesses.at(binding++));
                    const auto id = access.input.resource;
                    const auto& name = snapshot.graph.resources.at(id).name;
                    const auto& bound = actual.descriptors.at(descriptor++);
                    using Kind = rhi::DescriptorKind;
                    const auto kind = access.use.usage == rg::Usage::StructuredUav
                                          ? Kind::StructuredBufferUav
                                      : name == "Scene geometry" ? Kind::RawBufferSrv
                                                                 : Kind::StructuredBufferSrv;
                    Require(index && index == bound.index && bound.kind == kind &&
                                rg::ResourceRange{bound.range} == access.ranges.at(0) &&
                                bound.strideBytes == ExpectedStride(name),
                            "Wrong work descriptor index, kind, range or stride");
                    if (kind == Kind::RawBufferSrv)
                    {
                        Require(geometryBytes == bound.range.sizeBytes,
                                "Wrong Consume geometry storage size");
                    }
                    const auto [it, inserted] = targets.try_emplace(id, bound.resource);
                    Require(bound.resource && it->second == bound.resource &&
                                (!inserted || std::ranges::count_if(
                                                  targets, [&](const auto& pair)
                                                  { return pair.second == bound.resource; }) == 1),
                            "Work descriptor targets a different buffer");
                };
                if (shared)
                {
                    ++binding; // The constant buffer is not a bindless descriptor.
                    // The backing slice can include device-alignment padding.
                    constexpr auto kViewBytes = sizeof(SceneAbi::SceneViewConstants);
                    Require(actual.constants.size() >= kViewBytes, "Missing work view");
                    const auto constants = Bytes(actual.constants).first(kViewBytes);
                    const auto frozen = Decode<SceneAbi::SceneViewConstants>(constants);
                    const auto& root = frozen.scene;
                    geometryBytes = frozen.geometryStorageBytes;
                    if (view.empty())
                    {
                        view.assign(constants.begin(), constants.end());
                    }
                    Require(std::ranges::equal(constants, view) &&
                                root.materialMapCapacity == maps && root.instanceCapacity == 1 &&
                                root.geometryCapacity == 1 && root.materialCapacity == 1 &&
                                (uint64_t{root.serialHigh} << 32 | root.serialLow) ==
                                    receipt.sequence &&
                                (uint64_t{root.revisionHigh} << 32 | root.revisionLow) ==
                                    receipt.revision,
                            "Backend received a different frozen scene view");
                    for (const auto index :
                         {root.instances, root.geometries, root.materials, root.materialMaps})
                    {
                        check(index);
                    }
                }
                for (const auto index : indices)
                {
                    check(index);
                }
                Require(binding == expected.accesses.size() &&
                            descriptor == actual.descriptors.size() &&
                            (shared || actual.constants.empty()),
                        "Unexpected work bindings");
            }
        };

        void CheckConsumer(Bindings& bindings, const rg::RecordedCommand& expected, Bytes shader,
                           const Dispatch& dispatch, uint32_t capacity)
        {
            const auto push = Decode<SceneAbi::ConsumeWorkIndices>(dispatch.push);
            Require(push.capacity == capacity, "Wrong Consume capacity");
            bindings.Check(
                dispatch, expected, shader,
                {push.geometryData, push.items, push.bucket, push.checks, push.diagnostics}, true);
        }

        void ChallengeConsumer(const Bindings& valid, const rg::RecordedCommand& expected,
                               Bytes shader, const Dispatch& dispatch, uint32_t capacity)
        {
            const auto reject = [&](std::string_view message, const auto& corrupt)
            {
                auto trial = dispatch;
                auto bindings = valid;
                corrupt(trial);
                try
                {
                    CheckConsumer(bindings, expected, shader, trial, capacity);
                }
                catch (const std::runtime_error& error)
                {
                    if (message != error.what())
                    {
                        throw;
                    }
                    std::cout << "Expected backend dispatch failure: " << message << '\n';
                    return;
                }
                throw std::runtime_error("Accepted corrupted backend consumer");
            };
            // Same graph and dispatch groups, but every thread would return early.
            reject("Wrong Consume capacity",
                   [](Dispatch& trial)
                   {
                       auto push = Decode<SceneAbi::ConsumeWorkIndices>(trial.push);
                       push.capacity = 0;
                       std::memcpy(trial.push.data(), &push, sizeof(push));
                   });
            reject("Wrong work descriptor index, kind, range or stride",
                   [](Dispatch& trial)
                   {
                       auto push = Decode<SceneAbi::ConsumeWorkIndices>(trial.push);
                       std::swap(push.items, push.bucket);
                       std::memcpy(trial.push.data(), &push, sizeof(push));
                   });
            reject("Work descriptor targets a different buffer", [](Dispatch& trial)
                   { trial.descriptors.back().resource = trial.descriptors.front().resource; });
            reject("Wrong work compute program", [](Dispatch& trial) { trial.bytecode.clear(); });
        }
    }

    ResidentWorkInputs CheckWorkDispatches(const rhi::test::TestDevice& backend, size_t first,
                                           const SceneShaderArtifacts& shaders,
                                           const ScenePublishReceipt& receipt, uint32_t maps,
                                           const GeometryWorkRequest& request)
    {
        const auto capacity = request.capacity.value_or(maps);
        const auto cull = uint32_t{request.frustumCulling};
        const auto& snapshot =
            *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(receipt.graphDiagnostics);
        const auto& compact = shaders.work.value();
        const auto& detailed = compact.detailed.value();
        Bindings bindings{snapshot, receipt, maps};
        auto next = first;
        for (const auto& expected : snapshot.run.commands)
        {
            if (std::holds_alternative<rhi::DrawArguments>(expected.arguments))
            {
                continue;
            }
            const auto actual = backend.GetRecordedDispatch(next++);
            if (expected.name == "Clear fixed work")
            {
                const auto push = Decode<SceneAbi::ClearIndices>(actual.push);
                Require(push.capacity == maps, "Wrong fixed clear capacity");
                bindings.Check(actual, expected, detailed.clearFixed, {push.table});
            }
            else if (expected.name == "Build fixed work")
            {
                const auto push = Decode<SceneAbi::FixedWorkIndices>(actual.push);
                Require(push.frustumCulling == cull, "Wrong fixed culling mode");
                bindings.Check(actual, expected, detailed.buildFixed, {push.output}, true);
            }
            else if (expected.name == "Clear compact work")
            {
                const auto push = Decode<SceneAbi::ClearCompactIndices>(actual.push);
                Require(push.capacity == std::max(1u, capacity), "Wrong physical list capacity");
                bindings.Check(actual, expected, compact.clear,
                               {push.items, push.counts, push.diagnostics});
            }
            else if (expected.name == "Append work")
            {
                const auto push = Decode<SceneAbi::AppendWorkIndices>(actual.push);
                Require(push.capacity == capacity && push.frustumCulling == cull,
                        "Wrong Append capacity or culling mode");
                bindings.Check(actual, expected, compact.append,
                               {push.items, push.counts, push.diagnostics}, true);
            }
            else if (expected.name == "Finalize work")
            {
                const auto push = Decode<SceneAbi::FinalizeWorkIndices>(actual.push);
                Require(push.capacity == capacity, "Wrong Finalize capacity");
                bindings.Check(actual, expected, compact.finalize, {push.counts, push.bucket});
            }
            else if (expected.name == "Clear work checks")
            {
                const auto push = Decode<SceneAbi::ClearWorkChecksIndices>(actual.push);
                Require(push.capacity == capacity, "Wrong check clear capacity");
                bindings.Check(actual, expected, detailed.clearChecks, {push.checks});
            }
            else
            {
                Require(expected.name == "Consume work" && capacity,
                        "Unexpected resident dispatch");
                CheckConsumer(bindings, expected, detailed.consume, actual, capacity);
                ChallengeConsumer(bindings, expected, detailed.consume, actual, capacity);
            }
        }
        Require(next == backend.GetDispatchAttempts(), "Unaccounted backend dispatch");
        return bindings.ResidentInputs();
    }
}
