#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace origo::shader
{
    enum class TargetProfile : std::uint32_t
    {
        VulkanSpirv16 = 1,
        D3d12Sm66 = 2
    };

    enum class BindingStrategy : std::uint32_t
    {
        Default = 0,
        VulkanMutableV1 = 1,
        D3d12DirectV1 = 2
    };

    enum class ShaderStage : std::uint32_t
    {
        Vertex = 1,
        Fragment = 2,
        Compute = 3,
        Mesh = 4
    };

    struct ShaderKey
    {
        TargetProfile profile;
        BindingStrategy binding;
        std::uint64_t variantId;
        ShaderStage stage;

        auto operator<=>(const ShaderKey&) const = default;
    };

    struct ShaderIdentity
    {
        std::uint64_t programId;
        std::uint64_t layoutSignature;
    };

    struct ShaderProvenance
    {
        std::string_view slangVersion;
        std::string_view dxcVersion;
        std::uint64_t compilerOptionsHash;
        std::uint64_t sourceHash;
    };

    struct ShaderEntry
    {
        ShaderKey key;
        std::string_view entryPoint;
        std::array<std::uint32_t, 3> threadGroupSize;
        std::span<const std::byte> bytecode;
        // Declared mesh output array bounds, not the number emitted by one invocation.
        std::uint32_t maxOutputVertices = 0;
        std::uint32_t maxOutputPrimitives = 0;
        // Mesh programs store the bindless block sizes for each stage. For legacy programs
        // these fields are zero and the sizes are available only in the generated header.
        std::uint32_t passSizeBytes = 0;
        std::uint32_t pushSizeBytes = 0;
    };

    enum class ContainerError
    {
        Truncated,
        InvalidMagic,
        UnsupportedVersion,
        InvalidSize,
        InvalidDirectory,
        UnknownKey,
        DuplicateKey,
        UnsortedDirectory,
        RangeOverflow,
        OutOfBounds,
        InvalidEntryPoint,
        InvalidBytecode,
        InvalidThreadGroup,
        InvalidProvenance,
        ProgramMismatch,
        LayoutMismatch,
        EntryNotFound,
        InvalidStageCombination,
        InvalidMeshOutput,
        InvalidBindingLayout,
        ChecksumMismatch
    };

    [[nodiscard]] std::string_view DescribeContainerError(ContainerError error);

    class ShaderContainer
    {
    public:
        // The caller keeps the buffer alive and immutable while any container or entry view exists.
        [[nodiscard]] static std::variant<ShaderContainer, ContainerError>
        Open(std::span<const std::byte> bytes);

        [[nodiscard]] std::uint32_t GetVersion() const;
        [[nodiscard]] ShaderIdentity GetIdentity() const;
        [[nodiscard]] ShaderProvenance GetProvenance() const;
        [[nodiscard]] std::size_t GetEntryCount() const;
        [[nodiscard]] std::optional<ShaderEntry> GetEntry(std::size_t index) const;
        [[nodiscard]] std::variant<ShaderEntry, ContainerError>
        FindEntry(ShaderIdentity expected, const ShaderKey& key) const;

    private:
        explicit ShaderContainer(std::span<const std::byte> bytes) : m_Bytes(bytes) {}
        std::span<const std::byte> m_Bytes;
    };
}
