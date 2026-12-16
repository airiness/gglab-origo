#include "WorkPrograms.h"

#include "SceneShaderTarget.h"
#include "ConsumptionInspection.h"
#include "WorkPush.h"
#include "shaders/FixedWorkLayout.h"

#include <SceneTestShaders/AppendWork.h>
#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearCompactWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <SceneTestShaders/ClearWorkChecks.h>
#include <SceneTestShaders/ConsumeWork.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>

#include <cstring>
#include <limits>

namespace origo::render::test
{
    using core::Require;
    static_assert(SceneTestAbi::kFaultNone == 0);
    using ClearReservations = detail::WorkPush<SceneAbi::ClearCompactIndices>;
    using RecordAppend = detail::WorkPush<SceneAbi::AppendWorkIndices>;
    using ClearLoads = detail::WorkPush<SceneAbi::ClearWorkChecksIndices>;
    using TraceConsumption = detail::WorkPush<SceneAbi::ConsumeWorkIndices>;
    static_assert(offsetof(ClearReservations, bindings) ==
                  offsetof(SceneTestAbi::ClearReservations, reservations));
    static_assert(offsetof(RecordAppend, bindings) ==
                  offsetof(SceneTestAbi::RecordAppend, reservations));
    static_assert(offsetof(ClearLoads, bindings) == offsetof(SceneTestAbi::ClearLoads, loads));
    static_assert(offsetof(TraceConsumption, bindings) ==
                  offsetof(SceneTestAbi::TraceConsumption, loads));

    template <typename Push> detail::WorkBindings Bindings(const Push& push)
    {
        static_assert(sizeof(Push) == sizeof(push.base) + sizeof(detail::WorkBindings));
        detail::WorkBindings bindings;
        std::memcpy(&bindings, core::Bytes(push).data() + sizeof(push.base), sizeof(bindings));
        return bindings;
    }

