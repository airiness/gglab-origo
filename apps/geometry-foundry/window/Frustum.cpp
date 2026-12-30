#include "Storm.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>

namespace origo::foundry
{
    namespace
    {
        template <typename T> auto Words(const T& v)
        {
            return std::bit_cast<std::array<uint32_t, sizeof(T) / sizeof(float)>>(v);
        }

        Json Encode(const SpatialPlan& p)
        {
            return {{"recipe", p.recipe},      {"plane", p.plane},
                    {"shape", p.shape},        {"position", p.position},
                    {"origin", p.origin},      {"microns", p.microns},
                    {"scale", p.scalePercent}, {"aspect", p.aspectPercent},
                    {"degrees", p.degrees},    {"near", p.nearPercent},
                    {"cull", p.cull},          {"capacity", p.capacity},
                    {"mode", p.mode}};
        }

        SpatialPlan Decode(const Json& j)
        {
            const auto number = [&](const char* name, int low, int high)
            {
                const auto& value = j.at(name);
                Require(value.is_number_integer() &&
                            (!value.is_number_unsigned() ||
                             value.get<uint64_t>() <= static_cast<uint64_t>(high)) &&
                            value >= low && value <= high,
                        "Invalid spatial parameter");
                return value.get<int>();
            };
            SpatialPlan p;
            p.recipe = static_cast<Experiment>(number("recipe", 0, 3));
            p.plane = number("plane", 0, 4);
            p.shape = number("shape", 0, 8);
            Require(j.at("position").is_number(), "Expected spatial position");
            p.position = j.at("position").get<double>();
            Require(p.position >= -8 && p.position <= 8, "Position outside track");
            p.origin = number("origin", 0, 3);
            p.microns = number("microns", -1000000, 1000000);
            p.scalePercent = number("scale", 25, 200);
            p.aspectPercent = number("aspect", 50, 200);
            p.degrees = number("degrees", 45, 110);
            p.nearPercent = number("near", 10, 200);
            p.cull = j.at("cull").get<bool>();
            p.capacity = number("capacity", 0, kSpatialMaps);
            p.mode = static_cast<Inspection>(number("mode", 0, 2));
            Require(j == Encode(p), "Unexpected spatial fields");
            return p;
        }

        // All translations here are relative to the locked eye. Quantize only at admission.
        glm::dmat4 RelativeTransform(const SpatialPlan& p, uint32_t slot, double slope)
        {
            glm::dmat4 m{1.};
            glm::dvec3 center{0, 0, -4};
            if (p.recipe == Experiment::Crossing)
            {
                if (p.plane == 4)
                {
                    center.z = p.position - 6;
                }
                else
                {
                    center[p.plane / 2] = (p.plane % 2 ? 1 : -1) * p.position;
                }
            }
            else if (p.recipe == Experiment::Slab)
            {
                center.x = p.position;
                switch (p.shape)
                {
                case 0:
                    m[0][0] = 8;
                    m[1][1] = .2;
                    m[2][2] = .25;
                    break;
                case 1:
                    center.z = 0;
                    m[2][2] = 2;
                    break;
                case 2:
                    center.z = -.5;
                    break;
                case 3:
                    center.y = -.75;
                    break;
                case 4:
                    center.z = -1000000;
                    break;
                case 5:
                    m[0] = {.8, .6, 0, 0};
                    m[1] = {-.6, .8, 0, 0};
                    break;
                case 6:
                    m[0][0] = 3;
                    m[1][1] = .25;
                    break;
                case 7:
                    m[0][0] = -1;
                    break;
                case 8:
                    m[1][0] = 1.5;
                    break;
                }
            }
            else if (p.recipe == Experiment::Precision)
            {
                const double s = p.scalePercent / 100.;
                m[0][0] = m[1][1] = m[2][2] = s;
                center.x = (4 + s) * slope + s + p.microns * 1e-6;
            }
            else if (slot != 0)
            {
                // X extends two metres to the left. Y extends one metre to the right.
                center.x =
                    (slot == 1 ? 1. : -1.) * (5 * slope + (slot == 1 ? 2 : 1) + p.microns * 1e-6);
                center.y = slot == 1 ? -.75 : .75;
            }
            m[3] = glm::dvec4(center, 1);
            return m;
        }
    }

