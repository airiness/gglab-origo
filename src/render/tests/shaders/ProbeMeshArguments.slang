#include "MeshProbeLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::MeshProbe> probe : register(b1, space1);

[shader("compute")]
[numthreads(1, 1, 1)]
void writeArguments()
{
    let output = OrigoBindless::ResolveStructuredUavUniform<uint>(probe.arguments);
    output[0] = probe.groups;
    output[1] = 1;
    output[2] = 1;
}
