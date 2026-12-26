#pragma once

#include <origo/rhi/Instance.h>

namespace origo::rhi::tests
{
    // Device selection can fail after the host starts and before any work is submitted.
    void ReportRun(uint64_t run);
    void ReportExecutionDevice(const Instance& instance, const Device& device);
}