    Faces Measure(const Body& body, const glm::dmat4& clip, bool ideal)
    {
        const auto matrix = ideal ? body.ideal : glm::dmat4(body.matrix);
        Faces result{};
        result.maxima.fill(-std::numeric_limits<double>::infinity());
        const glm::dvec4 bound{glm::max(glm::abs(body.low), glm::abs(body.high)), 1};
        glm::dvec4 scale{0};
        for (int i = 0; i < 4; ++i)
        {
            scale += glm::abs(matrix[i]) * bound[i];
        }
        for (int face = 0; face < 5; ++face)
        {
            for (int i = 0; i < 4; ++i)
            {
                result.margin[face] +=
                    32 * 0x1p-24 * scale[i] * (std::abs(clip[i][3]) + std::abs(clip[i][face / 2]));
            }
        }
        for (int mask = 0; mask < 8; ++mask)
        {
            glm::dvec4 point{0, 0, 0, 1};
            for (int i = 0; i < 3; ++i)
            {
                point[i] = (mask & (1 << i)) ? body.high[i] : body.low[i];
            }
            const auto q = clip * (matrix * point);
            const std::array values{q.w + q.x, q.w - q.x, q.w + q.y, q.w - q.y, q.w - q.z};
            result.containsCorner |= std::ranges::min(values) >= 0.;
            for (size_t i = 0; i < values.size(); ++i)
            {
                result.maxima[i] = std::max(result.maxima[i], values[i]);
            }
        }
        return result;
    }

    LiveRecording Frustum::Start()
    {
        LiveRecording recording({120, 3, 0, 3});
        Payload carrier;
        carrier.gravity = 0;
        recording.Commit({0, carrier});
        recording.Commit({0, Burst{3}});
        return recording;
    }

    void Frustum::Create(render::RenderScene& scene)
    {
        const auto material = Check(scene.CreateMaterial({{.15f, .75f, .55f, 1}}));
        for (uint32_t slot = 0; slot < 2; ++slot)
        {
            auto mesh = slot ? geometry::MakePlane(3, 2).value() : geometry::MakeCube(2).value();
            if (slot)
            {
                for (auto& point : mesh.positions)
                {
                    point.x -= .5f;
                }
                mesh.boundsMin.x -= .5f;
                mesh.boundsMax.x -= .5f;
            }
            auto& body = bodies[slot];
            body.low = mesh.boundsMin;
            body.high = mesh.boundsMax;
            std::vector<render::GeometrySection> sections;
            const uint32_t stride = slot ? 1 : 2;
            for (uint32_t i = 0; i < kLengths[slot]; ++i)
            {
                sections.push_back({i * stride, stride, material});
            }
            body.geometry =
                Check(scene.CreateGeometry({static_cast<uint32_t>(mesh.positions.size()),
                                            static_cast<uint32_t>(mesh.triangleIndices.size() / 3),
                                            body.low, body.high, sections},
                                           {mesh.positions, mesh.triangleIndices, mesh.normals}));
        }
        bodies[2] = bodies[0];
    }

    Json Frustum::Schedule() const
    {
        auto entries = Json::array();
        for (const auto& frame : frames)
        {
            entries.push_back(Encode(frame));
        }
        return {{"version", 1}, {"frames", std::move(entries)}};
    }

    void Frustum::LoadPlan(const Json& data, size_t count)
    {
        Require(data.size() == 2 && data.at("version").is_number_unsigned() &&
                    data.at("version") == 1 && data.at("frames").is_array() &&
                    data.at("frames").size() == count,
                "Invalid spatial schedule");
        for (const auto& entry : data.at("frames"))
        {
            frames.push_back(Decode(entry));
        }
    }

    void Frustum::Prepare(Storm& storm, render::SceneViewRequest& request, Json& edits)
    {
        if (storm.live)
        {
            frames.push_back(plan);
        }
        const bool precision = plan.recipe == Experiment::Precision;
        const double eye = precision ? kOrigins.at(plan.origin) : 0;
        const double aspect = precision ? plan.aspectPercent / 100. : 1;
        const double nearPlane = precision ? plan.nearPercent / 100. : 1;
        const double angle = glm::radians(precision ? double(plan.degrees) : 90.);
        const double tangent = angle == std::numbers::pi / 2 ? 1. : std::tan(angle / 2);
        idealClip = glm::dmat4{0.};
        idealClip[0][0] = 1 / (tangent * aspect);
        idealClip[1][1] = 1 / tangent;
        idealClip[2][3] = -1;
        idealClip[3][2] = nearPlane;
        auto& view = request.view;
        view.directionalLight.reset();
        view.nearPlaneMeters = static_cast<float>(nearPlane);
        view.verticalFovRadians = static_cast<float>(angle);
        view.worldToView = glm::mat4{1};
        // Composite requires the physical window extent. Compensate horizontal stretch
        // in the affine view so the logical lens has its own locked aspect.
        const auto stretch =
            static_cast<float>(view.extent.width) / view.extent.height / static_cast<float>(aspect);
        view.worldToView[0][0] = stretch;
        view.worldToView[3] = glm::vec4(-eye * stretch, -eye, -eye, 1);
        auto& stage = *storm.stage;
        const uint32_t primary = plan.recipe == Experiment::Slab && plan.shape == 3 ? 1 : 0;
        for (uint32_t i = 0; i < bodies.size(); ++i)
        {
            const ObjectId id = i + 1;
            Require(storm.State().Find(id) != nullptr, "Missing spatial carrier");
            auto& body = bodies[i];
            const bool active = plan.recipe == Experiment::Cut || i == primary;
            body.ideal = active ? RelativeTransform(plan, i, tangent * aspect) : glm::dmat4{1.};
            glm::dmat4 pose = body.ideal;
            if (active)
            {
                pose[3] += glm::dvec4(eye, eye, eye, 0);
            }
            body.matrix = glm::mat4(pose);
            if (storm.sequence == 0)
            {
                const auto instance =
                    Check(stage.scene.CreateInstance({body.geometry, body.matrix, active}));
                stage.active.emplace(id, Binding{instance, body.geometry, body.matrix, 1});
                edits.push_back(
                    {"create", id, instance.GetSlot(), instance.GetGeneration(), active});
            }
            auto& binding = stage.active.at(id);
            if (binding.transform != body.matrix)
            {
                Require(!stage.scene.SetTransform(binding.instance, body.matrix), "Move failed");
                binding.transform = body.matrix;
                edits.push_back({"move", id});
            }
            if (storm.sequence && active != body.enabled)
            {
                Require(!stage.scene.SetRasterEnabled(binding.instance, active), "Enable failed");
                edits.push_back({"enable", id, active});
            }
            body.enabled = active;
        }
        focus = primary;
        request.bindingInputs = render::SceneSection{stage.active.at(primary + 1).instance, 0};
        if (storm.options.observe && plan.mode != Inspection::Off)
        {
            request.geometryWork = render::GeometryWorkRequest{
                plan.mode == Inspection::Detailed ? render::GeometryWorkInspection::Detailed
                                                  : render::GeometryWorkInspection::Statistics,
                plan.cull, static_cast<uint32_t>(plan.capacity)};
        }
    }

