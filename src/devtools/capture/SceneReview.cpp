#include "Archive.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace origo::capture::detail
{
    namespace
    {
        // Descriptor roles in the scene-commands/1 dictionary.
        constexpr uint32_t kRawSrv = 1, kStructuredSrv = 2, kStructuredUav = 3;

        void ValidateCommands(const WorkCommands& work, const Submission& row)
        {
            const auto& a = work.append;
            const auto& f = work.finalize;
            const auto& b = work.bucket;
            Check(a.key.index < f.key.index && a.key.pass < f.key.pass &&
                      a.capacity == f.capacity &&
                      std::ranges::all_of(
                          a.groups, [](auto n) { return n > 0; }) &&
                      f.groups == Triangle{1, 1, 1},
                  "Invalid Work dispatch");
            for (const auto* view : {&a.counts, &f.counts, &b})
            {
                Check(!view->offsetBytes && view->sizeBytes == sizeof(Words) &&
                          view->strideBytes == sizeof(Words),
                      "Invalid Work view");
            }
            Check(a.counts.producer && *a.counts.producer < a.key.pass && a.counts.input &&
                      a.counts.output && *a.counts.output > a.counts.input &&
                      *a.counts.output == a.counts.input + 1 &&
                      a.counts.resource == f.counts.resource &&
                      f.counts.input == *a.counts.output && !f.counts.output &&
                      f.counts.producer == a.key.pass && b.access != f.counts.access &&
                      b.resource != f.counts.resource && b.output && *b.output > b.input &&
                      b.kind == kStructuredUav && a.counts.kind == kStructuredUav &&
                      f.counts.kind == kStructuredSrv,
                  "Invalid Work access chain");
            if (row.counts)
            {
                Check(row.counts->effective == std::min(row.counts->requested, f.capacity),
                      "Wrong Work capacity");
            }
        }

        void ValidateResources(const SceneEvidence& scene, const Submission& row)
        {
            using enum ResourceTarget;
            const auto& r = scene.results;
            const auto target = scene.target;
            const auto state = scene.resource;
            const bool ready = state == Delivery::Available;
            Check((target == None) == (state == Delivery::NotSelected) &&
                      (state != Delivery::Pending || row.work == Delivery::Pending) &&
                      (!ready || row.work == Delivery::Available || row.work == Delivery::Failed) &&
                      bool(r.before) == (ready && target != BucketAfterFinalize) &&
                      bool(r.after) == (ready && target != CountsBeforeFinalize),
                  "Invalid resource delivery");
            if (!ready)
            {
                return;
            }
            if (target == CountsAroundAppend)
            {
                Check(r.before->pass == r.after->pass && r.before->resource == r.after->resource &&
                          r.before->version < r.after->version &&
                          r.after->version == r.before->version + 1 && r.before->words == Words{},
                      "Invalid in-place counts");
            }
            if (scene.work)
            {
                const auto& w = *scene.work;
                const auto& command = target == CountsAroundAppend ? w.append : w.finalize;
                if (r.before)
                {
                    Check(r.before->pass == command.key.pass &&
                              r.before->resource == command.counts.resource &&
                              r.before->version == command.counts.input,
                          "Wrong pre-dispatch header");
                }
                if (r.after)
                {
                    const auto& binding = target == CountsAroundAppend ? w.append.counts : w.bucket;
                    Check(r.after->pass == command.key.pass &&
                              r.after->resource == binding.resource &&
                              binding.output == r.after->version,
                          "Wrong post-dispatch header");
                }
            }
            if (row.counts)
            {
                const auto [requested, effective] = *row.counts;
                if (target == BucketAfterFinalize)
                {
                    Check(r.after->words == Words{requested, effective, requested - effective,
                                                  uint32_t(requested != effective)},
                          "Bucket differs from Work");
                }
                else
                {
                    const auto& sample = target == CountsAroundAppend ? *r.after : *r.before;
                    Check(r.counts && sample.words == *r.counts, "Counts differ from Work");
                }
            }
        }

        void ValidateBinding(const SectionBinding& binding)
        {
            Check(binding.geometry.generation && binding.instance.generation &&
                      binding.defaultMaterial.generation && binding.effectiveMaterial.generation &&
                      binding.overrideMaterial.value_or(binding.defaultMaterial) ==
                          binding.effectiveMaterial,
                  "Invalid section binding");
        }

        void ValidateCheck(const SectionInputs& s, const SectionCheck& c)
        {
            const auto& b = s.binding;
            Check(c.instance == b.instance && c.geometry == b.geometry &&
                      c.material == b.effectiveMaterial && c.section == b.section &&
                      c.mapSlot == s.mapSlot && c.firstTriangle == s.firstTriangle &&
                      c.triangleCount == s.triangleCount && c.indices == s.indices &&
                      std::ranges::equal(s.position, std::span{c.localPosition}.first<3>()) &&
                      c.localPosition[3] == std::bit_cast<uint32_t>(1.0f),
                  "Consumed section differs from inputs");
            for (size_t i = 0; i < 4; ++i)
            {
                double expected = 0, scale = 1;
                for (size_t j = 0; j < 4; ++j)
                {
                    const double term = double(std::bit_cast<float>(s.objectToWorld[4 * j + i])) *
                                        std::bit_cast<float>(c.localPosition[j]);
                    expected += term;
                    scale += std::abs(term);
                }
                constexpr double kTolerance = 8 * std::numeric_limits<float>::epsilon();
                Check(std::isfinite(expected) &&
                          std::abs(expected - std::bit_cast<float>(c.worldPosition[i])) <=
                              scale * kTolerance,
                      "Wrong consumed position");
            }
        }
    }

    void ValidateScene(const SceneEvidence& scene, const ExecutionSnapshot& snapshot)
    {
        const auto& row = snapshot.row.submission;
        Check(scene.primary == row.primary.id && scene.publication == row.publication,
              "Wrong scene origin");
        Check((scene.commands == Delivery::Available || scene.commands == Delivery::Failed ||
               scene.commands == Delivery::NotSelected) &&
                  (scene.commands == Delivery::Available || (!scene.work && !scene.draw)),
              "Wrong command delivery");
        if (scene.commands == Delivery::Available)
        {
            // A refused or failed readback leaves the dispatches in the submitted graph.
            Check(scene.work || row.work == Delivery::NotSelected,
                  "Missing submitted Work commands");
            Check(scene.draw || !scene.section || !scene.section->rasterEnabled,
                  "Missing submitted section draw");
        }
        // Byte strides of instance, geometry, material and material map updates in scene-section/1.
        constexpr std::array<uint64_t, 4> kUpdateStrides{112, 64, 48, 32};
        auto remaining = scene.uploadBytes;
        for (size_t i = 0; i < kUpdateStrides.size(); ++i)
        {
            Check(scene.uploadCounts[i] <= remaining / kUpdateStrides[i],
                  "Invalid scene upload size");
            remaining -= scene.uploadCounts[i] * kUpdateStrides[i];
        }
        Check(!remaining, "Unexpected scene upload bytes");
        if (scene.work)
        {
            ValidateCommands(*scene.work, row);
            if (scene.draw)
            {
                const auto index = scene.draw->key.index;
                Check(index != scene.work->append.key.index &&
                          index != scene.work->finalize.key.index,
                      "Section draw reuses a Work command index");
            }
        }
        const auto& r = scene.results;
        if (r.counts)
        {
            const auto& [tested, passed, requested, invalid] = *r.counts;
            Check(row.counts && requested == row.counts->requested && passed <= tested &&
                      requested >= passed && (passed || !requested),
                  "Wrong scene counts");
        }
        ValidateResources(scene, row);
        Check((scene.inputs == Delivery::Available) == bool(scene.section) &&
                  scene.inputs != Delivery::Pending && scene.inputs != Delivery::BudgetFull,
              "Wrong input delivery");
        if (scene.edit)
        {
            const auto& edit = *scene.edit;
            ValidateBinding(edit.binding);
            Check(edit.revision && edit.revision <= scene.publication.revision &&
                      (!edit.previous || edit.previous->generation) &&
                      edit.previous != edit.binding.overrideMaterial,
                  "Invalid accepted edit");
        }
        const auto finite = [](uint32_t bits) { return std::isfinite(std::bit_cast<float>(bits)); };
        if (r.check)
        {
            const auto& c = *r.check;
            Check(c.instance.generation && c.geometry.generation && c.material.generation &&
                      std::ranges::all_of(c.localPosition, finite) &&
                      std::ranges::all_of(c.worldPosition, finite),
                  "Invalid consumed section");
            Check(row.counts && c.listIndex < row.counts->effective, "Check outside Work prefix");
            const auto first = snapshot.selection.first;
            if (c.listIndex >= first && c.listIndex - first < snapshot.items.size())
            {
                Check(snapshot.items[c.listIndex - first] == WorkItem{c.instance.slot, c.section,
                                                                      c.instance.generation,
                                                                      c.geometry.generation},
                      "Check differs from Work key");
            }
        }
        if (scene.draw)
        {
            const auto& view = scene.draw->geometryData;
            Check(view.kind == kRawSrv && !view.output && !view.offsetBytes && view.sizeBytes &&
                      !view.strideBytes,
                  "Invalid geometry view");
        }
        if (!scene.section)
        {
            return;
        }
        const auto& s = *scene.section;
        const auto& b = s.binding;
        Check(std::ranges::all_of(s.position, finite) &&
                  std::ranges::all_of(s.objectToWorld, finite) &&
                  std::ranges::all_of(s.linearRgba, finite),
              "Non-finite scene input");
        ValidateBinding(b);
        Check(s.triangleCount && s.mapSlot >= b.section, "Invalid section range");
        if (scene.edit)
        {
            Check(scene.edit->binding == b, "Edit differs from published section");
        }
        if (s.upload)
        {
            const auto& u = *s.upload;
            constexpr uint64_t kUpdateBytes = kUpdateStrides.back();
            Check(scene.uploadCounts[3] && scene.uploadBytes >= kUpdateBytes && u.revision &&
                      u.revision <= scene.publication.revision && u.slot == s.mapSlot &&
                      u.material == b.effectiveMaterial && u.sizeBytes == kUpdateBytes,
                  "Invalid mapping upload");
        }
        if (scene.draw)
        {
            const auto& d = *scene.draw;
            Check(s.rasterEnabled && d.instanceSlot == b.instance.slot &&
                      d.sectionIndex == b.section && d.firstIndex == 3ull * s.firstTriangle &&
                      d.vertexCount == 3ull * s.triangleCount && !d.firstVertex &&
                      !d.firstInstance && d.instanceCount == 1,
                  "Draw differs from published section");
        }
        if (r.check)
        {
            ValidateCheck(s, *r.check);
        }
    }
}
