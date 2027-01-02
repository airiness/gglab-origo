#include "D3D12Bindless.h"

#include "BindlessLimits.h"

#include "D3D12CommandList.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"
#include "D3D12Results.h"

#include <iterator>

namespace origo::rhi::d3d12
{
    namespace
    {
        constexpr UINT kPassRootParameter = 0;
        constexpr UINT kPushRootParameter = 1;
        namespace abi = shader::bindless;
        constexpr UINT kConstantRegisterSizeBytes = sizeof(float) * 4;
        static_assert(detail::kPassConstantOffsetAlignmentBytes ==
                      D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        static_assert(abi::kMaxPassConstantBytes ==
                      D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * kConstantRegisterSizeBytes);
        static_assert(detail::kRawViewOffsetAlignmentBytes == D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT);
        static_assert(BindlessInfo::kMaxStructuredViewStrideBytes ==
                      D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES);

        D3D12_CPU_DESCRIPTOR_HANDLE Slot(ID3D12DescriptorHeap& heap, uint32_t index,
                                         uint32_t increment)
        {
            auto handle = heap.GetCPUDescriptorHandleForHeapStart();
            handle.ptr += static_cast<SIZE_T>(index) * increment;
            return handle;
        }

        D3D12_TEXTURE_ADDRESS_MODE ToNative(SamplerAddress address)
        {
            return address == SamplerAddress::Clamp ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP
                                                    : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        }

        template <typename Data>
        std::optional<RhiError> CheckFeature(ID3D12Device& device, D3D12_FEATURE feature,
                                             Data& data, const char* name)
        {
            const auto result = device.CheckFeatureSupport(feature, &data, sizeof(data));
            if (FAILED(result))
            {
                return ClassifyFailure("ID3D12Device::CheckFeatureSupport", name, result,
                                       device.GetDeviceRemovedReason());
            }
            return {};
        }
    }

    std::optional<RhiError> CheckBindless(ID3D12Device& device, const BindlessDesc& request,
                                          std::vector<std::string>& reasons,
                                          std::optional<MeshShaderLimits>* meshLimits)
    {
        D3D12_FEATURE_DATA_SHADER_MODEL shader{D3D_SHADER_MODEL_6_6};
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        D3D12_FEATURE_DATA_ROOT_SIGNATURE root{D3D_ROOT_SIGNATURE_VERSION_1_1};
        D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
        if (auto error =
                CheckFeature(device, D3D12_FEATURE_SHADER_MODEL, shader, "bindless shader model"))
        {
            return error;
        }
        if (auto error =
                CheckFeature(device, D3D12_FEATURE_D3D12_OPTIONS, options, "bindless binding tier"))
        {
            return error;
        }
        if (auto error =
                CheckFeature(device, D3D12_FEATURE_ROOT_SIGNATURE, root, "bindless root signature"))
        {
            return error;
        }
        if (auto error = CheckFeature(device, D3D12_FEATURE_FORMAT_SUPPORT, format,
                                      "bindless RGBA8 sampling"))
        {
            return error;
        }
        if (request.meshShader)
        {
            D3D12_FEATURE_DATA_D3D12_OPTIONS7 mesh{};
            if (auto error =
                    CheckFeature(device, D3D12_FEATURE_D3D12_OPTIONS7, mesh, "mesh shader tier"))
            {
                return error;
            }
            if (mesh.MeshShaderTier < D3D12_MESH_SHADER_TIER_1)
            {
                reasons.emplace_back("Mesh Shader Tier 1 required, unsupported");
            }
            else if (meshLimits)
            {
                *meshLimits = kMeshLimits;
            }
        }
        if (shader.HighestShaderModel < D3D_SHADER_MODEL_6_6)
        {
            reasons.emplace_back("Shader Model 6.6 unavailable");
        }
        if (options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_3)
        {
            reasons.emplace_back("Resource Binding Tier 3 unavailable");
        }
        if (root.HighestVersion < D3D_ROOT_SIGNATURE_VERSION_1_1)
        {
            reasons.emplace_back("root signature 1.1 unavailable");
        }
        constexpr auto colorSupport =
            D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
        if ((format.Support1 & colorSupport) != colorSupport)
        {
            reasons.emplace_back("RGBA8_UNORM shader sampling unavailable");
        }
        // Use the portable shader-visible resource heap limit. Tier 3 can expose larger heaps
        // without a separately queryable capacity.
        if (request.resourceCapacity > D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_2)
        {
            reasons.emplace_back(
                "resource capacity exceeds the shader-visible resource heap limit");
        }
        if (request.samplerCapacity > D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE)
        {
            reasons.emplace_back("sampler capacity exceeds the shader-visible sampler heap limit");
        }
        return {};
    }

