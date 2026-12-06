/*
 * Copyright (c) 2017-2025 The Forge Interactive Inc.
 *
 * This file is part of The-Forge
 * (see https://github.com/ConfettiFX/The-Forge).
 *
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#pragma once

#include "../Application/Config.h"

#include "../Graphics/Interfaces/IGraphics.h"
#include "../Resources/ResourceLoader/Interfaces/IResourceLoader.h"
#include "Interfaces/ILog.h"

/************************************************************************/
/* RING BUFFER MANAGEMENT											  */
/************************************************************************/

#ifndef MAX_GPU_RING_BUFFER_FRAME_SLOTS
#define MAX_GPU_RING_BUFFER_FRAME_SLOTS 8u
#endif

#ifndef GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS
#define GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS 4u
#endif

typedef enum GPURingBufferResult
{
    GPU_RING_BUFFER_RESULT_OK = 0,
    GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT,
    GPU_RING_BUFFER_RESULT_INVALID_FRAME,
    GPU_RING_BUFFER_RESULT_TOO_SMALL,
    GPU_RING_BUFFER_RESULT_OUT_OF_BOUNDS,
    GPU_RING_BUFFER_RESULT_FRAME_SLOT_EXHAUSTED,
    GPU_RING_BUFFER_RESULT_FRAME_STILL_IN_USE,
    GPU_RING_BUFFER_RESULT_WAITING_ON_FENCE,
    GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED,
} GPURingBufferResult;

typedef bool (*GPURingBufferFenceStatusFn)(void* pUserData, Fence* pFence);

// One row per frame slot.
// buffer (pBuffer) -> frame slot (mFrameSlot) -> write offset (mWriteOffset) -> in-use flag (mInUse)
// The range fields describe the bytes owned by this frame. A wrapped frame owns two half-open ranges:
// [mRangeStart, capacity) and [0, mRangeEnd).
typedef struct GPURingBufferFrameSlot
{
    Buffer*  pBuffer;
    uint32_t mFrameSlot;
    uint64_t mWriteOffset;
    bool     mInUse;

    uint64_t mFrameIndex;
    uint64_t mRangeStart;
    uint64_t mRangeEnd;
    uint64_t mAllocationCount;
    uint32_t mGeneration;
    uint32_t mExternalReferences;
    Fence*   pFence;
    bool     mFenceComplete;
    bool     mWrapped;
} GPURingBufferFrameSlot;

typedef struct GPURingBuffer
{
    Renderer* pRenderer;
    Buffer*   pBuffer;

    uint32_t mBufferAlignment;
    uint64_t mMaxBufferSize;
    uint64_t mCurrentBufferOffset;

    GPURingBufferFrameSlot mFrameSlots[MAX_GPU_RING_BUFFER_FRAME_SLOTS];
    uint32_t               mFrameSlotCount;
    uint32_t               mCurrentFrameSlot;
    uint32_t               mFrameGeneration;
    uint64_t               mCurrentFrameIndex;
    GPURingBufferFenceStatusFn pFenceStatusFn;
    void*                      pFenceStatusUserData;
    GPURingBufferResult        mLastResult;
    bool                       mFrameManaged;
    bool                       mCurrentFrameOpen;
} GPURingBuffer;

typedef struct GPURingBufferOffset
{
    Buffer*  pBuffer;
    uint64_t mOffset;
    uint64_t mSize;
    uint32_t mFrameSlot;
    uint32_t mFrameGeneration;
} GPURingBufferOffset;

static inline bool tfRingBufferRangesOverlap(uint64_t beginA, uint64_t endA, uint64_t beginB, uint64_t endB)
{
    return beginA < endB && beginB < endA;
}

static inline uint64_t tfRingBufferRoundUp(uint64_t value, uint64_t alignment, bool* pSuccess)
{
    *pSuccess = false;
    if (alignment == 0 || value > UINT64_MAX - (alignment - 1))
    {
        return 0;
    }

    *pSuccess = true;
    return (value + alignment - 1) / alignment * alignment;
}

