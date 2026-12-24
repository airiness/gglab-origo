#include "Archive.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace origo::capture::detail
{
    namespace
    {
        constexpr char kSchema[] = "origo.execution/1";
        constexpr char kSceneSchema[] = "origo.execution/2";
        constexpr size_t kMaxItems = 1024;
        // Explicit wire names keep the frozen dictionary independent of C++ enum values.
        constexpr std::array kDelivery{"not-selected", "budget-full", "pending", "available",
                                       "failed"};
        constexpr std::array kPresent{"none",       "offscreen",   "pending", "presented",
                                      "suboptimal", "out-of-date", "failed"};
        constexpr std::array kSkip{"none", "not-ready", "timeout", "out-of-date"};
        constexpr std::array kPayload{"absent", "available", "expired", "too-large"};

        template <typename State, size_t N>
        const char* Name(State state, const std::array<const char*, N>& dictionary)
        {
            return dictionary.at(static_cast<size_t>(state));
        }

        template <typename State, size_t N>
        State DecodeName(const Json& field, const std::array<const char*, N>& dictionary)
        {
            const auto found = std::ranges::find(dictionary, field.get<std::string>());
            Check(found != dictionary.end(), "Invalid execution state");
            return static_cast<State>(found - dictionary.begin());
        }

        uint64_t Decimal(const Json& field)
        {
            const auto& text = field.get_ref<const std::string&>();
            uint64_t value{};
            const auto end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, value);
            Check(result.ec == std::errc{} && result.ptr == end && text == std::to_string(value),
                  "Invalid execution decimal");
            return value;
        }

        uint32_t Word(const Json& field)
        {
            Check(field.is_number_unsigned() && field.get<uint64_t>() <= UINT32_MAX,
                  "Invalid execution word");
            return field.get<uint32_t>();
        }

        Json Identity(GraphId id)
        {
            return {{"run", std::to_string(id.run)},
                    {"operation", std::to_string(id.operation)},
                    {"graph", std::to_string(id.graph)},
                    {"submission", std::to_string(id.submission)},
                    {"point", std::to_string(id.point)}};
        }

        Json Graph(const SubmittedGraph& graph)
        {
            const auto& source = graph.source;
            return {{"id", Identity(graph.id)},
                    {"timing", Name(graph.timing, kDelivery)},
                    {"ns", graph.nanoseconds ? Json(*graph.nanoseconds) : Json(nullptr)},
                    {"domain", std::to_string(source.domain)},
                    {"page", std::to_string(source.page)},
                    {"generation", std::to_string(source.generation)},
                    {"markers", source.markers}};
        }

        SubmittedGraph ReadGraph(const Json& value)
        {
            const auto& key = value.at("id");
            const GraphId id{Decimal(key.at("run")), Decimal(key.at("operation")),
                             Decimal(key.at("graph")), Decimal(key.at("submission")),
                             Decimal(key.at("point"))};
            Check(id.run && id.operation && id.graph && id.submission && id.point,
                  "Empty graph identity");
            const TimingSource source{Decimal(value.at("domain")), Decimal(value.at("page")),
                                      Decimal(value.at("generation")), Word(value.at("markers"))};
            const auto timing = DecodeName<Delivery>(value.at("timing"), kDelivery);
            SubmittedGraph graph{id, source, timing};
            if (timing == Delivery::Available)
            {
                const auto ns = value.at("ns").get<double>();
                Check(std::isfinite(ns) && ns >= 0, "Invalid graph duration");
                graph.nanoseconds = ns;
            }
            Check((timing != Delivery::Available && timing != Delivery::Pending) ||
                      (source.markers && source.domain && source.generation),
                  "Missing timing origin");
            return graph;
        }

        Json Encode(const ExecutionSnapshot& snapshot)
        {
            const auto& entry = snapshot.row;
            const auto& row = entry.submission;
            const auto origin = Identity(row.primary.id);
            const auto color = std::to_string(row.colorRevision);
            Json publication = nullptr, output = nullptr, counts = nullptr, profile = nullptr,
                 items = nullptr;
            if (row.publication)
            {
                const auto& p = *row.publication;
                publication = {{"scene", std::to_string(p.scene)},
                               {"sequence", std::to_string(p.sequence)},
                               {"revision", std::to_string(p.revision)}};
            }
            if (row.output)
            {
                output = Graph(*row.output);
                output["producer"] = origin;
                output["color"] = color;
            }
            if (row.counts)
            {
                counts = {{"requested", row.counts->requested},
                          {"effective", row.counts->effective},
                          {"publication", publication},
                          {"primary", origin}};
            }
            if (entry.profile)
            {
                const auto& p = *entry.profile;
                profile = {{"primary", origin},
                           {"generation", std::to_string(p.generation)},
                           {"position", std::to_string(p.position)},
                           {"cutoff", std::to_string(snapshot.profileCutoff)},
                           {"step", std::to_string(p.step)},
                           {"draws", std::to_string(p.draws)},
                           {"triangles", std::to_string(p.triangles)},
                           {"valid", p.valid},
                           {"recovered", p.recovered}};
            }
            Check(snapshot.items.size() <= kMaxItems, "Snapshot range exceeds archive limit");
            if (entry.payload == PayloadState::Available)
            {
                items = Json::array();
                for (const auto& item : snapshot.items)
                {
                    items.push_back(
                        Json::array({item.instanceSlot, item.sectionIndex, item.instanceGeneration,
                                     item.geometryGeneration}));
                }
            }
            else
            {
                Check(snapshot.items.empty(), "Items without a payload");
            }
            Json result = {
                {"schema", snapshot.scene ? kSceneSchema : kSchema},
                {"cutoff", std::to_string(snapshot.cutoff)},
                {"dictionary",
                 {{"time", "ns"},
                  {"profile", "summary-only"},
                  {"workItem",
                   {"instanceSlot", "sectionIndex", "instanceGeneration", "geometryGeneration"}}}},
                {"primary", Graph(row.primary)},
                {"color", color},
                {"publication", publication},
                {"output", output},
                {"presentation", Name(row.presentation, kPresent)},
                {"skip", Name(row.skipped, kSkip)},
                {"profile", profile},
                {"work",
                 {{"state", Name(row.work, kDelivery)},
                  {"counts", counts},
                  {"first", snapshot.selection.first},
                  {"limit", snapshot.selection.count},
                  {"payload", Name(entry.payload, kPayload)},
                  {"items", items}}}};
            if (snapshot.scene)
            {
                ValidateScene(*snapshot.scene, snapshot);
                result["dictionary"]["scene"] = {{"commands", "scene-commands/1"},
                                                 {"resource", "work-header/1"},
                                                 {"inputs", "scene-section/1"},
                                                 {"fp32", "bits-column-major"}};
                result["scene"] = EncodeScene(*snapshot.scene);
            }
            return result;
        }
    }

    Artifact EncodeSnapshot(const ExecutionSnapshot& snapshot)
    {
        Check(snapshot.row.profile || !snapshot.profileCutoff, "Cutoff without a profile");
        return {"execution", "execution.json", snapshot.scene ? kSceneSchema : kSchema,
                Encode(snapshot).dump() + "\n"};
    }

    Artifact LoadSnapshot(const std::filesystem::path& source, bool scene)
    {
        return {"execution", "execution.json", scene ? kSceneSchema : kSchema,
                ReadFileBytes(source, FileRole::Metadata)};
    }

    Json DescribeSnapshot(Package& package)
    {
        const auto doc = Parse(package.artifacts.at(0).bytes);
        const auto cutoff = Decimal(doc.at("cutoff"));
        Check(cutoff != 0, "Missing snapshot cutoff");
        ArchivedExecution record{};
        auto& row = record.row.submission;
        row.primary = ReadGraph(doc.at("primary"));
        const auto id = row.primary.id;
        row.colorRevision = Decimal(doc.at("color"));
        const auto& pub = doc.at("publication");
        if (!pub.is_null())
        {
            row.publication = Publication{Decimal(pub.at("scene")), Decimal(pub.at("sequence")),
                                          Decimal(pub.at("revision"))};
            Check(row.publication->scene && row.publication->sequence, "Invalid publication");
        }
        row.skipped = DecodeName<AcquireSkip>(doc.at("skip"), kSkip);
        row.presentation = DecodeName<Presentation>(doc.at("presentation"), kPresent);
        const auto& output = doc.at("output");
        Check(output.is_null() == (row.presentation == Presentation::None), "Invalid presentation");
        if (!output.is_null())
        {
            row.output = ReadGraph(output);
            const auto other = row.output->id;
            Check(row.skipped == AcquireSkip::None && other.run == id.run &&
                      other.operation == id.operation && other.point > id.point &&
                      other.graph != id.graph && other.submission != id.submission,
                  "Invalid output relationship");
        }
        const auto& profile = doc.at("profile");
        if (!profile.is_null())
        {
            record.profileCutoff = Decimal(profile.at("cutoff"));
            record.row.profile =
                ProfileSummary{Decimal(profile.at("generation")),  Decimal(profile.at("position")),
                               Decimal(profile.at("step")),        Decimal(profile.at("draws")),
                               Decimal(profile.at("triangles")),   profile.at("valid").get<bool>(),
                               profile.at("recovered").get<bool>()};
            const auto& p = *record.row.profile;
            Check(p.generation && p.position && p.position <= record.profileCutoff,
                  "Invalid profile revision");
        }
        const auto& work = doc.at("work");
        row.work = DecodeName<Delivery>(work.at("state"), kDelivery);
        Check(row.work == Delivery::NotSelected || row.publication, "Work without scene");
        if (row.work == Delivery::Available)
        {
            const auto& counts = work.at("counts");
            row.counts = WorkCounts{Word(counts.at("requested")), Word(counts.at("effective"))};
            Check(row.counts->effective <= row.counts->requested, "Invalid Work counts");
        }
        record.selection = {Word(work.at("first")), Word(work.at("limit"))};
        const auto [first, limit] = record.selection;
        Check((limit || !first) && limit <= UINT32_MAX - first, "Invalid Work range");
        record.row.payload = DecodeName<PayloadState>(work.at("payload"), kPayload);
        if (record.row.payload != PayloadState::Absent)
        {
            Check(limit && row.counts, "Unexpected Work payload");
        }
        if (record.row.payload == PayloadState::Available)
        {
            const auto& items = work.at("items");
            const auto remaining = row.counts->effective - std::min(row.counts->effective, first);
            Check(items.is_array() && items.size() <= kMaxItems &&
                      items.size() == std::min(limit, remaining),
                  "Invalid Work slice");
            for (const auto& item : items)
            {
                record.items.push_back(
                    {Word(item.at(0)), Word(item.at(1)), Word(item.at(2)), Word(item.at(3))});
            }
        }
        const auto& schema = package.artifacts.at(0).encoding;
        if (schema == kSceneSchema)
        {
            record.scene = DecodeScene(doc.at("scene"));
        }
        // Regenerate the redundant origin keys, dictionary, nulls and numeric types.
        Check(Encode({record.row, cutoff, record.profileCutoff, record.selection, record.items,
                      record.scene ? &*record.scene : nullptr})
                      .dump() == doc.dump(),
              "Snapshot identity or encoding mismatch");
        package.run = {"native", std::to_string(id.run)};
        package.cutoff = {"evidence-position", cutoff};
        Json summary = {{"id", "snapshot"},
                        {"target", schema},
                        {"artifact", "execution"},
                        {"primary", Identity(id)},
                        {"output", row.output ? Identity(row.output->id) : Json(nullptr)},
                        {"publication", pub},
                        {"skip", doc.at("skip")},
                        {"presentation", doc.at("presentation")},
                        {"work", work.at("state")},
                        {"payload", work.at("payload")},
                        {"timing", doc.at("primary").at("timing")},
                        {"profile", profile}};
        package.evidence.push_back({"snapshot",
                                    schema,
                                    "execution",
                                    {Execution::Submitted, Acquisition::Available,
                                     Coverage::Partial, Verification::Unverified},
                                    std::move(record)});
        return {{"cutoffDomain", package.cutoff.domain}, {"evidence", Json::array({summary})}};
    }
}