    Bindless::Bindless(Device& owner, const BindlessDesc& request)
        : m_Owner(owner),
          m_Info{BindlessStrategy::D3d12DirectV1, request.resourceCapacity,
                 request.samplerCapacity,         1,
                 owner.MaxBufferSize(),           D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT,
                 abi::kMaxPassConstantBytes}
    {
        if (request.meshShader)
        {
            m_Info.meshShader = kMeshLimits;
        }
    }

    Bindless::~Bindless()
    {
        if (m_Owner.retainNative)
        {
            static_cast<void>(m_Root.Detach());
            static_cast<void>(m_Samplers.Detach());
            static_cast<void>(m_Resources.Detach());
        }
    }

    std::optional<RhiError> Bindless::Initialize()
    {
        auto& device = *m_Owner.device.Get();
        const D3D12_DESCRIPTOR_HEAP_DESC resources{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                   m_Info.resourceCapacity,
                                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        auto result = device.CreateDescriptorHeap(&resources, IID_PPV_ARGS(&m_Resources));
        if (FAILED(result))
        {
            return m_Owner.Error("ID3D12Device::CreateDescriptorHeap", "bindless resources",
                                 result);
        }
        const D3D12_DESCRIPTOR_HEAP_DESC samplers{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
                                                  m_Info.samplerCapacity,
                                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        result = device.CreateDescriptorHeap(&samplers, IID_PPV_ARGS(&m_Samplers));
        if (FAILED(result))
        {
            return m_Owner.Error("ID3D12Device::CreateDescriptorHeap", "bindless samplers", result);
        }
        m_ResourceIncrement = device.GetDescriptorHandleIncrementSize(resources.Type);
        m_SamplerIncrement = device.GetDescriptorHandleIncrementSize(samplers.Type);

        std::array<D3D12_ROOT_PARAMETER1, 2> parameters{};
        parameters[kPassRootParameter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[kPassRootParameter].Descriptor = {
            .ShaderRegister = abi::kD3d12PassRegister,
            .RegisterSpace = abi::kD3d12ConstantRegisterSpace,
            .Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
        parameters[kPassRootParameter].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        parameters[kPushRootParameter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[kPushRootParameter].Constants = {.ShaderRegister = abi::kD3d12PushRegister,
                                                    .RegisterSpace =
                                                        abi::kD3d12ConstantRegisterSpace,
                                                    .Num32BitValues = abi::kPushWordCount};
        parameters[kPushRootParameter].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
        desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        desc.Desc_1_1 = {static_cast<UINT>(parameters.size()), parameters.data(), 0, nullptr,
                         D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                             D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
        ComPtr<ID3DBlob> bytes;
        ComPtr<ID3DBlob> errors;
        result = D3D12SerializeVersionedRootSignature(&desc, &bytes, &errors);
        if (FAILED(result))
        {
            return m_Owner.Error("D3D12SerializeVersionedRootSignature",
                                 errors ? static_cast<const char*>(errors->GetBufferPointer())
                                        : "bindless root signature",
                                 result);
        }
        result = device.CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(),
                                            IID_PPV_ARGS(&m_Root));
        if (FAILED(result))
        {
            return m_Owner.Error("ID3D12Device::CreateRootSignature", "bindless root signature",
                                 result);
        }
        return {};
    }

    Bindless::WriteResult Bindless::WriteTexture(uint32_t index, detail::TextureBackend& texture,
                                                 uint32_t mip)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Texture2D.MostDetailedMip = mip;
        desc.Texture2D.MipLevels = 1;
        m_Owner.device->CreateShaderResourceView(
            static_cast<Texture&>(texture).resource, &desc,
            Slot(*m_Resources.Get(), index, m_ResourceIncrement));
        return {};
    }

    Bindless::WriteResult Bindless::WriteBuffer(uint32_t index, DescriptorKind kind,
                                                detail::BufferBackend& buffer, BufferRange range,
                                                uint32_t strideBytes)
    {
        auto* resource = static_cast<Buffer&>(buffer).resource.Get();
        const auto slot = Slot(*m_Resources.Get(), index, m_ResourceIncrement);
        const auto elementBytes = strideBytes ? strideBytes : sizeof(uint32_t);
        const auto first = range.offsetBytes / elementBytes;
        const auto count = static_cast<UINT>(range.sizeBytes / elementBytes);
        if (kind == DescriptorKind::StructuredBufferUav)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.FirstElement = first;
            desc.Buffer.NumElements = count;
            desc.Buffer.StructureByteStride = strideBytes;
            m_Owner.device->CreateUnorderedAccessView(resource, nullptr, &desc, slot);
            return {};
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.FirstElement = first;
        desc.Buffer.NumElements = count;
        desc.Buffer.StructureByteStride = strideBytes;
        if (kind == DescriptorKind::RawBufferSrv)
        {
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        }
        m_Owner.device->CreateShaderResourceView(resource, &desc, slot);
        return {};
    }

    Bindless::WriteResult Bindless::WriteSampler(uint32_t index, const SamplerDesc& desc)
    {
        const auto filter = desc.filter == SamplerFilter::Point ? D3D12_FILTER_MIN_MAG_MIP_POINT
                                                                : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        const D3D12_SAMPLER_DESC native{.Filter = filter,
                                        .AddressU = ToNative(desc.addressU),
                                        .AddressV = ToNative(desc.addressV),
                                        .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                        .MaxAnisotropy = 1,
                                        .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER};
        m_Owner.device->CreateSampler(&native, Slot(*m_Samplers.Get(), index, m_SamplerIncrement));
        return {};
    }

    void Bindless::RecordBindings(detail::CommandStorage& storage,
                                  const detail::PreparedBindings& bindings, detail::BindPoint point)
    {
        auto& commands = static_cast<GraphicsCommands&>(storage);
        auto& list = *commands.list.Get();
        if (!commands.descriptorHeapsSet)
        {
            ID3D12DescriptorHeap* heaps[]{m_Resources.Get(), m_Samplers.Get()};
            list.SetDescriptorHeaps(static_cast<UINT>(std::size(heaps)), heaps);
            commands.descriptorHeapsSet = true;
        }
        const bool compute = point == detail::BindPoint::Compute;
        auto& rootSet = compute ? commands.computeBindingsSet : commands.graphicsBindingsSet;
        if (!rootSet)
        {
            if (compute)
            {
                list.SetComputeRootSignature(m_Root.Get());
            }
            else
            {
                list.SetGraphicsRootSignature(m_Root.Get());
            }
            rootSet = true;
        }
        if (bindings.constants)
        {
            const auto& constants = *bindings.constants;
            const auto& buffer = static_cast<const Buffer&>(*constants.buffer);
            const auto address =
                buffer.resource->GetGPUVirtualAddress() + constants.range.offsetBytes;
            if (compute)
            {
                list.SetComputeRootConstantBufferView(kPassRootParameter, address);
            }
            else
            {
                list.SetGraphicsRootConstantBufferView(kPassRootParameter, address);
            }
        }
        if (compute)
        {
            list.SetComputeRoot32BitConstants(kPushRootParameter, abi::kPushWordCount,
                                              bindings.push.data(), 0);
        }
        else
        {
            list.SetGraphicsRoot32BitConstants(kPushRootParameter, abi::kPushWordCount,
                                               bindings.push.data(), 0);
        }
    }

    void Bindless::RetainNativeUntilExit()
    {
        m_Owner.RetainNativeUntilExit();
    }
}
