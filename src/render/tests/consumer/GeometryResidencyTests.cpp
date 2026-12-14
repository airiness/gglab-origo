#include "SceneTestSupport.h"

#include "GeometryResidency.h"

#include <array>

namespace origo::render::test
{
    namespace
    {
        using namespace detail;
        using Reservation = GeometryResidency::Reservation;
        constexpr uint64_t kGraphics = 7;

        struct Fixtures
        {
            RenderScene scene = Take(RenderScene::Create({1, 8, 1, 1}), "Create scene");
            MaterialId material = Take(scene.CreateMaterial({}), "Create material");
            GeometryId a = MakeGeometry(scene, {material});
            GeometryId b = MakeGeometry(scene, {material});
            GeometryId c = MakeGeometry(scene, {material});
            GeometryId d = MakeGeometry(scene, {material});
            GeometryId e = MakeGeometry(scene, {material});
        };

        Reservation Prepare(GeometryResidency& pool,
                            std::initializer_list<GeometryBlockRequest> reads,
                            std::initializer_list<GeometryId> deletions = {})
        {
            const auto result = pool.Prepare(reads, deletions);
            core::Require(std::holds_alternative<Reservation>(result), "Reservation failed");
            return std::get<Reservation>(result);
        }

        ResidencyError Reject(GeometryResidency& pool, ResidencyFailure reason,
                              std::initializer_list<GeometryBlockRequest> reads,
                              std::initializer_list<GeometryId> deletions = {})
        {
            const auto result = pool.Prepare(reads, deletions);
            const auto* error = std::get_if<ResidencyError>(&result);
            core::Require(error && error->reason == reason &&
                              error->waitFor.has_value() == (reason == ResidencyFailure::Retry),
                          "Unexpected residency failure or fabricated wait point");
            return *error;
        }

        void Submit(GeometryResidency& pool, uint64_t value,
                    std::initializer_list<GeometryBlockRequest> reads,
                    std::initializer_list<GeometryId> deletions = {})
        {
            const auto reservation = Prepare(pool, reads, deletions);
            core::Require(pool.Commit(reservation, {kGraphics, value}), "Commit failed");
        }

        void CheckFragmentation(const Fixtures& f)
        {
            GeometryResidency pool(f.a.GetSceneId(), kGraphics, {256, 4096});
            Submit(pool, 1, {{f.a, 768}});
            Submit(pool, 2, {{f.b, 1024}});
            Submit(pool, 3, {{f.c, 768}});
            core::Require(pool.Find(f.a).value().blockBaseBytes == 256 &&
                              pool.Find(f.b).value().blockBaseBytes == 1024 &&
                              pool.Find(f.c).value().blockBaseBytes == 2048,
                          "Blocks must follow the directory without gaps");
            Submit(pool, 4, {}, {f.b});
            const auto failed = Reject(pool, ResidencyFailure::Fragmented, {{f.d, 1536}});
            core::Require(failed.before.retiringBytes == 1024 && failed.before.freeBytes == 1280 &&
                              failed.failed.geometry == f.d && failed.failed.blockBytes == 1536 &&
                              !pool.Find(f.b),
                          "Waiting cannot make either hole large enough");
            const auto retry = Reject(pool, ResidencyFailure::Retry, {{f.e, 1024}, {f.d, 1024}});
            core::Require(retry.waitFor->queue == kGraphics && retry.waitFor->value == 2 &&
                              retry.before.largestFreeBytes == 1280 && !pool.Find(f.d) &&
                              !pool.Find(f.e) && pool.GetSpace().freeBytes == 1280,
                          "Partial trial allocations must roll back and wait for B's reader");
            core::Require(!pool.Collect({kGraphics + 1, 4}) &&
                              pool.GetSpace().retiringBytes == 1024 && pool.Collect({kGraphics, 2}),
                          "A foreign queue cannot release B");
            const auto fragmented = Reject(pool, ResidencyFailure::Fragmented, {{f.d, 1536}});
            core::Require(fragmented.before.freeBytes == 2304 &&
                              fragmented.before.largestFreeBytes == 1280 &&
                              fragmented.before.retiringBytes == 0,
                          "Unexpected hole accounting");
            const auto pair = Prepare(pool, {{f.e, 1024}, {f.d, 1024}});
            const auto uploads = pool.GetUploads(pair);
            core::Require(uploads.size() == 2 && uploads[0].geometry == f.d &&
                              uploads[0].blockBaseBytes == 1024 && uploads[1].geometry == f.e &&
                              uploads[1].blockBaseBytes == 2816 && pool.Cancel(pair),
                          "The simulated retry must work in slot order");
            Reject(pool, ResidencyFailure::InsufficientCapacity, {{f.d, 1280}, {f.e, 1280}});
            Reject(pool, ResidencyFailure::BlockTooLarge, {{f.d, 3856}});
            Submit(pool, 5, {}, {f.c});
            core::Require(pool.Collect({kGraphics, 3}) && pool.GetSpace().largestFreeBytes == 3072,
                          "Adjacent holes must merge when C completes");
            Submit(pool, 6, {{f.d, 1536}});
            core::Require(pool.Find(f.d).value().blockBaseBytes == 1024, "Merged hole first fit");
        }

