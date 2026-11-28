#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Pipeline.h>

int main()
{
    origo::rhi::OwnedGraphicsPipeline graphics;
    origo::rhi::OwnedComputePipeline compute;
    graphics.Reset();
    compute.Reset();
    return origo::rhi::SelectAdapters({}).attempts.empty() ? 0 : 1;
}
