#include "TableReadbackLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::TableWords> indices : register(b1, space1);

[shader("compute")]
[numthreads(64, 1, 1)]
void readSceneTableWords(uint3 id : SV_DispatchThreadID)
{
    if (id.x < indices.wordCount)
    {
        let source = OrigoBindless::ResolveStructuredBufferUniform<uint>(indices.source);
        let destination = OrigoBindless::ResolveStructuredUavUniform<uint>(indices.destination);
        destination[id.x] = source[id.x];
    }
}
