#pragma once

#include "SceneFrameStorage.h"

#include <origo/render/SceneView.h>

namespace origo::render::detail
{
    // A graph imports one frozen view. Each pass declares its own reads of the final table versions.
    class PreparedSceneView
    {
    public:
        using TableVersions = std::array<rendergraph::BufferVersion, kSceneTables.size()>;

        PreparedSceneView(const SceneViewDesc& view, const TableVersions& versions)
            : m_View(view), m_Versions(versions)
        {
        }

        [[nodiscard]] std::variant<std::monostate, SceneError, rhi::RhiError>
        Prepare(rhi::Device& device, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports, const SceneTableViews& views,
                const SceneTableAllocations& tables, uint64_t revision, uint64_t sequence,
                uint32_t geometryStorageBytes, bool hasReaders);
        [[nodiscard]] const glm::mat4& GetWorldToClip() const { return m_WorldToClip; }
        [[nodiscard]] const SceneViewDesc& GetView() const { return m_View; }
        [[nodiscard]] const SceneAbi::SceneViewConstants& GetConstants() const
        {
            return m_Constants;
        }
        [[nodiscard]] SceneRootCommand Read(rendergraph::Graph& graph, rendergraph::PassHandle pass,
                                            rhi::PipelineStage constantStages,
                                            rhi::PipelineStage tableStages) const;

    private:
        SceneViewDesc m_View;
        glm::mat4 m_WorldToClip{1};
        TableVersions m_Versions;
        SceneAbi::SceneViewConstants m_Constants{};
        rhi::OwnedBuffer m_Buffer;
        std::optional<rendergraph::ImportedResource> m_Imported;
        std::optional<SceneRootBinding> m_Root;
        std::optional<rendergraph::BufferVersion> m_Version;
    };
}
