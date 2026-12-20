// Feed an independently verified, complete offscreen courtyard report through the same
// ImGui review controls as the window host. No device, live scene or query pages.
#include <origo/core/Require.h>
#include <origo/devtools/MeasurementPanel.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>

#include <imgui.h>
#include <nlohmann/json.hpp>

namespace
{
    using namespace origo;
    using core::Require;
    using Json = nlohmann::json;
    namespace p = profiling;

    uint64_t Number(const Json& source)
    {
        const auto& text = source.get_ref<const std::string&>();
        uint64_t value{};
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        Require(result.ec == std::errc{} && result.ptr == end, "Invalid identity");
        return value;
    }

    p::GpuRecord Graph(const Json& g)
    {
        Require(g.at("state") == "available", "Expected complete graph coverage");
        p::GpuRecord record;
        record.id = {Number(g.at("graph")), Number(g.at("submission")), Number(g.at("point")),
                     Number(g.at("device")), g.at("queue").get<uint32_t>()};
        record.state = p::Availability::Available;
        record.graph = {Number(g.at("ticks").front()), Number(g.at("ticks").back()),
                        g.at("ns").get<double>()};
        return record;
    }

    // Project the fields consumed by the summary, identity and member views only.
    p::Sample Member(const Json& m)
    {
        Require(m.at("valid") == true && m.at("presentation") == "offscreen" &&
                    m.at("attempt") == "submitted",
                "Expected a valid offscreen submission");
        p::Sample row{};
        row.key = {Number(m.at("run")), Number(m.at("dictionary")), Number(m.at("operation"))};
        row.step = Number(m.at("step"));
        row.configuration = Number(m.at("configuration"));
        row.scene = Number(m.at("scene"));
        row.sequence = Number(m.at("sequence"));
        row.revision = Number(m.at("revision"));
        row.color = Number(m.at("color"));
        row.producerColor = Number(m.at("producerColor"));
        row.producerPoint = Number(m.at("producerPoint"));
        row.sceneGraph = Graph(m.at("sceneGraph"));
        row.outputGraph = Graph(m.at("outputGraph"));
        Require(row.sceneGraph.id.point == row.producerPoint && row.color == row.producerColor,
                "Wrong scene producer");
        row.attempt = p::Attempt::Submitted;
        row.presentation = p::Presentation::Offscreen;
        row.width = m.at("extent").at(0).get<uint32_t>();
        row.height = m.at("extent").at(1).get<uint32_t>();
        row.verticalFovRadians = m.at("verticalFovRadians").get<float>();
        row.nearPlaneMeters = m.at("nearPlaneMeters").get<float>();
        m.at("worldToView").get_to(row.worldToView);
        const auto& work = m.at("work");
        Require(work.at("state") == "available", "Expected complete work coverage");
        row.work.state = p::Availability::Available;
        work.at("requested").get_to(row.work.requested);
        work.at("effective").get_to(row.work.effective);
        work.at("dropped").get_to(row.work.dropped);
        const auto& root = m.at("scopes").at(0);
        Require(root.at("validTime") == true && root.at("complete") == true &&
                    root.at("parent") == p::kNoScope,
                "Expected an intact CPU root");
        row.ticksPerSecond = Number(m.at("ticksPerSecond"));
        row.scopeCount = 1;
        row.scopes[0] = {root.at("definition").get<uint32_t>(), p::kNoScope,
                         Number(root.at("begin")), Number(root.at("end"))};
        return row;
    }

