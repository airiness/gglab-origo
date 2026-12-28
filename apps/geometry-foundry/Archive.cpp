#include "Archive.h"

#include <origo/app/GraphCapture.h>
#include <origo/capture/Package.h>

namespace origo::foundry
{
    namespace
    {
        using namespace capture;

        template <typename Tag> ObjectKey Key(render::SceneObjectId<Tag> id)
        {
            return {id.GetSlot(), id.GetGeneration()};
        }

        std::optional<ObjectKey> Key(const std::optional<render::MaterialId>& id)
        {
            return id ? std::optional(Key(*id)) : std::nullopt;
        }

        SectionBinding Binding(const render::SceneSectionBinding& b)
        {
            return {Key(b.target.instance), b.target.sectionIndex,   Key(b.geometry),
                    Key(b.defaultMaterial), Key(b.overrideMaterial), Key(b.effectiveMaterial)};
        }

        SectionInputs Project(const render::SceneBindingInputs& input)
        {
            SectionInputs result{Binding(input.binding),
                                 input.mapSlot,
                                 input.firstTriangle,
                                 input.triangleCount,
                                 input.indices,
                                 Bits(input.position),
                                 Bits(input.objectToWorld),
                                 Bits(input.linearRgba),
                                 input.rasterEnabled,
                                 {}};
            if (const auto& u = input.upload)
            {
                result.upload = MapUpload{
                    u->revision, u->slot, {u->materialSlot, u->materialGeneration}, u->sizeBytes};
            }
            return result;
        }

        SnapshotReader Freeze(EvidenceIndex& index, GraphId primary, WorkRange range)
        {
            const auto held = index.Hold(primary, range);
            Require(bool(held), "Cannot retain submission");
            auto reader = index.Freeze(held.key);
            Require(index.Release(held.key) && reader, "Cannot freeze submission");
            return reader;
        }

        constexpr size_t kMaxViews = 8;
        constexpr uint32_t kSlice = 1024; // execution-snapshot item limit per package.
        constexpr size_t kItems = kBurst * kSections;
        constexpr size_t kMegabyte = 1024 * 1024;
    }

    Archive::Archive(uint64_t run)
        : m_Index(run,
                  {kMaxViews, 4 * kMaxViews, 64 * 1024, kMaxViews, kItems,
                   kMaxViews * kItems * sizeof(WorkItem), kMaxViews * sizeof(SceneEvidence)},
                  {1, 2, 2, kSlice, kMegabyte})
    {
    }

    void Archive::Add(const rhi::Queue& queue, const render::SceneViewReceipt& frame,
                      const rg::ExecutionObservation& observation,
                      const std::optional<render::SceneOverrideEdit>& edit)
    {
        const auto& pub = frame.publication;
        const auto primary = app::CaptureGraph(queue, pub.point, observation, nullptr).value();
        Submission row{primary, frame.color.GetContentRevision(),
                       Publication{pub.sceneId, pub.sequence, pub.revision}};
        if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::Submitted)
        {
            row.work = Delivery::Pending;
        }
        else if (frame.geometryWorkStatus == render::GeometryWorkObservationStatus::BudgetFull)
        {
            row.work = Delivery::BudgetFull;
        }
        SceneEvidence scene{primary.id, *row.publication, pub.uploadCounts, pub.uploadBytes};
        if (auto* sample =
                std::get_if<std::shared_ptr<const render::SceneBindingInputs>>(&pub.bindingInputs))
        {
            const auto& input = **sample;
            Require(input.sequence == pub.sequence && input.revision == pub.revision &&
                        input.binding.target.instance.GetSceneId() == pub.sceneId,
                    "Wrong binding origin");
            scene.inputs = Delivery::Available;
            scene.section = Project(input);
            if (edit)
            {
                scene.edit = OverrideEdit{edit->revision, Key(edit->previousOverride),
                                          Binding(edit->binding)};
            }
        }
        else if (std::holds_alternative<render::SceneErrorKind>(pub.bindingInputs))
        {
            scene.inputs = Delivery::Failed;
        }
        Require(m_Index.Append(row, &scene) && m_Views.emplace(pub.sequence, row).second,
                "Cannot index view");
        if (!m_Early && row.work == Delivery::Pending)
        {
            m_Early = Freeze(m_Index, primary.id, {});
        }
    }

    void Archive::Deliver(const render::GeometryWorkResult& work)
    {
        const auto& pub = work.publication;
        auto& row = m_Views.at(pub.sequence);
        const auto* data = std::get_if<render::GeometryWorkDetails>(&work.value);
        const Publication origin{pub.sceneId, pub.sequence, pub.revision};
        if (!data)
        {
            Require(row.DeliverWork(origin, pub.point.GetValue(), {}) && m_Index.Update(row),
                    "Wrong failure origin");
            return;
        }
        const auto& s = data->statistics;
        Require(s.observedSequence == pub.sequence &&
                    row.DeliverWork(origin, pub.point.GetValue(),
                                    WorkCounts{s.requestedCount, s.effectiveCount}),
                "Wrong Work origin");
        SceneResults results;
        results.counts =
            Words{s.testedInstances, s.passedInstances, s.requestedCount, s.invalidInputs};
        std::vector<WorkItem> list;
        const auto* scene = m_Index.Scene(row.primary.id);
        for (uint32_t i = 0; i < s.effectiveCount; ++i)
        {
            const auto& item = data->list.at(i);
            list.push_back({item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                            item.geometryGeneration});
            const auto& check = data->checks.at(i);
            if (scene && scene->section &&
                check.instanceSlot == scene->section->binding.instance.slot &&
                check.sectionIndex == scene->section->binding.section)
            {
                Require(!results.check && check.status == render::GeometryWorkStatus::Success,
                        "Invalid consumption");
                results.check = SectionCheck{i,
                                             {check.instanceSlot, check.instanceGeneration},
                                             {check.geometrySlot, check.geometryGeneration},
                                             {check.materialSlot, check.materialGeneration},
                                             check.sectionIndex,
                                             check.mapSlot,
                                             check.firstTriangle,
                                             check.triangleCount,
                                             {check.index0, check.index1, check.index2},
                                             Bits(check.localPosition),
                                             Bits(check.worldPosition)};
            }
        }
        Require(m_Index.Update(row, list, &results), "Cannot deliver Work");
    }

    void Archive::Bind(const rhi::Queue& queue, rhi::SyncPoint point,
                       const rg::ExecutionObservation& output, uint64_t sequence, uint64_t producer,
                       uint64_t color)
    {
        auto& row = m_Views.at(sequence);
        const auto graph = app::CaptureGraph(queue, point, output, nullptr).value();
        Require(row.BindOutput(graph, producer, color, false) && m_Index.Update(row),
                "Wrong output producer");
    }

    void Archive::Save(const fs::path& directory)
    {
        if (m_Early)
        {
            StagedPackage::StageSnapshot(*m_Early, directory / "early").Publish();
        }
        for (const auto& [sequence, row] : m_Views)
        {
            const uint32_t count = row.counts ? row.counts->effective : 0;
            uint32_t first = 0;
            do
            {
                const auto reader =
                    Freeze(m_Index, row.primary.id, {first, std::min(kSlice, count - first)});
                const auto suffix = first ? "-" + std::to_string(first) : "";
                StagedPackage::StageSnapshot(
                    *reader, directory / ("view-" + std::to_string(sequence) + suffix))
                    .Publish();
                first += kSlice;
            } while (first < count);
        }
    }
}