    Json Frustum::Record(Storm& storm, const render::SceneViewReceipt& frame)
    {
        const auto& pub = frame.publication;
        const auto& v =
            *std::get<std::shared_ptr<const render::SceneBindingInputs>>(pub.bindingInputs);
        Require(v.sequence == pub.sequence && v.revision == pub.revision &&
                    v.binding.target ==
                        render::SceneSection{storm.stage->active.at(focus + 1).instance, 0} &&
                    v.binding.geometry == bodies[focus].geometry && v.rasterEnabled &&
                    v.objectToWorld == bodies[focus].matrix,
                "Mismatched spatial proof");
        actualClip.reset();
        sample.emplace(WorkSample{
            {}, pub.sequence, pub.point.GetValue(), pub.revision, 0, 0, frame.geometryWorkStatus});
        if (!storm.journal.is_open())
        {
            return nullptr;
        }
        auto bindings = Json::array();
        for (uint32_t i = 0; i < bodies.size(); ++i)
        {
            const auto& b = bodies[i];
            const auto instance = storm.stage->active.at(i + 1).instance;
            bindings.push_back({{"object", i + 1},
                                {"enabled", b.enabled},
                                {"instance", {instance.GetSlot(), instance.GetGeneration()}},
                                {"geometry", {b.geometry.GetSlot(), b.geometry.GetGeneration()}},
                                {"box", {Words(b.low), Words(b.high)}},
                                {"matrix", Words(b.matrix)},
                                {"relative", std::bit_cast<std::array<double, 16>>(b.ideal)}});
        }
        return {
            {"plan", Encode(plan)}, {"bindings", std::move(bindings)}, {"proof", SectionProof(v)}};
    }

    void Frustum::Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing)
    {
        const auto& pub = work.publication;
        Require(sample && sample->sequence == pub.sequence && sample->revision == pub.revision &&
                    sample->point == pub.point.GetValue() && !sample->delivered &&
                    sample->status == render::GeometryWorkObservationStatus::Submitted &&
                    work.materialMapCapacity == kSpatialMaps &&
                    work.capacity == static_cast<uint32_t>(plan.capacity) &&
                    work.request.frustumCulling == plan.cull &&
                    (work.request.inspection == render::GeometryWorkInspection::Detailed) ==
                        (plan.mode == Inspection::Detailed),
                "Wrong spatial observation");
        sample->delivered = storm.sequence;
        actualClip = work.worldToClip;
        if (const auto* d = std::get_if<render::GeometryWorkDetails>(&work.value))
        {
            sample->details = *d;
            sample->stats = d->statistics;
        }
        else if (const auto* s = std::get_if<render::GeometryWorkStatistics>(&work.value))
        {
            sample->stats = *s;
        }
        else
        {
            ++storm.absentWork;
            sample->error = "Work read failed";
        }
        if (sample->stats)
        {
            Require(sample->stats->observedSequence == pub.sequence, "Wrong spatial sequence");
        }
        if (storm.journal.is_open())
        {
            auto result = WorkEvidence(work, *sample);
            result["run"] = storm.run;
            result["view"] = Words(work.view.worldToView);
            result["clip"] = Words(work.worldToClip);
            result["lens"] =
                Words(std::array{work.view.verticalFovRadians, work.view.nearPlaneMeters});
            result["extent"] = {work.view.extent.width, work.view.extent.height};
            storm.Log({{"work", pub.sequence},
                       {"after", storm.sequence},
                       {"closing", closing},
                       {"result", std::move(result)}});
        }
    }
}
