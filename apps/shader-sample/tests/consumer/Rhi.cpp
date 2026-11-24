#include <origo/rhi/AdapterSelection.h>

int main()
{
    return origo::rhi::SelectAdapters({}).attempts.empty() ? 0 : 1;
}