        void CheckPlacementOrder(const Fixtures& f)
        {
            GeometryResidency pool(f.a.GetSceneId(), kGraphics, {256, 1792});
            Submit(pool, 1, {{f.a, 768}});
            Submit(pool, 2, {{f.b, 256}});
            Submit(pool, 3, {}, {f.a});
            const GeometryBlockRequest small{f.c, 512};
            const GeometryBlockRequest large{f.d, 768};
            Reject(pool, ResidencyFailure::Retry, {small, large});
            core::Require(pool.Collect({kGraphics, 1}), "Collect the first hole");
            for (bool reverse : {false, true})
            {
                const auto ticket =
                    reverse ? Prepare(pool, {large, small}) : Prepare(pool, {small, large, small});
                const auto uploads = pool.GetUploads(ticket);
                core::Require(uploads.size() == 2 && uploads[0].geometry == f.d &&
                                  uploads[0].blockBaseBytes == 256 && uploads[1].geometry == f.c &&
                                  uploads[1].blockBaseBytes == 1280 && pool.Cancel(ticket),
                              "Place the larger block first regardless of instance order");
            }
            Reject(pool, ResidencyFailure::InvalidRequest, {small, {f.c, 768}});
            Reject(pool, ResidencyFailure::InvalidRequest, {{f.d, 17}});
            Reject(pool, ResidencyFailure::InvalidRequest, {{f.d, 0}});
            Reject(pool, ResidencyFailure::InvalidRequest, {{GeometryId{}, 16}});
            Reject(pool, ResidencyFailure::InvalidRequest, {{f.b, 512}});
            Reject(pool, ResidencyFailure::InvalidRequest, {small}, {f.c});
        }

