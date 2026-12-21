#pragma once

#include <slang-com-ptr.h>

namespace origo::shaderc
{
    void RemoveSpirvDebugLocalNames(Slang::ComPtr<slang::IBlob>& code);
}
