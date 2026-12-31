#include "SceneEvidence.h"

#include <origo/math/Math.h>

#include <algorithm>
#include <bit>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using capture::Delivery;

        template <typename Id> capture::ObjectKey Key(Id id)
        {
            return {id.GetSlot(), id.GetGeneration()};
        }

        std::optional<capture::ObjectKey> Material(std::optional<render::MaterialId> id)
        {
            return id ? std::optional{Key(*id)} : std::nullopt;
        }

        capture::SectionBinding Binding(const render::SceneSectionBinding& b)
        {
            return {Key(b.target.instance), b.target.sectionIndex,        Key(b.geometry),
                    Key(b.defaultMaterial), Material(b.overrideMaterial), Key(b.effectiveMaterial)};
        }

        capture::Words Bits(glm::vec4 value)
        {
            return std::bit_cast<capture::Words>(std::array{value.x, value.y, value.z, value.w});
        }

        capture::SectionInputs Inputs(const render::SceneBindingInputs& input)
        {
            const auto p = input.position;
            capture::SectionInputs result{
                Binding(input.binding),
                input.mapSlot,
                input.firstTriangle,
                input.triangleCount,
                input.indices,
                std::bit_cast<capture::Triangle>(std::array{p.x, p.y, p.z}),
                std::bit_cast<std::array<uint32_t, 16>>(
                    math::ToColumnMajorArray(input.objectToWorld)),
                Bits(input.linearRgba),
                input.rasterEnabled,
                {}};
            if (const auto& u = input.upload)
            {
                result.upload = capture::MapUpload{
                    u->revision, u->slot, {u->materialSlot, u->materialGeneration}, u->sizeBytes};
            }
            return result;
        }

        // Look up a registered push field in the actual recorded command. Resolve
        // indices while the graph is borrowed, without keeping its access tokens.
        struct Arguments
        {
            const render::SceneGraphDiagnostics& diagnostics;
            const rg::RecordedCommand& command;
            const rg::RecordedShaderInputs& inputs;

            template <typename T> const T* Field(std::string_view name) const
            {
                const auto it =
                    std::ranges::find(inputs.fields, name, &rg::RecordedPushField::name);
                return it == inputs.fields.end() ? nullptr : std::get_if<T>(&it->value);
            }

            std::optional<capture::BufferAccess> View(std::string_view name,
                                                      std::string_view expected) const
            {
                const auto* view = Field<rg::RecordedView>(name);
                const auto& graph = diagnostics.graph;
                if (!view || command.pass >= graph.passes.size() ||
                    std::ranges::find(command.accesses, view->access) == command.accesses.end())
                {
                    return {};
                }
                const auto& pass = graph.passes[command.pass];
                if (view->access >= pass.accesses.size())
                {
                    return {};
                }
                const auto& a = pass.accesses[view->access];
                if (a.input.resource >= graph.resources.size() ||
                    graph.resources[a.input.resource].name != expected)
                {
                    return {};
                }
                capture::BufferAccess value{view->access,
                                            a.input.resource,
                                            a.input.version,
                                            {},
                                            {},
                                            view->bytes.offsetBytes,
                                            view->bytes.sizeBytes,
                                            view->strideBytes,
                                            static_cast<uint32_t>(view->kind)};
                if (a.output)
                {
                    value.output = a.output->version;
                }
                if (a.sources.size() == 1 && a.sources.front().version == a.input.version)
                {
                    value.producer = a.sources.front().producer;
                }
                return value;
            }

            capture::CommandKey Key() const
            {
                return {inputs.commandIndex, command.pass, inputs.programId, inputs.variantId};
            }
        };

        bool RecordCommands(const render::SceneGraphDiagnostics& data,
                            capture::SceneEvidence& scene)
        {
            // The frozen section proof only represents direct draws and compute dispatches.
            // Sparse shader inputs cannot tell us whether an indirect command was omitted.
            if (!std::ranges::all_of(
                    data.run.commands,
                    [](const auto& command)
                    {
                        return std::holds_alternative<rhi::DrawArguments>(command.arguments) ||
                               std::holds_alternative<std::array<uint32_t, 3>>(command.arguments);
                    }))
            {
                return false;
            }
            std::optional<capture::WorkDispatch> append, finalize;
            std::optional<capture::BufferAccess> bucket;
            bool cull = false;
            for (const auto& input : data.run.shaderInputs)
            {
                if (input.commandIndex >= data.run.commands.size())
                {
                    return false;
                }
                const auto& cmd = data.run.commands[input.commandIndex];
                const Arguments args{data, cmd, input};
                if (cmd.name == "Draw geometry section" && scene.section)
                {
                    const auto* slot = args.Field<uint32_t>("instanceSlot");
                    const auto* section = args.Field<uint32_t>("sectionIndex");
                    const auto& b = scene.section->binding;
                    if (!slot || !section)
                    {
                        return false;
                    }
                    if (*slot != b.instance.slot || *section != b.section)
                    {
                        continue;
                    }
                    const auto* first = args.Field<uint32_t>("firstIndex");
                    const auto* draw = std::get_if<rhi::DrawArguments>(&cmd.arguments);
                    const auto geometry = args.View("geometryData", "Scene geometry");
                    if (!first || !geometry || !draw || scene.draw)
                    {
                        return false;
                    }
                    scene.draw.emplace(args.Key(), *slot, *section, *first, draw->firstVertex,
                                       draw->vertexCount, draw->firstInstance, draw->instanceCount,
                                       *geometry);
                }
                else if (cmd.name == "Append work" || cmd.name == "Finalize work")
                {
                    const auto* groups = std::get_if<std::array<uint32_t, 3>>(&cmd.arguments);
                    const auto* capacity = args.Field<uint32_t>("capacity");
                    const auto counts = args.View("counts", "Work counts");
                    if (!groups || !capacity || !counts)
                    {
                        return false;
                    }
                    const capture::WorkDispatch dispatch{args.Key(), *groups, *capacity, *counts};
                    if (cmd.name == "Append work")
                    {
                        const auto* enabled = args.Field<uint32_t>("frustumCulling");
                        if (!enabled || *enabled > 1 || append)
                        {
                            return false;
                        }
                        append = dispatch;
                        cull = *enabled != 0;
                    }
                    else
                    {
                        bucket = args.View("bucket", "Work bucket");
                        if (!bucket || finalize)
                        {
                            return false;
                        }
                        finalize = dispatch;
                    }
                }
            }
            if (append && finalize)
            {
                scene.work.emplace(*append, *finalize, cull, *bucket);
            }
            return bool(append) == bool(finalize) &&
                   (!scene.section || !scene.section->rasterEnabled || scene.draw);
        }
    }

    capture::SceneEvidence ProjectScene(capture::GraphId primary,
                                        const render::ScenePublishReceipt& receipt,
                                        const render::SceneOverrideEdit* edit) noexcept
    {
        capture::SceneEvidence scene{primary,
                                     {receipt.sceneId, receipt.sequence, receipt.revision},
                                     receipt.uploadCounts,
                                     receipt.uploadBytes};
        if (!std::holds_alternative<std::monostate>(receipt.bindingInputs))
        {
            scene.inputs = Delivery::Failed;
            if (const auto* ptr = std::get_if<std::shared_ptr<const render::SceneBindingInputs>>(
                    &receipt.bindingInputs);
                ptr && *ptr && (*ptr)->sequence == receipt.sequence &&
                (*ptr)->revision == receipt.revision &&
                (*ptr)->binding.target.instance.GetSceneId() == receipt.sceneId)
            {
                scene.section = Inputs(**ptr);
                scene.inputs = Delivery::Available;
                if (edit && edit->revision <= receipt.revision && edit->binding == (*ptr)->binding)
                {
                    scene.edit.emplace(edit->revision, Material(edit->previousOverride),
                                       Binding(edit->binding));
                }
            }
        }
        if (!std::holds_alternative<std::monostate>(receipt.graphDiagnostics))
        {
            scene.commands = Delivery::Failed;
            if (const auto* ptr = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
                    &receipt.graphDiagnostics);
                ptr && *ptr && (*ptr)->run.point &&
                (*ptr)->run.point->GetValue() == primary.point &&
                (*ptr)->run.inputStatus == rg::ShaderInputStatus::Available &&
                RecordCommands(**ptr, scene))
            {
                scene.commands = Delivery::Available;
            }
            else
            {
                scene.work.reset();
                scene.draw.reset();
            }
        }
        return scene;
    }

    capture::SceneResults ProjectResults(const capture::SceneEvidence& scene,
                                         const render::GeometryWorkStatistics* stats,
                                         const render::GeometryWorkDetails* details) noexcept
    {
        capture::SceneResults result{};
        if (!stats)
        {
            return result;
        }
        result.counts = capture::Words{stats->testedInstances, stats->passedInstances,
                                       stats->requestedCount, stats->invalidInputs};
        if (!scene.section || !details || stats->effectiveCount > details->checks.size() ||
            stats->effectiveCount > details->list.size())
        {
            return result;
        }
        const auto& b = scene.section->binding;
        for (uint32_t i = 0; i < stats->effectiveCount; ++i)
        {
            const auto& item = details->list[i];
            if (item.instanceSlot != b.instance.slot || item.sectionIndex != b.section)
            {
                continue;
            }
            const auto& c = details->checks[i];
            if (c.status == render::GeometryWorkStatus::Success)
            {
                result.check = capture::SectionCheck{i,
                                                     {c.instanceSlot, c.instanceGeneration},
                                                     {c.geometrySlot, c.geometryGeneration},
                                                     {c.materialSlot, c.materialGeneration},
                                                     c.sectionIndex,
                                                     c.mapSlot,
                                                     c.firstTriangle,
                                                     c.triangleCount,
                                                     {c.index0, c.index1, c.index2},
                                                     Bits(c.localPosition),
                                                     Bits(c.worldPosition)};
            }
            break;
        }
        return result;
    }
}