static inline void tfResetGPURingBufferFrameSlots(GPURingBuffer* pRingBuffer, bool resetCursor)
{
    if (resetCursor)
    {
        pRingBuffer->mCurrentBufferOffset = 0;
    }

    if (pRingBuffer->mFrameSlotCount == 0)
    {
        pRingBuffer->mFrameSlotCount = GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS;
    }
    if (pRingBuffer->mFrameSlotCount > MAX_GPU_RING_BUFFER_FRAME_SLOTS)
    {
        pRingBuffer->mFrameSlotCount = MAX_GPU_RING_BUFFER_FRAME_SLOTS;
    }

    for (uint32_t i = 0; i < pRingBuffer->mFrameSlotCount; ++i)
    {
        GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[i];
        *pSlot = {};
        pSlot->pBuffer = pRingBuffer->pBuffer;
        pSlot->mFrameSlot = i;
    }

    pRingBuffer->mCurrentFrameSlot = UINT32_MAX;
    pRingBuffer->mCurrentFrameIndex = UINT64_MAX;
    pRingBuffer->mCurrentFrameOpen = false;
}

static inline bool tfRingBufferFrameSlotIntersects(const GPURingBufferFrameSlot* pSlot, uint64_t begin, uint64_t end,
                                                    uint64_t capacity)
{
    if (!pSlot->mInUse || pSlot->mAllocationCount == 0 || begin == end)
    {
        return false;
    }

    if (pSlot->mWrapped)
    {
        return tfRingBufferRangesOverlap(begin, end, pSlot->mRangeStart, capacity) ||
               tfRingBufferRangesOverlap(begin, end, 0, pSlot->mRangeEnd);
    }

    return tfRingBufferRangesOverlap(begin, end, pSlot->mRangeStart, pSlot->mRangeEnd);
}

static inline void tfRetireGPURingBufferFrameSlot(GPURingBuffer* pRingBuffer, GPURingBufferFrameSlot* pSlot)
{
    if (pRingBuffer->mCurrentFrameSlot == pSlot->mFrameSlot)
    {
        pRingBuffer->mCurrentFrameOpen = false;
    }

    pSlot->mInUse = false;
    pSlot->mExternalReferences = 0;
    pSlot->mAllocationCount = 0;
    pSlot->mRangeStart = 0;
    pSlot->mRangeEnd = 0;
    pSlot->mWrapped = false;
    pSlot->mFenceComplete = false;
}

static inline bool tfGPURingBufferFenceComplete(GPURingBuffer* pRingBuffer, GPURingBufferFrameSlot* pSlot)
{
    if (pSlot->mFenceComplete)
    {
        return true;
    }

    if (pSlot->pFence && pRingBuffer->pFenceStatusFn &&
        pRingBuffer->pFenceStatusFn(pRingBuffer->pFenceStatusUserData, pSlot->pFence))
    {
        pSlot->mFenceComplete = true;
        return true;
    }

    return false;
}

static inline void tfRecycleGPURingBufferFrameSlots(GPURingBuffer* pRingBuffer)
{
    for (uint32_t i = 0; i < pRingBuffer->mFrameSlotCount; ++i)
    {
        GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[i];
        if (!pSlot->mInUse || pSlot->mExternalReferences != 0 ||
            (i == pRingBuffer->mCurrentFrameSlot && pRingBuffer->mCurrentFrameOpen))
        {
            continue;
        }

        if (tfGPURingBufferFenceComplete(pRingBuffer, pSlot))
        {
            tfRetireGPURingBufferFrameSlot(pRingBuffer, pSlot);
        }
    }
}

static inline void initGPURingBufferFrameState(GPURingBuffer* pRingBuffer, uint32_t frameSlotCount)
{
    ASSERT(pRingBuffer);
    if (!pRingBuffer)
    {
        return;
    }

    if (frameSlotCount == 0)
    {
        frameSlotCount = GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS;
    }

    ASSERT(frameSlotCount <= MAX_GPU_RING_BUFFER_FRAME_SLOTS);
    if (frameSlotCount > MAX_GPU_RING_BUFFER_FRAME_SLOTS)
    {
        frameSlotCount = MAX_GPU_RING_BUFFER_FRAME_SLOTS;
    }

    pRingBuffer->mFrameSlotCount = frameSlotCount;
    pRingBuffer->mFrameManaged = false;
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    tfResetGPURingBufferFrameSlots(pRingBuffer, true);
}

static inline void setGPURingBufferFenceStatusCallback(GPURingBuffer* pRingBuffer, GPURingBufferFenceStatusFn pFenceStatusFn,
                                                        void* pUserData)
{
    pRingBuffer->pFenceStatusFn = pFenceStatusFn;
    pRingBuffer->pFenceStatusUserData = pUserData;
}

