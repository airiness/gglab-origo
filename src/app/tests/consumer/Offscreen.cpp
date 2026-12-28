#include "Observations.h"

#include <SceneRasterPrograms.h>
#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>

#include <filesystem>
#include <format>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace consumer
{
    namespace shader = origo::shader;

    namespace
    {
        std::string Digest(std::vector<std::byte>& bytes)
        {
            std::array<UCHAR, 32> hash{};
            Require(bytes.size() <= ULONG_MAX &&
                        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                   reinterpret_cast<PUCHAR>(bytes.data()),
                                   static_cast<ULONG>(bytes.size()), hash.data(),
                                   static_cast<ULONG>(hash.size())) == 0,
                    "Cannot verify scene program");
            std::string result;
            for (auto value : hash)
            {
                result += std::format("{:02x}", value);
            }
            return result;
        }

        auto LoadPrograms(rhi::BindlessStrategy strategy)
        {
            // Maximum extended-length Windows path including the terminator.
            std::array<wchar_t, 32768> path{};
            const auto length =
                GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            Require(length && length < path.size(), "Cannot locate executable");
            const auto root = std::filesystem::path(path.data()).parent_path() / "SceneShaders";
            const bool vk = strategy == rhi::BindlessStrategy::VulkanMutableV1;
            Require(vk || strategy == rhi::BindlessStrategy::D3d12DirectV1,
                    "Unknown device binding strategy");
            const auto profile =
                vk ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66;
            const auto binding = vk ? shader::BindingStrategy::VulkanMutableV1
                                    : shader::BindingStrategy::D3d12DirectV1;
            std::cout << (vk ? "spirv_1_6 VulkanMutableV1" : "sm_6_6 D3d12DirectV1") << '\n';
            std::array<std::vector<std::byte>, render::kSceneRasterPrograms.size()> files;
            for (size_t i = 0; i < files.size(); ++i)
            {
                const auto& program = render::kSceneRasterPrograms[i];
                const auto name = root / program.filename;
                const auto context = "Scene raster requires " + name.string();
                auto file = origo::core::ReadBinaryFile(name);
                Require(file.index() == 0, context);
                auto& bytes = files[i];
                bytes = Take(std::move(file));
                auto opened = shader::ShaderContainer::Open(bytes);
                if (const auto* error = std::get_if<shader::ContainerError>(&opened))
                {
                    throw std::runtime_error(context + ": " +
                                             std::string(shader::DescribeContainerError(*error)));
                }
                const auto container = Take(std::move(opened));
                bool found = false;
                for (size_t j = 0; j < container.GetEntryCount(); ++j)
                {
                    const auto entry = container.GetEntry(j).value();
                    if (entry.key.profile == profile)
                    {
                        Require(entry.key.binding == binding, context + ": incompatible binding");
                        found = true;
                        std::cout << program.filename << " id=" << container.GetIdentity().programId
                                  << " layout=" << container.GetIdentity().layoutSignature
                                  << " variant=" << entry.key.variantId
                                  << " entry=" << entry.entryPoint << '\n';
                    }
                }
                Require(found, context + ": missing device profile");
                Require(Digest(bytes) == program.sha256,
                        context + ": stale or substituted container");
            }
            return files;
        }

        render::RenderScene Square()
        {
            auto scene = Take(render::RenderScene::Create({1, 1, 1, 1}));
            const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
            const std::array sections{render::GeometrySection{0, 2, red}};
            constexpr std::array<glm::vec3, 4> positions{
                {{-1, -1, -2}, {1, -1, -2}, {1, 1, -2}, {-1, 1, -2}}};
            constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
            const auto mesh = Take(scene.CreateGeometry({4, 2, {-1, -1, -2}, {1, 1, -2}, sections},
                                                        {positions, indices}));
            Take(scene.CreateInstance({mesh}));
            return scene;
        }

        void Draw(Readback& result, render::SceneSession& session, Observations& observations)
        {
            auto& device = result.device;
            auto& queue = device.GetGraphicsQueue();
            const render::SceneViewDesc view{.extent = kExtent, .clearColor = {0, 0, 1, 1}};
            auto frame = Take(session.SubmitView(
                {.view = view}, observations.options.observation ? &observations.scene : nullptr));
            const auto& pub = frame.publication;
            const auto revision = frame.color.GetContentRevision();
            const auto state = session.GetState();
            Require(pub.sequence == 1 && pub.revision == state.acceptedRevision &&
                        state.publishedRevision == pub.revision && pub.sceneId == state.sceneId &&
                        frame.raster.draws == 1 && frame.raster.triangles == 2 &&
                        frame.raster.geometryUploads == 1,
                    "Unexpected scene publication");
            std::cout << "publication=" << pub.sequence << " revision=" << pub.revision
                      << " color=" << revision << " point=" << pub.point.GetValue()
                      << " draws=" << frame.raster.draws << " triangles=" << frame.raster.triangles
                      << " uploads=" << pub.uploadBytes << '\n';

            const auto target = result.Import();
            const auto [output, source] =
                Take(session.AddCompositePass(result.graph, result.imports, result.callbacks,
                                              frame.color, {target, kExtent, result.desc.format}));
            const auto producer = source.state.get().GetLastUse();
            result.Copy(output.version);
            const auto plan = Take(result.graph.Compile({.attachmentLoadStore = true}));
            const auto& ranges = plan.GetResources()[source.resource].initial.ranges;
            Require(producer && queue.Owns(*producer) &&
                        producer->GetValue() == pub.point.GetValue() && ranges.size() == 1 &&
                        ranges.front().contentRevision == revision,
                    "Output imported a different publication");
            auto options = observations.options;
#if ORIGO_CAPTURE
            const std::array requests{
                rg::CaptureRequest{output.token, rg::PassBoundary::After, rg::TextureRange{}}};
            options.captures = requests;
#endif
            auto batch =
                Take(rg::RecordOffscreen(plan, device, result.imports, result.callbacks, options));
            auto submitted = Submit(batch, observations.options.observation);
#if ORIGO_MEASURE
            observations.scope.reset();
#endif
            Complete(queue, submitted.point);
            Complete(queue, pub.point);
            const auto& run = batch.GetRunRecord();
            Require(
                submitted.point.GetValue() > pub.point.GetValue() && run.passes.size() == 2 &&
                    run.commands.size() == 1 &&
                    std::holds_alternative<rhi::DrawArguments>(run.commands.front().arguments) &&
                    result.state.GetLastUse() &&
                    result.state.GetLastUse()->GetValue() == submitted.point.GetValue(),
                "Output did not execute Composite and readback");
            std::cout << "output=" << submitted.point.GetValue()
                      << " producer=" << producer->GetValue()
                      << " imported=" << *ranges.front().contentRevision << '\n';
            result.Check(submitted, true);
            observations.Collect(device, frame, submitted, view, producer->GetValue(),
                                 *ranges.front().contentRevision);
        }

        void Close(render::SceneSession& session, rhi::Queue& queue)
        {
            const auto deadline = std::chrono::steady_clock::now() + kTimeout;
            for (;;)
            {
                const auto result = session.Close();
                if (result.canDestroy)
                {
                    Require(result.status == render::SceneCloseStatus::Closed, "Scene fault");
                    return;
                }
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    StopPending("Timed out settling the scene session");
                }
                // Let Close observe a fault or completion before releasing the session.
                if (result.settlement.pendingPoint)
                {
                    constexpr uint64_t kPollIntervalNs = 1'000'000;
                    static_cast<void>(queue.Wait(*result.settlement.pendingPoint, kPollIntervalNs));
                }
                static_cast<void>(session.Poll());
            }
        }
    }

    void Run(rhi::Device& device, bool pressure)
    {
        const auto files = LoadPrograms(device.GetBindlessInfo().value().strategy);
        const auto& [clear, scatter, probe, geometry, composite, clearGeometry] = files;
        auto scene = Square();
        // One directory entry, four positions, six indices and alignment padding.
        constexpr uint64_t kGeometryBytes = 4096;
        auto session = Take(render::SceneSession::Create(
            device, scene, {clear, scatter, probe, geometry, composite, clearGeometry},
            kGeometryBytes));
        Readback result(device);
        Observations observations(device, pressure, result.footprint.sizeBytes);
        try
        {
            Draw(result, *session, observations);
        }
        catch (...)
        {
#if ORIGO_MEASURE
            observations.timings.Stop();
#endif
            Close(*session, device.GetGraphicsQueue());
            throw;
        }
        Close(*session, device.GetGraphicsQueue());
    }
}