        void CheckRetirement(const Fixtures& f, bool completeFirst)
        {
            GeometryResidency pool(f.a.GetSceneId(), kGraphics, {64, 832});
            const auto old = Prepare(pool, {{f.a, 768}});
            core::Require(pool.GetUploads(old).size() == 1 &&
                              pool.GetUploads(old).front().blockBaseBytes == 64 &&
                              !pool.Find(f.a) && pool.Cancel(old),
                          "A cancelled reservation must stay private");
            const auto fresh = Prepare(pool, {{f.a, 768}, {f.a, 768}});
            Reject(pool, ResidencyFailure::Busy, {});
            core::Require(!pool.Cancel(old) && !pool.Commit(old, {kGraphics, 1}) &&
                              pool.GetUploads(old).empty() && pool.GetUploads(fresh).size() == 1 &&
                              pool.GetUploads(fresh).front().blockBaseBytes == 64 &&
                              !pool.Commit(fresh, {kGraphics + 1, 1}) &&
                              pool.Commit(fresh, {kGraphics, 1}) && !pool.Cancel(old),
                          "Stale or foreign settlement must not release a new reservation");
            core::Require(pool.Collect({kGraphics, 1}), "Initial reader completion");
            Submit(pool, 2, {});
            core::Require(pool.Find(f.a).has_value(),
                          "Disabling all readers must keep a live block");
            const auto reread = Prepare(pool, {{f.a, 768}});
            core::Require(pool.GetUploads(reread).empty() && pool.Commit(reread, {kGraphics, 3}),
                          "An unchanged block is still read without an upload");
            if (completeFirst)
            {
                core::Require(pool.Collect({kGraphics, 3}), "Complete the last reader");
            }
            Reject(pool, ResidencyFailure::InsufficientCapacity, {{f.b, 768}});
            Reject(pool, ResidencyFailure::PublishRequired, {{f.b, 768}}, {f.a});
            const auto cancelled = Prepare(pool, {}, {f.a});
            core::Require(pool.Find(f.a) && pool.Cancel(cancelled) && pool.Find(f.a),
                          "Accepting or cancelling a deletion must preserve the published block");
            Reject(pool, ResidencyFailure::PublishRequired, {{f.b, 768}}, {f.a});
            Submit(pool, 4, {}, {f.a});
            if (!completeFirst)
            {
                const auto error = Reject(pool, ResidencyFailure::Retry, {{f.b, 768}});
                core::Require(error.waitFor->value == 3 && pool.Collect({kGraphics, 2}) &&
                                  pool.GetSpace().retiringBytes == 768 &&
                                  pool.Collect({kGraphics, 3}),
                              "Use the last read, not the upload or deletion");
            }
            core::Require(pool.GetSpace().freeBytes == 768 && pool.Collect({kGraphics, 3}),
                          "Both deletion and completion are required exactly once");
            Submit(pool, 5, {{f.b, 768}});
            core::Require(!pool.Find(f.a) && pool.Find(f.b).value().blockBaseBytes == 64 &&
                              pool.GetSpace().freeBytes == 0,
                          "The released range must be reusable");
        }

        void CheckPendingCompletion(const Fixtures& f)
        {
            GeometryResidency pool(f.a.GetSceneId(), kGraphics, {256, 1792});
            GeometryResidency other(f.a.GetSceneId(), kGraphics, {256, 1792});
            const auto first = Prepare(pool, {{f.a, 768}});
            const auto foreign = Prepare(other, {{f.a, 768}});
            core::Require(!pool.Cancel(foreign) && other.Cancel(foreign) &&
                              pool.Commit(first, {kGraphics, 1}),
                          "Reservations belong to one pool");
            Submit(pool, 2, {{f.b, 768}}, {f.a});
            const auto reading = Prepare(pool, {{f.b, 768}});
            core::Require(pool.Collect({kGraphics, 1}) && pool.GetSpace().freeBytes == 768 &&
                              pool.Commit(reading, {kGraphics, 3}) &&
                              pool.GetSpace().freeBytes == 768 && !pool.Find(f.a),
                          "Committing an older snapshot must not resurrect a retired block");
            const auto cancelled = Prepare(pool, {{f.b, 768}});
            core::Require(pool.Cancel(cancelled), "Cancel a tentative reader");
            Submit(pool, 4, {}, {f.b});
            const auto wait = Reject(pool, ResidencyFailure::Retry, {{f.d, 1536}});
            core::Require(wait.waitFor->value == 3 && pool.Collect({kGraphics, 3}) &&
                              pool.GetSpace().largestFreeBytes == 1536,
                          "A cancelled read cannot delay retirement");
        }
    }

    void CheckGeometryResidency()
    {
        const Fixtures f;
        CheckFragmentation(f);
        CheckPlacementOrder(f);
        CheckRetirement(f, false);
        CheckRetirement(f, true);
        CheckPendingCompletion(f);
    }
}
