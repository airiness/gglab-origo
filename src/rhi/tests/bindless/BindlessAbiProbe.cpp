#include "../TestExitCode.h"

#include "BindlessAbiProbe.h"

#include <origo/core/BinaryFile.h>

#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>

namespace origo::rhi::test
{
    namespace
    {
        constexpr uint32_t kPassValue = 171;
        constexpr uint32_t kPushValue = 321;
        constexpr uint32_t kSentinel = 0xA5A5A5A5;

        template <typename Word, size_t Count>
        void Store(Fixture& fixture, uint32_t offset, const std::array<Word, Count>& values)
        {
            std::memcpy(fixture.upload.data() + offset, values.data(), sizeof(Word) * Count);
        }

        Fixture MakeFixture()
        {
            Fixture fixture;
            Store(fixture, kPassOffset,
                  std::array{kWorkListView.slot, kMaterialTableView.slot, kPassValue, 0u});
            fixture.push = {1, kOutputSlot, kPushValue, 0};
            Store(fixture, kWorkListView.offset, std::array{99u, 0u, 1u, 1u, 0u});
            Store(fixture, kMaterialTableView.offset,
                  std::array{kFirstTextureSlot, 1u, kRawInputViews[0].slot,
                             kStructuredInputViews[0].slot, kFirstTextureSlot + 1, 2u,
                             kRawInputViews[1].slot, kStructuredInputViews[1].slot});
            Store(fixture, kRawInputViews[0].offset, std::array{40u, 401u});
            Store(fixture, kRawInputViews[1].offset, std::array{50u, 502u});
            Store(fixture, kStructuredInputViews[0].offset,
                  std::array{60u, 0u, 0u, 0u, 603u, 0u, 0u, 0u});
            Store(fixture, kStructuredInputViews[1].offset,
                  std::array{70u, 0u, 0u, 0u, 704u, 0u, 0u, 0u});
            Store(fixture, kTextureOffset,
                  std::array<uint8_t, 8>{16, 32, 64, 255, 80, 96, 128, 255});
            Store(fixture, kTextureOffset + kViewAlignment,
                  std::array<uint8_t, 8>{32, 80, 128, 255, 160, 144, 32, 255});
            std::array<uint32_t, kOutputSize / sizeof(uint32_t)> sentinels;
            sentinels.fill(kSentinel);
            Store(fixture, kOutputInitializer, sentinels);
            return fixture;
        }

        std::vector<std::byte> LoadShader(const std::filesystem::path& path)
        {
            auto loaded = core::ReadBinaryFile(path);
            if (const auto* error = std::get_if<core::BinaryFileError>(&loaded);
                error && *error == core::BinaryFileError::Read)
            {
                throw std::runtime_error("Cannot read shader bytecode: " + path.string());
            }
            auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
            if (!bytes || bytes->empty())
            {
                throw std::runtime_error("Invalid shader bytecode size: " + path.string());
            }
            return std::move(*bytes);
        }

        void CheckReadback(std::span<const std::byte> bytes)
        {
            constexpr std::array<Record, 2> expected{{
                {{16, 32, 64, 255}, 401, 603, kPassValue, kPushValue},
                {{64, 96, 104, 255}, 502, 704, kPassValue, kPushValue},
            }};
            constexpr std::array material{0u, 1u, 1u, 0u};
            constexpr std::array fields{"r", "g", "b", "a", "raw", "structured", "pass", "push"};
            if (bytes.size() != kOutputSize)
            {
                throw std::runtime_error("Unexpected readback size");
            }
            for (size_t offset = 0; offset < bytes.size(); offset += sizeof(uint32_t))
            {
                uint32_t actual;
                std::memcpy(&actual, bytes.data() + offset, sizeof(actual));
                if (offset < kOutputOffset || offset >= kOutputOffset + kLaneCount * sizeof(Record))
                {
                    if (actual != kSentinel)
                    {
                        throw std::runtime_error("Changed sentinel at byte " +
                                                 std::to_string(offset));
                    }
                    continue;
                }
                const size_t lane = (offset - kOutputOffset) / sizeof(Record);
                const size_t field = (offset - kOutputOffset) % sizeof(Record) / sizeof(uint32_t);
                const auto& record = expected[material[lane]];
                std::array<uint32_t, fields.size()> words{
                    record.rgba[0], record.rgba[1],    record.rgba[2], record.rgba[3],
                    record.raw,     record.structured, record.pass,    record.push};
                if (actual != words[field])
                {
                    throw std::runtime_error(
                        "Lane " + std::to_string(lane) + " field " + fields[field] + ": expected " +
                        std::to_string(words[field]) + ", got " + std::to_string(actual));
                }
                std::cout << "lane " << lane << ' ' << fields[field] << '=' << actual << '\n';
            }
            std::cout << "Readback passed: 32 fields and " << kOutputSize / sizeof(uint32_t) - 32
                      << " sentinel words\n";
        }
    }
}