// Convenience callback for rings backed by a The-Forge Renderer queue fence.
static inline bool gpuRingBufferRendererFenceComplete(void* pUserData, Fence* pFence)
{
    Renderer* pRenderer = (Renderer*)pUserData;
    if (!pRenderer || !pFence)
    {
        return false;
    }

    FenceStatus status = FENCE_STATUS_NOTSUBMITTED;
    getFenceStatus(pRenderer, pFence, &status);
    return status == FENCE_STATUS_COMPLETE;
}

// Call this only after the queue fence associated with a frame slot has completed.
static inline void markGPURingBufferFrameFenceComplete(GPURingBuffer* pRingBuffer, uint32_t frameSlot)
{
    if (pRingBuffer && frameSlot < pRingBuffer->mFrameSlotCount && pRingBuffer->mFrameSlots[frameSlot].mInUse)
    {
        pRingBuffer->mFrameSlots[frameSlot].mFenceComplete = true;
    }
}

// Opens a new frame slot and binds the fence that will signal when its GPU work is done.
// The slot is not eligible for reuse until the fence completes and all external references are released.
static inline GPURingBufferResult beginGPURingBufferFrame(GPURingBuffer* pRingBuffer, uint64_t frameIndex,
                                                           Fence* pFence = NULL)
{
    if (!pRingBuffer || !pRingBuffer->pBuffer)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    if (pRingBuffer->mFrameSlotCount == 0)
    {
        pRingBuffer->mFrameSlotCount = GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS;
    }
    if (pRingBuffer->mFrameSlotCount > MAX_GPU_RING_BUFFER_FRAME_SLOTS)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
        return pRingBuffer->mLastResult;
    }

    pRingBuffer->mFrameManaged = true;

    if (pRingBuffer->mCurrentFrameOpen && pRingBuffer->mCurrentFrameIndex == frameIndex)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
        return pRingBuffer->mLastResult;
    }

    tfRecycleGPURingBufferFrameSlots(pRingBuffer);

    uint32_t freeSlot = UINT32_MAX;
    for (uint32_t i = 0; i < pRingBuffer->mFrameSlotCount; ++i)
    {
        if (!pRingBuffer->mFrameSlots[i].mInUse)
        {
            freeSlot = i;
            break;
        }
    }

    if (freeSlot == UINT32_MAX)
    {
        bool externallyReferenced = false;
        for (uint32_t i = 0; i < pRingBuffer->mFrameSlotCount; ++i)
        {
            externallyReferenced |= pRingBuffer->mFrameSlots[i].mExternalReferences != 0;
        }

        pRingBuffer->mLastResult =
            externallyReferenced ? GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED : GPU_RING_BUFFER_RESULT_FRAME_SLOT_EXHAUSTED;
        return pRingBuffer->mLastResult;
    }

    pRingBuffer->mFrameGeneration++;
    if (pRingBuffer->mFrameGeneration == 0)
    {
        pRingBuffer->mFrameGeneration = 1;
    }

    GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[freeSlot];
    *pSlot = {};
    pSlot->pBuffer = pRingBuffer->pBuffer;
    pSlot->mFrameSlot = freeSlot;
    pSlot->mWriteOffset = pRingBuffer->mCurrentBufferOffset;
    pSlot->mInUse = true;
    pSlot->mFrameIndex = frameIndex;
    pSlot->mRangeStart = pRingBuffer->mCurrentBufferOffset;
    pSlot->mRangeEnd = pRingBuffer->mCurrentBufferOffset;
    pSlot->mGeneration = pRingBuffer->mFrameGeneration;
    pSlot->pFence = pFence;

    pRingBuffer->mCurrentFrameSlot = freeSlot;
    pRingBuffer->mCurrentFrameIndex = frameIndex;
    pRingBuffer->mCurrentFrameOpen = true;
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

static inline void setGPURingBufferFrameFence(GPURingBuffer* pRingBuffer, Fence* pFence)
{
    if (pRingBuffer && pRingBuffer->mCurrentFrameOpen && pRingBuffer->mCurrentFrameSlot < pRingBuffer->mFrameSlotCount)
    {
        GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[pRingBuffer->mCurrentFrameSlot];
        pSlot->pFence = pFence;
        pSlot->mFenceComplete = false;
    }
}

static inline void endGPURingBufferFrame(GPURingBuffer* pRingBuffer)
{
    if (pRingBuffer)
    {
        pRingBuffer->mCurrentFrameOpen = false;
    }
}

