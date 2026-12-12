#include <origo/rhi/RhiError.h>

namespace origo::rhi
{
    std::string FormatError(const RhiError& error)
    {
        auto text = error.operation + ": " + error.message;
        if (error.backendCode)
        {
            text += " (";
            text += error.backendCode->text;
            text += ')';
        }
        return text;
    }
}
