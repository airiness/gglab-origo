#include "Visibility.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ResolveVisibilityIndices> resolve : register(b1, space1);

[shader("vertex")]
float4 fullscreen(uint vertex: SV_VertexID) : SV_Position
{
    static const float2 corners[] = { float2(-1, -1), float2(-1, 3), float2(3, -1) };
    return float4(corners[vertex], 0, 1);
}

[shader("fragment")]
float4 resolveVisibility(float4 position: SV_Position) : SV_Target0
{
    let draw = resolve.draw;
    let image = OrigoBindless::ResolveTexture2D(draw.visibility);
    let bytes = uint4(round(image.Load(int3(int2(position.xy), 0)) * 255.0));
    let code = bytes.x | (bytes.y << 8) | (bytes.z << 16) | (bytes.w << 24);
    if (code == SceneAbi::kVisibilityBackground)
    {
        return resolve.clearColor;
    }
    // Keep the original code in the visibility attachment for independent validation.
    static const float4 invalid = float4(1, 0, 1, 1);
    let local = code & ((1u << SceneAbi::kVisibilityTriangleBits) - 1);
    if (local >= SceneAbi::kMeshTrianglesPerGroup)
    {
        return invalid;
    }
    let groupIndex = code >> SceneAbi::kVisibilityTriangleBits;
    let storage = OrigoBindless::ResolveRawBuffer(draw.geometryData);
    VisibilityGroup group;
    if (!LoadVisibilityGroup(draw, groupIndex, storage, group))
    {
        return invalid;
    }
    VisibilityTriangle triangle;
    if (!LoadVisibilityTriangle(storage, group, local, triangle))
    {
        return invalid;
    }
    uint slot;
    SceneAbi::MaterialRecord material;
    if (!ResolveMaterial(view.scene, group.instance, group.sectionIndex, slot, material))
    {
        return invalid;
    }
    return float4(material.baseColor.rgb, 1);
}