static inline GPURingBufferResult retireGPURingBufferFrame(GPURingBuffer* pRingBuffer, uint32_t frameSlot,
                                                            bool fenceComplete)
{
    if (!pRingBuffer || frameSlot >= pRingBuffer->mFrameSlotCount || pRingBuffer->mFrameSlotCount == 0)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[frameSlot];
    if (!pSlot->mInUse)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
        return pRingBuffer->mLastResult;
    }

    if (pSlot->mExternalReferences != 0)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED;
        return pRingBuffer->mLastResult;
    }

    if (pSlot->pFence && !fenceComplete && !tfGPURingBufferFenceComplete(pRingBuffer, pSlot))
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_WAITING_ON_FENCE;
        return pRingBuffer->mLastResult;
    }

    tfRetireGPURingBufferFrameSlot(pRingBuffer, pSlot);
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

static inline GPURingBufferResult recycleGPURingBufferFrames(GPURingBuffer* pRingBuffer)
{
    if (!pRingBuffer)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    tfRecycleGPURingBufferFrameSlots(pRingBuffer);
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

static inline GPURingBufferResult tryGetGPURingBufferOffset(GPURingBuffer* pRingBuffer, uint32_t memoryRequirement,
                                                             uint32_t alignment, GPURingBufferOffset* pOutOffset);

// Keeps a frame slot alive for a consumer outside the ring's normal frame lifetime.
// Every successful retain must be matched by releaseGPURingBufferOffset.
static inline GPURingBufferResult retainGPURingBufferOffset(GPURingBuffer* pRingBuffer,
                                                             const GPURingBufferOffset* pOffset)
{
    if (!pRingBuffer || !pOffset || !pRingBuffer->mFrameManaged || pOffset->mFrameSlot >= pRingBuffer->mFrameSlotCount)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[pOffset->mFrameSlot];
    if (!pSlot->mInUse || pSlot->mGeneration != pOffset->mFrameGeneration || pSlot->pBuffer != pOffset->pBuffer ||
        pOffset->mOffset > pRingBuffer->mMaxBufferSize ||
        pOffset->mSize > pRingBuffer->mMaxBufferSize - pOffset->mOffset || pSlot->mExternalReferences == UINT32_MAX)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
        return pRingBuffer->mLastResult;
    }

    pSlot->mExternalReferences++;
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

static inline GPURingBufferResult releaseGPURingBufferOffset(GPURingBuffer* pRingBuffer,
                                                              const GPURingBufferOffset* pOffset)
{
    if (!pRingBuffer || !pOffset || pOffset->mFrameSlot >= pRingBuffer->mFrameSlotCount)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[pOffset->mFrameSlot];
    if (!pSlot->mInUse || pSlot->mGeneration != pOffset->mFrameGeneration || pSlot->mExternalReferences == 0)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
        return pRingBuffer->mLastResult;
    }

    pSlot->mExternalReferences--;
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

#ifndef MAX_GPU_CMD_POOLS_PER_RING
#define MAX_GPU_CMD_POOLS_PER_RING 64u
#endif
#ifndef MAX_GPU_CMDS_PER_POOL
#define MAX_GPU_CMDS_PER_POOL 4u
#endif

typedef struct GpuCmdRingDesc
{
    // Queue used to create the command pools
    Queue*   pQueue;
    // Number of command pools in this ring
    uint32_t mPoolCount;
    // Number of command buffers to be created per command pool
    uint32_t mCmdPerPoolCount;
    // Whether to add fence, semaphore for this ring
    bool     mAddSyncPrimitives;
} GpuCmdRingDesc;

typedef struct GpuCmdRingElement
{
    CmdPool*   pCmdPool;
    Cmd**      pCmds;
    Fence*     pFence;
    Semaphore* pSemaphore;
} GpuCmdRingElement;

// Lightweight wrapper that works as a ring for command pools, command buffers
typedef struct GpuCmdRing
{
    CmdPool*   pCmdPools[MAX_GPU_CMD_POOLS_PER_RING];
    Cmd*       pCmds[MAX_GPU_CMD_POOLS_PER_RING][MAX_GPU_CMDS_PER_POOL];
    Fence*     pFences[MAX_GPU_CMD_POOLS_PER_RING][MAX_GPU_CMDS_PER_POOL];
    Semaphore* pSemaphores[MAX_GPU_CMD_POOLS_PER_RING][MAX_GPU_CMDS_PER_POOL];
    uint32_t   mPoolIndex;
    uint32_t   mCmdIndex;
    uint32_t   mFenceIndex;
    uint32_t   mPoolCount;
    uint32_t   mCmdPerPoolCount;
} GpuCmdRing;

static inline void addGPURingBuffer(Renderer* pRenderer, const BufferDesc* pBufferDesc, GPURingBuffer* pRingBuffer)
{
    *pRingBuffer = {};
    pRingBuffer->pRenderer = pRenderer;
    pRingBuffer->mMaxBufferSize = pBufferDesc->mSize;
    pRingBuffer->mBufferAlignment = sizeof(float[4]);
    BufferLoadDesc loadDesc = {};
    loadDesc.mDesc = *pBufferDesc;
    loadDesc.mDesc.pName = "GPURingBuffer";
    loadDesc.ppBuffer = &pRingBuffer->pBuffer;
    addResource(&loadDesc, NULL);
    initGPURingBufferFrameState(pRingBuffer, GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS);
}

static inline void addUniformGPURingBuffer(Renderer* pRenderer, uint32_t requiredUniformBufferSize, GPURingBuffer* pRingBuffer,
                                           bool const ownMemory = false, ResourceMemoryUsage memoryUsage = RESOURCE_MEMORY_USAGE_CPU_TO_GPU)
{
    *pRingBuffer = {};
    pRingBuffer->pRenderer = pRenderer;

    const uint32_t uniformBufferAlignment = (uint32_t)pRenderer->pGpu->mUniformBufferAlignment;
    const uint32_t maxUniformBufferSize = requiredUniformBufferSize;
    pRingBuffer->mBufferAlignment = uniformBufferAlignment;
    pRingBuffer->mMaxBufferSize = maxUniformBufferSize;

    BufferDesc ubDesc = {};
    ubDesc.mDescriptors = DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    ubDesc.mMemoryUsage = memoryUsage;
    ubDesc.mFlags =
        (ubDesc.mMemoryUsage != RESOURCE_MEMORY_USAGE_GPU_ONLY ? BUFFER_CREATION_FLAG_PERSISTENT_MAP_BIT : BUFFER_CREATION_FLAG_NONE) |
        BUFFER_CREATION_FLAG_NO_DESCRIPTOR_VIEW_CREATION;

    if (ownMemory)
        ubDesc.mFlags |= BUFFER_CREATION_FLAG_OWN_MEMORY_BIT;
    ubDesc.mSize = maxUniformBufferSize;
    ubDesc.pName = "UniformGPURingBuffer";
    BufferLoadDesc loadDesc = {};
    loadDesc.mDesc = ubDesc;
    loadDesc.ppBuffer = &pRingBuffer->pBuffer;
    addResource(&loadDesc, NULL);
    initGPURingBufferFrameState(pRingBuffer, GPU_RING_BUFFER_DEFAULT_FRAME_SLOTS);
}

static inline void removeGPURingBuffer(GPURingBuffer* pRingBuffer) { removeResource(pRingBuffer->pBuffer); }

static inline void resetGPURingBuffer(GPURingBuffer* pRingBuffer)
{
    // This is an explicit full reset. Retire all slots before calling it when
    // the ring is frame managed; outstanding references are invalidated.
    tfResetGPURingBufferFrameSlots(pRingBuffer, true);
}

static inline GPURingBufferResult tryGetGPURingBufferOffset(GPURingBuffer* pRingBuffer, uint32_t memoryRequirement,
                                                             uint32_t alignment, GPURingBufferOffset* pOutOffset)
{
    if (!pRingBuffer || !pOutOffset || !pRingBuffer->pBuffer)
    {
        return GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
    }

    const uint64_t requestedAlignment = alignment ? alignment : pRingBuffer->mBufferAlignment;
    bool           roundUpSucceeded = false;
    const uint64_t alignedSize = tfRingBufferRoundUp(memoryRequirement, requestedAlignment, &roundUpSucceeded);
    if (!roundUpSucceeded)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT;
        return pRingBuffer->mLastResult;
    }

    if (alignedSize > pRingBuffer->mMaxBufferSize)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_TOO_SMALL;
        return pRingBuffer->mLastResult;
    }

    uint64_t writeOffset = pRingBuffer->mCurrentBufferOffset;
    if (pRingBuffer->mFrameManaged)
    {
        if (!pRingBuffer->mCurrentFrameOpen || pRingBuffer->mCurrentFrameSlot >= pRingBuffer->mFrameSlotCount)
        {
            pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_INVALID_FRAME;
            return pRingBuffer->mLastResult;
        }

        GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[pRingBuffer->mCurrentFrameSlot];
        if (!pSlot->mInUse || pSlot->pBuffer != pRingBuffer->pBuffer || pSlot->mWriteOffset != writeOffset)
        {
            pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OUT_OF_BOUNDS;
            return pRingBuffer->mLastResult;
        }
    }

    if (writeOffset > pRingBuffer->mMaxBufferSize)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OUT_OF_BOUNDS;
        return pRingBuffer->mLastResult;
    }

    if (alignedSize > pRingBuffer->mMaxBufferSize - writeOffset)
    {
        writeOffset = 0;
    }

    if (alignedSize > pRingBuffer->mMaxBufferSize - writeOffset)
    {
        pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OUT_OF_BOUNDS;
        return pRingBuffer->mLastResult;
    }

    const uint64_t allocationEnd = writeOffset + alignedSize;

    if (pRingBuffer->mFrameManaged)
    {
        bool                    externallyReferenced = false;
        bool                    waitingOnFence = false;
        bool                    stillInUse = false;
        GPURingBufferFrameSlot* pWriteSlot = &pRingBuffer->mFrameSlots[pRingBuffer->mCurrentFrameSlot];

        for (uint32_t i = 0; i < pRingBuffer->mFrameSlotCount; ++i)
        {
            GPURingBufferFrameSlot* pSlot = &pRingBuffer->mFrameSlots[i];
            if (tfRingBufferFrameSlotIntersects(pSlot, writeOffset, allocationEnd, pRingBuffer->mMaxBufferSize))
            {
                stillInUse = true;
                externallyReferenced |= pSlot->mExternalReferences != 0;
                waitingOnFence |= pSlot->pFence && !pSlot->mFenceComplete;
            }
        }

        if (externallyReferenced || waitingOnFence)
        {
            pRingBuffer->mLastResult =
                externallyReferenced ? GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED : GPU_RING_BUFFER_RESULT_WAITING_ON_FENCE;
            return pRingBuffer->mLastResult;
        }

        if (stillInUse)
        {
            pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_FRAME_STILL_IN_USE;
            return pRingBuffer->mLastResult;
        }

        // The table row is validated before any state is updated. This keeps a
        // failed allocation from advancing the cursor into in-use frame data.
        if (pWriteSlot->mAllocationCount == 0)
        {
            pWriteSlot->mRangeStart = writeOffset;
            pWriteSlot->mRangeEnd = allocationEnd;
            pWriteSlot->mWrapped = false;
        }
        else
        {
            if (!pWriteSlot->mWrapped &&
                (writeOffset < pWriteSlot->mRangeStart || writeOffset < pWriteSlot->mWriteOffset))
            {
                pWriteSlot->mWrapped = true;
            }
            pWriteSlot->mRangeEnd = allocationEnd;
        }

        pWriteSlot->mWriteOffset = allocationEnd >= pRingBuffer->mMaxBufferSize ? 0 : allocationEnd;
        pWriteSlot->mAllocationCount++;

        pOutOffset->pBuffer = pWriteSlot->pBuffer;
        pOutOffset->mOffset = writeOffset;
        pOutOffset->mSize = alignedSize;
        pOutOffset->mFrameSlot = pWriteSlot->mFrameSlot;
        pOutOffset->mFrameGeneration = pWriteSlot->mGeneration;
    }
    else
    {
        pOutOffset->pBuffer = pRingBuffer->pBuffer;
        pOutOffset->mOffset = writeOffset;
        pOutOffset->mSize = alignedSize;
        pOutOffset->mFrameSlot = UINT32_MAX;
        pOutOffset->mFrameGeneration = 0;
    }

    pRingBuffer->mCurrentBufferOffset = allocationEnd >= pRingBuffer->mMaxBufferSize ? 0 : allocationEnd;
    pRingBuffer->mLastResult = GPU_RING_BUFFER_RESULT_OK;
    return pRingBuffer->mLastResult;
}