    void Review(Json& doc)
    {
        const auto& h = doc.at("header");
        const auto& expected = doc.at("summary");
        auto& members = doc.at("members");
        const auto count = members.size();
        Require(
            (h.at("schema") == "origo.measurement/2" || h.at("schema") == "origo.measurement/3") &&
                h.at("workload").at("event") == "courtyard-benchmark" &&
                h.at("anchor") == "scene-submission" && h.at("target") == count && count &&
                count <= 300 && h.at("requireSceneTime") == true &&
                h.at("requireOutputTime") == true && h.at("requireWork") == true &&
                expected.at("success") == true,
            "Expected a complete timed courtyard report with work");
        std::sort(members.begin(), members.end(), [](const Json& a, const Json& b)
                  { return Number(a.at("operation")) < Number(b.at("operation")); });
        const p::Cursor cutoff{Number(h.at("run")), Number(h.at("dictionary")),
                               Number(h.at("cutoff"))};
        constexpr size_t kBytes = 16 * 1024 * 1024;
        p::History history(cutoff.run, cutoff.generation,
                           {count, 1, count, count, kBytes, kBytes, count * 16});
        p::MeasurementWindow window(history,
                                    {count, 0, count, 1, p::Anchor::Scene, true, true, true});
        for (const auto& member : members)
        {
            window.Observe(history.Append(Member(member)).value());
        }
        Require(window.Collect(0), "Replay incomplete");
        auto summary = p::AnalyzeMeasurement(window);
        Require(summary.Success() && summary.coverage.joint == expected.at("sceneAndWork") &&
                    count == expected.at("members"),
                "Coverage mismatch");
        // The replay history has a separate change cursor. Display the source cutoff.
        auto snapshot = std::make_shared<p::Snapshot>(*summary.snapshot);
        snapshot->cutoff = cutoff;
        summary.snapshot = std::move(snapshot);
        devtools::MeasurementPanel panel;
        const devtools::MeasurementLimits limits{history, count, false, false, false,
                                                 0,       {},    false, false};
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1200, 640};
        io.Fonts->Build();
        const std::string message = "Offscreen report";
        const auto frame = [&](std::string_view name)
        {
            ImVec2 center{-1, -1};
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Review");
            (void)panel.Draw({limits, &window, &summary, 0,
                              summary.snapshot->members.front().key.operation, message},
                             [&](const char* id)
                             {
                                 if (name == id && ImGui::IsItemVisible())
                                 {
                                     const auto a = ImGui::GetItemRectMin();
                                     const auto b = ImGui::GetItemRectMax();
                                     center = {(a.x + b.x) / 2, (a.y + b.y) / 2};
                                 }
                             });
            ImGui::End();
            ImGui::Render();
            return center;
        };
        frame("");
        Json selections = Json::object();
        const auto check = [&](const char* label, const char* key, const p::Distribution& values)
        {
            const auto& dist = expected.at(key);
            Require(values.count == dist.at("count"), "Wrong distribution denominator");
            const auto select =
                [&](const char* title, const char* rank, const p::RankedValue& value)
            {
                const auto id = std::string(label) + " " + title;
                const auto point = frame(id);
                Require(point.x > 0 && point.y > 0, "Missing rank button");
                io.AddMousePosEvent(point.x, point.y);
                frame("");
                io.AddMouseButtonEvent(0, true);
                frame("");
                io.AddMouseButtonEvent(0, false);
                frame("");
                const auto* row = summary.Find(panel.Selected());
                Require(row && row->key == value.key &&
                            row->key.operation ==
                                Number(dist.at(std::string(rank) + "Operation")) &&
                            value.value == dist.at(rank).get<double>(),
                        "Rank or member mismatch");
                selections[id] = {{"operation", row->key.operation},
                                  {"point", row->sceneGraph.id.point},
                                  {"value", value.value}};
            };
            select("P50", "p50", values.p50.value());
            select("P95", "p95", values.p95.value());
            select("Max", "max", values.maximum.value());
        };
        check("CPU ns", "cpuNs", summary.cpuNs);
        check("Scene ns", "sceneNs", summary.sceneNs);
        check("Output ns", "outputNs", summary.outputNs);
        check("Items", "effectiveItems", summary.effectiveItems);
        check("ns / item", "sceneNsPerEffectiveItem", summary.sceneNsPerEffectiveItem);
        std::cout << Json{{"run", cutoff.run},
                          {"dictionary", cutoff.generation},
                          {"cutoff", cutoff.position},
                          {"members", count},
                          {"selections", selections}}
                         .dump()
                  << '\n';
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 2, "Expected a measurement JSON file");
    std::ifstream input(argv[1]);
    auto doc = Json::parse(input);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(),
                                                                            ImGui::DestroyContext);
    Review(doc);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