    WorkPrograms::WorkPrograms(rhi::Device& device, const std::filesystem::path& directory)
    {
        namespace clear = shader::ids::SceneTestShaders::ClearFixedWork;
        namespace build = shader::ids::SceneTestShaders::BuildFixedWork;
        const auto load = [&](const char* file, shader::ShaderIdentity identity, uint64_t variant,
                              uint32_t constantBytes, uint32_t pushBytes,
                              uint32_t threads = SceneAbi::kWorkGroupSize)
        {
            const auto bytes =
                std::get<std::vector<std::byte>>(core::ReadBinaryFile(directory / file));
            const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
            const auto container =
                std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(bytes));
            const auto entry = std::get<shader::ShaderEntry>(container.FindEntry(
                identity, target.MakeKey(variant, shader::ShaderStage::Compute)));
            Require(entry.threadGroupSize == std::array{threads, 1u, 1u},
                    "Work dispatch must use the planned group size");
            return std::get<rhi::OwnedComputePipeline>(device.CreateComputePipeline(
                {target.DescribeStage(entry, constantBytes, pushBytes), entry.threadGroupSize}));
        };
        m_Clear = load("ClearFixedWork.orsc", {clear::kProgramId, clear::kLayoutSignature},
                       clear::kDefaultVariantId, 0, sizeof(SceneAbi::ClearIndices));
        const auto generate = [&](uint64_t variant)
        {
            return load("BuildFixedWork.orsc", {build::kProgramId, build::kLayoutSignature},
                        variant, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::FixedWorkIndices));
        };
        m_Build = generate(build::kDefaultVariantId);
        m_Fallbacks = generate(build::kFallbacksVariantId);
        m_TopFirst = generate(build::kTopFirstVariantId);
        namespace reset = shader::ids::SceneTestShaders::ClearCompactWork;
        namespace append = shader::ids::SceneTestShaders::AppendWork;
        const auto clearCompact = [&](uint64_t variant)
        {
            return load("ClearCompactWork.orsc", {reset::kProgramId, reset::kLayoutSignature},
                        variant, 0,
                        variant == reset::kPreserveVariantId ? sizeof(SceneAbi::ClearCompactIndices)
                                                             : sizeof(ClearReservations));
        };
        m_ClearCompact = clearCompact(reset::kDefaultVariantId);
        m_ClearRecorded = clearCompact(reset::kRecordVariantId);
        m_Preserve = clearCompact(reset::kPreserveVariantId);
        m_Record = load("AppendWork.orsc", {append::kProgramId, append::kLayoutSignature},
                        append::kDefaultVariantId, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(RecordAppend));
        namespace checks = shader::ids::SceneTestShaders::ClearWorkChecks;
        namespace consume = shader::ids::SceneTestShaders::ConsumeWork;
        const auto clearChecks = [&](uint64_t variant)
        {
            return load(
                "ClearWorkChecks.orsc", {checks::kProgramId, checks::kLayoutSignature}, variant, 0,
                variant == checks::kTraceVariantId ? sizeof(ClearLoads)
                                                   : sizeof(SceneAbi::ClearWorkChecksIndices));
        };
        const auto consumer = [&](uint64_t variant)
        {
            return load("ConsumeWork.orsc", {consume::kProgramId, consume::kLayoutSignature},
                        variant, sizeof(SceneAbi::SceneViewConstants),
                        variant == consume::kTraceVariantId ? sizeof(TraceConsumption)
                                                            : sizeof(SceneAbi::ConsumeWorkIndices));
        };
        m_Ordinary = {clearChecks(checks::kDefaultVariantId), consumer(consume::kDefaultVariantId)};
        m_Traced = {clearChecks(checks::kTraceVariantId), consumer(consume::kTraceVariantId)};
    }

    detail::FixedGeometryWork WorkPrograms::Fixed(FixedWorkMode mode) const
    {
        const auto& pipeline = mode == FixedWorkMode::Fallbacks  ? m_Fallbacks
                               : mode == FixedWorkMode::TopFirst ? m_TopFirst
                                                                 : m_Build;
        return {m_Clear.GetHandle(), pipeline.GetHandle()};
    }

    void WorkPrograms::ConfigureAppend(detail::CompactGeometryWork& programs,
                                       const CompactOptions& options, uint32_t instances) const
    {
        // Ordinary comparisons keep the production Append pipeline.
        if (options.record || options.guard)
        {
            const auto& clear = options.record ? m_ClearRecorded : m_ClearCompact;
            programs.clear = {
                clear.GetHandle(),
                Bindings(SceneTestAbi::ClearReservations{
                    .instanceCapacity = options.record ? instances : 0u, .guard = options.guard})};
        }
        else if (options.preserve)
        {
            programs.clear = {m_Preserve.GetHandle()};
        }
        if (options.record)
        {
            programs.append = {
                m_Record.GetHandle(),
                Bindings(SceneTestAbi::RecordAppend{.invalidSlot = options.invalidSlot.value_or(
                                                        std::numeric_limits<uint32_t>::max())})};
        }
    }

    std::optional<detail::WorkConsumer> WorkPrograms::Consumer(FixedWorkMode mode,
                                                               const CompactOptions& options) const
    {
        Require(!options.consume || ComparesCompact(mode), "Consumption requires compact work");
        Require(!options.traceLoads || options.consume, "Tracing requires consumption");
        Require(options.fault == ConsumptionFault::None || options.traceLoads,
                "Fault injection requires a traced consumer");
        if (!options.consume)
        {
            return {};
        }
        if (options.traceLoads)
        {
            return detail::WorkConsumer{
                {m_Traced.clear.GetHandle(), Bindings(SceneTestAbi::ClearLoads{})},
                {m_Traced.consume.GetHandle(),
                 Bindings(SceneTestAbi::TraceConsumption{.fault = EncodeFault(options.fault)})}};
        }
        return detail::WorkConsumer{{m_Ordinary.clear.GetHandle()},
                                    {m_Ordinary.consume.GetHandle()}};
    }
}