static inline GPURingBufferOffset getGPURingBufferOffset(GPURingBuffer* pRingBuffer, uint32_t memoryRequirement, uint32_t alignment = 0)
{
    GPURingBufferOffset offset = {};
    const GPURingBufferResult result = tryGetGPURingBufferOffset(pRingBuffer, memoryRequirement, alignment, &offset);
    if (result != GPU_RING_BUFFER_RESULT_OK)
    {
        ASSERT(false && "Ring Buffer too small for memory requirement");
        return GPURingBufferOffset{};
    }

    return offset;
}

static inline void initGpuCmdRing(Renderer* pRenderer, const GpuCmdRingDesc* pDesc, GpuCmdRing* pOut)
{
    ASSERT(pDesc->mPoolCount <= MAX_GPU_CMD_POOLS_PER_RING);
    ASSERT(pDesc->mCmdPerPoolCount <= MAX_GPU_CMDS_PER_POOL);

    pOut->mPoolCount = pDesc->mPoolCount;
    pOut->mCmdPerPoolCount = pDesc->mCmdPerPoolCount;

    CmdPoolDesc poolDesc = {};
    poolDesc.mTransient = false;
    poolDesc.pQueue = pDesc->pQueue;

    for (uint32_t pool = 0; pool < pDesc->mPoolCount; ++pool)
    {
        initCmdPool(pRenderer, &poolDesc, &pOut->pCmdPools[pool]);
        CmdDesc cmdDesc = {};
        cmdDesc.pPool = pOut->pCmdPools[pool];
        for (uint32_t cmd = 0; cmd < pDesc->mCmdPerPoolCount; ++cmd)
        {
#ifdef ENABLE_GRAPHICS_DEBUG_ANNOTATION
            static char buffer[MAX_DEBUG_NAME_LENGTH];
            snprintf(buffer, sizeof(buffer), "GpuCmdRing Pool %u Cmd %u", pool, cmd);
            cmdDesc.pName = buffer;
#endif // ENABLE_GRAPHICS_DEBUG_ANNOTATION
            initCmd(pRenderer, &cmdDesc, &pOut->pCmds[pool][cmd]);

            if (pDesc->mAddSyncPrimitives)
            {
                initFence(pRenderer, &pOut->pFences[pool][cmd]);
                initSemaphore(pRenderer, &pOut->pSemaphores[pool][cmd]);
            }
        }
    }

    pOut->mPoolIndex = UINT32_MAX;
    pOut->mCmdIndex = UINT32_MAX;
    pOut->mFenceIndex = UINT32_MAX;
}

