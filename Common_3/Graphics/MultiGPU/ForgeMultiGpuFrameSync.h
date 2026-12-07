#pragma once

#include "MultiGpuFrameSync.h"

#include "../Interfaces/IGraphics.h"

#include <chrono>
#include <cstdint>

namespace TheForge
{
namespace MultiGpu
{

inline uint64_t mgpForgeFenceHandle(Fence* pFence)
{
    return reinterpret_cast<uint64_t>(pFence);
}

inline uint64_t mgpForgeResourceHandle(void* pResource)
{
    return reinterpret_cast<uint64_t>(pResource);
}

struct MGPForgeBackendContext
{
    Renderer* pRenderers[kMaxGpus] = {};
    uint32_t  rendererCount = 0;
    MGPCopySubmitFn copySubmit = nullptr;
    void*           copyUserData = nullptr;
};

inline uint64_t mgpForgeNowNs(void*)
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

inline MGPFenceState mgpForgePollFence(void* userData, uint32_t gpuIndex, uint64_t fenceHandle)
{
    MGPForgeBackendContext* context = static_cast<MGPForgeBackendContext*>(userData);
    if (context == nullptr || fenceHandle == kInvalidHandle)
    {
        return MGPFenceState::NotSubmitted;
    }

    Renderer* pRenderer = nullptr;
    if (gpuIndex < context->rendererCount)
    {
        pRenderer = context->pRenderers[gpuIndex];
    }
    else if (context->rendererCount > 0)
    {
        pRenderer = context->pRenderers[0];
    }
    if (pRenderer == nullptr)
    {
        return MGPFenceState::Unknown;
    }

    Fence* pFence = reinterpret_cast<Fence*>(static_cast<uintptr_t>(fenceHandle));
    FenceStatus fenceStatus = FENCE_STATUS_NOTSUBMITTED;
    getFenceStatus(pRenderer, pFence, &fenceStatus);
    switch (fenceStatus)
    {
    case FENCE_STATUS_COMPLETE: return MGPFenceState::Complete;
    case FENCE_STATUS_INCOMPLETE: return MGPFenceState::Incomplete;
    case FENCE_STATUS_NOTSUBMITTED: return MGPFenceState::NotSubmitted;
    }
    return MGPFenceState::Unknown;
}

inline MGPResult mgpForgeCopyTrampoline(void* userData, const MGPCopyRequest& request, uint64_t* outCopyFence,
                                       uint32_t* outCopyFenceGpu)
{
    MGPForgeBackendContext* context = static_cast<MGPForgeBackendContext*>(userData);
    if (context == nullptr || context->copySubmit == nullptr)
    {
        return MGPResult::BackendMissing;
    }
    return context->copySubmit(context->copyUserData, request, outCopyFence, outCopyFenceGpu);
}

inline MGPBackend makeForgeBackend(MGPForgeBackendContext& context)
{
    MGPBackend backend{};
    backend.userData = &context;
    backend.nowNs = &mgpForgeNowNs;
    backend.pollFence = &mgpForgePollFence;
    backend.submitCopy = &mgpForgeCopyTrampoline;
    return backend;
}

// The Forge's blocking waitForFences() has no timeout. The scheduler's bounded polling loop uses
// getFenceStatus(), so a stuck or slow fence returns MGPResult::FenceTimeout instead of hanging the frame.
inline MGPResult mgpForgeWaitFrame(MultiGpuFrameSyncScheduler& scheduler, uint64_t frameId, uint64_t timeoutNs)
{
    return scheduler.waitForFrame(frameId, timeoutNs);
}

} // namespace MultiGpu
} // namespace TheForge