int main(int argc, char** argv)
{
    using namespace origo::rhi::test;
    std::cout << std::unitbuf;
    try
    {
        if (argc < 2)
        {
            throw std::runtime_error(
                "Usage: probe SHADER [--adapter NAME] [--default-capacity] "
                "or probe STAGES --mesh-pipeline MESH --adapter UUID|luid:HEX "
                "or probe STAGES --mesh-indirect SCENE --adapter UUID|luid:HEX");
        }
        auto capacity = kSmallCapacity;
        std::string_view adapterFilter;
        std::string_view deviceProbe;
        std::filesystem::path meshProgram;
        for (int index = 2; index < argc; ++index)
        {
            const std::string_view argument = argv[index];
            if (argument == "--adapter" && index + 1 < argc)
            {
                adapterFilter = argv[++index];
            }
            else if ((argument == "--mesh-pipeline" || argument == "--mesh-indirect" ||
                      argument == "--mesh-identities" || argument == "--mesh-color") &&
                     index + 1 < argc && deviceProbe.empty())
            {
                deviceProbe = argument;
                meshProgram = argv[++index];
            }
            else if (argument == "--default-capacity")
            {
                capacity = kDefaultCapacity;
            }
            else if ((argument == "--pipeline-bindings" || argument == "--draw-vertex-counts" ||
                      argument == "--color-attachment-lifetime" ||
                      argument == "--draw-system-values" || argument == "--generated-vertices" ||
                      argument == "--vertex-pulling" || argument == "--reverse-z" ||
                      argument == "--dual-stage-sampling" || argument == "--attachment-blend" ||
                      argument == "--draw-binding-replacement" ||
                      argument == "--depth-attachments" ||
                      argument == "--depth-attachment-rollback") &&
                     deviceProbe.empty())
            {
                deviceProbe = argument;
            }
            else
            {
                throw std::runtime_error("Unknown argument: " + std::string(argument));
            }
        }
        const auto shader = LoadShader(argv[1]);
        if (deviceProbe == "--mesh-pipeline")
        {
            RunMeshPipelineProbe(shader, LoadShader(meshProgram), adapterFilter);
            return 0;
        }
        if (!meshProgram.empty())
        {
            const auto directory = std::filesystem::path(argv[1]).parent_path();
            const auto scene = origo::core::ReadBinaryFile(meshProgram);
            const auto* bytes = std::get_if<std::vector<std::byte>>(&scene);
            if (!bytes)
            {
                throw std::runtime_error("Cannot read mesh scene: " + meshProgram.string());
            }
            const auto mode = deviceProbe == "--mesh-color"        ? MeshReadback::ColorOnly
                              : deviceProbe == "--mesh-identities" ? MeshReadback::Identities
                                                                   : MeshReadback::Work;
            const auto producer = LoadShader(directory / "GenerateMeshWork.orsc");
            RunMeshPipelineProbe(shader, LoadShader(directory / "DrawMeshWork.orsc"), adapterFilter,
                                 {producer, *bytes, mode});
            return 0;
        }
        if (deviceProbe == "--pipeline-bindings")
        {
            RunPipelineBindingsProbe(shader, adapterFilter);
            return 0;
        }
        if (deviceProbe == "--draw-vertex-counts")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::VertexCounts);
            return 0;
        }
        if (deviceProbe == "--color-attachment-lifetime")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::ColorAttachmentLifetime);
            return 0;
        }
        if (deviceProbe == "--draw-system-values")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::SystemValues);
            return 0;
        }
        if (deviceProbe == "--generated-vertices")
        {
            const auto producer =
                LoadShader(std::filesystem::path(argv[1]).parent_path() / "GenerateVertices.orsc");
            RunGeneratedVerticesProbe(producer, shader, adapterFilter);
            return 0;
        }
        if (deviceProbe == "--vertex-pulling")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::VertexPulling);
            return 0;
        }
        if (deviceProbe == "--reverse-z")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::ReverseZ);
            return 0;
        }
        if (deviceProbe == "--attachment-blend")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::AttachmentBlend);
            return 0;
        }
        if (deviceProbe == "--dual-stage-sampling")
        {
            RunDrawProbe(shader, adapterFilter, DrawProbeCase::DualStageSampling);
            return 0;
        }
        if (deviceProbe == "--draw-binding-replacement")
        {
            RunDrawBindingReplacementProbe(shader, adapterFilter);
            return 0;
        }
        if (deviceProbe == "--depth-attachments" || deviceProbe == "--depth-attachment-rollback")
        {
            RunDrawProbe(shader, adapterFilter,
                         deviceProbe == "--depth-attachments"
                             ? DrawProbeCase::DepthAttachments
                             : DrawProbeCase::DepthAttachmentRollback);
            return 0;
        }
        const auto stages =
            LoadShader(std::filesystem::path(argv[1]).parent_path() / "PipelineStages.orsc");
        CheckReadback(
            RunBindlessContainerProbe(shader, stages, MakeFixture(), capacity, adapterFilter));
        return 0;
    }
    catch (const AdapterUnavailable& error)
    {
        std::cerr << "Skipped: " << error.what() << '\n';
        return static_cast<int>(origo::rhi::tests::ExitCode::NoAdapter);
    }
    catch (const std::exception& error)
    {
        std::cerr << "Bindless ABI probe failed: " << error.what() << '\n';
        return 1;
    }
}
