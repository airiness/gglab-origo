#pragma once

#include "../../shaders/SceneLayout.h"

#ifdef __cplusplus
#define ORIGO_WORK_UINT std::uint32_t
#define ORIGO_WORK_STRUCT(Name) struct alignas(16) Name
#else
#define ORIGO_WORK_UINT uint
#define ORIGO_WORK_STRUCT(Name) [OrigoShared("SceneTestAbi::" #Name)] struct Name
#endif

namespace SceneTestAbi
{
    static const ORIGO_WORK_UINT kWorkUnwritten = 0;
    static const ORIGO_WORK_UINT kWorkEmpty = 1;
    static const ORIGO_WORK_UINT kWorkDisabled = 2;
    static const ORIGO_WORK_UINT kWorkInvalid = 3;
    static const ORIGO_WORK_UINT kWorkCulled = 4;
    static const ORIGO_WORK_UINT kWorkPassed = 5;
    static const ORIGO_WORK_UINT kWorkFallback = 6;

    ORIGO_WORK_STRUCT(WorkReservation)
    {
        ORIGO_WORK_UINT decision;
        ORIGO_WORK_UINT reservationBase;
        ORIGO_WORK_UINT requestedSections;
        ORIGO_WORK_UINT writtenSections;
    };

    static const ORIGO_WORK_UINT kFaultNone = 0;
    static const ORIGO_WORK_UINT kFaultDirectoryGeneration = 1;
    static const ORIGO_WORK_UINT kFaultInvalidAddress = 2;
    static const ORIGO_WORK_UINT kFaultDirectoryOverlap = 3;
    static const ORIGO_WORK_UINT kFaultPositionRange = 4;
    static const ORIGO_WORK_UINT kFaultSectionRange = 5;
    static const ORIGO_WORK_UINT kFaultExtraLoad = 6;
    static const ORIGO_WORK_UINT kFaultDuplicateLoad = 7;

    ORIGO_WORK_STRUCT(WorkLoad)
    {
        ORIGO_WORK_UINT count;
        ORIGO_WORK_UINT instanceSlot;
        ORIGO_WORK_UINT sectionIndex;
        ORIGO_WORK_UINT instanceGeneration;
    };

    static const ORIGO_WORK_UINT kGuardSlot = 0x13579bdf;
    static const ORIGO_WORK_UINT kGuardSection = 0x2468ace0;
    static const ORIGO_WORK_UINT kGuardInstanceGeneration = 0x76543210;
    static const ORIGO_WORK_UINT kGuardGeometryGeneration = 0x11223344;
}

#undef ORIGO_WORK_UINT
#undef ORIGO_WORK_STRUCT