static inline void exitGpuCmdRing(Renderer* pRenderer, GpuCmdRing* pRing)
{
    for (uint32_t pool = 0; pool < pRing->mPoolCount; ++pool)
    {
        for (uint32_t cmd = 0; cmd < pRing->mCmdPerPoolCount; ++cmd)
        {
            exitCmd(pRenderer, pRing->pCmds[pool][cmd]);
            if (pRing->pSemaphores[pool][cmd])
            {
                exitSemaphore(pRenderer, pRing->pSemaphores[pool][cmd]);
            }
            if (pRing->pFences[pool][cmd])
            {
                exitFence(pRenderer, pRing->pFences[pool][cmd]);
            }
        }
        exitCmdPool(pRenderer, pRing->pCmdPools[pool]);
    }
    *pRing = {};
}

static inline GpuCmdRingElement getNextGpuCmdRingElement(GpuCmdRing* pRing, bool cyclePool, uint32_t cmdCount)
{
    if (cyclePool)
    {
        pRing->mPoolIndex = (pRing->mPoolIndex + 1) % pRing->mPoolCount;
        pRing->mCmdIndex = 0;
        pRing->mFenceIndex = 0;
    }

    if (pRing->mCmdIndex + cmdCount > pRing->mCmdPerPoolCount)
    {
        ASSERT(false && "Out of command buffers for this pool");
        return GpuCmdRingElement{};
    }

    GpuCmdRingElement ret = {};
    ret.pCmdPool = pRing->pCmdPools[pRing->mPoolIndex];
    ret.pCmds = &pRing->pCmds[pRing->mPoolIndex][pRing->mCmdIndex];
    ret.pFence = pRing->pFences[pRing->mPoolIndex][pRing->mFenceIndex];
    ret.pSemaphore = pRing->pSemaphores[pRing->mPoolIndex][pRing->mFenceIndex];

    pRing->mCmdIndex += cmdCount;
    ++pRing->mFenceIndex;

    return ret;
}
