#pragma once

namespace origo::viewer
{
    struct OutputSubmission;

    [[nodiscard]] const char* PresentName(const OutputSubmission& output);
    void ReportControl(bool diagnostics, const char* name);
    void ReportWindowOutput(const OutputSubmission& output, bool includeGraph);
}
