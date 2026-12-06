#include "../RingBuffer.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

static int gFailures = 0;

extern "C" void _FailedAssert(const char* pFile, int line, const char* pStatement, const char* pMessage, ...)
{
    std::fprintf(stderr, "ASSERT %s:%d: %s %s\n", pFile, line, pStatement, pMessage ? pMessage : "");
    ++gFailures;
}

#define CHECK(expression)                                                                                                    \
    do                                                                                                                       \
    {                                                                                                                        \
        if (!(expression))                                                                                                   \
        {                                                                                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expression);                                               \
            ++gFailures;                                                                                                     \
        }                                                                                                                    \
    } while (0)

struct FakeFence
{
    bool mComplete;
};

static bool fakeFenceStatus(void*, Fence* pFence)
{
    return reinterpret_cast<FakeFence*>(pFence)->mComplete;
}

static Fence* fakeFence(FakeFence* pFence) { return reinterpret_cast<Fence*>(pFence); }

static GPURingBuffer makeRing(uint64_t capacity, uint32_t frameSlots)
{
    GPURingBuffer ring = {};
    ring.pBuffer = reinterpret_cast<Buffer*>(static_cast<uintptr_t>(0x1000));
    ring.mBufferAlignment = 16;
    ring.mMaxBufferSize = capacity;
    initGPURingBufferFrameState(&ring, frameSlots);
    return ring;
}

static void testSameFrameMultipleAllocations()
{
    GPURingBuffer ring = makeRing(1024, 4);
    CHECK(beginGPURingBufferFrame(&ring, 1) == GPU_RING_BUFFER_RESULT_OK);

    GPURingBufferOffset first = {};
    GPURingBufferOffset second = {};
    CHECK(tryGetGPURingBufferOffset(&ring, 32, 16, &first) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(tryGetGPURingBufferOffset(&ring, 32, 16, &second) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(first.mOffset == 0);
    CHECK(second.mOffset == 32);
    CHECK(first.mFrameSlot == second.mFrameSlot);
    CHECK(ring.mFrameSlots[first.mFrameSlot].mAllocationCount == 2);
    CHECK(ring.mFrameSlots[first.mFrameSlot].mWriteOffset == 64);

    // Calling begin again for the same frame must not consume another slot.
    CHECK(beginGPURingBufferFrame(&ring, 1) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(ring.mCurrentFrameSlot == first.mFrameSlot);
}

static void testCrossFrameWraparound()
{
    GPURingBuffer ring = makeRing(512, 4);
    setGPURingBufferFenceStatusCallback(&ring, fakeFenceStatus, NULL);

    FakeFence frame0Fence = { false };
    FakeFence frame1Fence = { false };

    CHECK(beginGPURingBufferFrame(&ring, 0, fakeFence(&frame0Fence)) == GPU_RING_BUFFER_RESULT_OK);
    GPURingBufferOffset frame0 = {};
    CHECK(tryGetGPURingBufferOffset(&ring, 256, 16, &frame0) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(frame0.mOffset == 0);

    CHECK(beginGPURingBufferFrame(&ring, 1, fakeFence(&frame1Fence)) == GPU_RING_BUFFER_RESULT_OK);
    GPURingBufferOffset frame1Tail = {};
    CHECK(tryGetGPURingBufferOffset(&ring, 256, 16, &frame1Tail) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(frame1Tail.mOffset == 256);
    CHECK(ring.mCurrentBufferOffset == 0);

    const uint64_t writeOffsetBefore = ring.mCurrentBufferOffset;
    GPURingBufferOffset wrapped = {};
    CHECK(tryGetGPURingBufferOffset(&ring, 64, 16, &wrapped) == GPU_RING_BUFFER_RESULT_WAITING_ON_FENCE);
    CHECK(ring.mCurrentBufferOffset == writeOffsetBefore);
    CHECK(ring.mFrameSlots[frame0.mFrameSlot].mRangeStart == 0);
    CHECK(ring.mFrameSlots[frame0.mFrameSlot].mRangeEnd == 256);
    CHECK(ring.mFrameSlots[ring.mCurrentFrameSlot].mAllocationCount == 1);

    // Once the previous frame's fence completes, the wrap reuses its bytes safely.
    frame0Fence.mComplete = true;
    CHECK(recycleGPURingBufferFrames(&ring) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(tryGetGPURingBufferOffset(&ring, 64, 16, &wrapped) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(wrapped.mOffset == 0);
    CHECK(ring.mFrameSlots[ring.mCurrentFrameSlot].mWrapped);
}

static void testFrameSlotExhaustionAndFenceReuse()
{
    GPURingBuffer ring = makeRing(2048, 2);
    setGPURingBufferFenceStatusCallback(&ring, fakeFenceStatus, NULL);

    FakeFence frame0Fence = { false };
    FakeFence frame1Fence = { false };

    CHECK(beginGPURingBufferFrame(&ring, 0, fakeFence(&frame0Fence)) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(beginGPURingBufferFrame(&ring, 1, fakeFence(&frame1Fence)) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(beginGPURingBufferFrame(&ring, 2, fakeFence(&frame1Fence)) == GPU_RING_BUFFER_RESULT_FRAME_SLOT_EXHAUSTED);

    frame0Fence.mComplete = true;
    CHECK(beginGPURingBufferFrame(&ring, 2, fakeFence(&frame1Fence)) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(ring.mCurrentFrameSlot == 0);
}

static void testExternalReferenceProtectsFrame()
{
    GPURingBuffer ring = makeRing(1024, 1);
    CHECK(beginGPURingBufferFrame(&ring, 0) == GPU_RING_BUFFER_RESULT_OK);

    GPURingBufferOffset offset = {};
    CHECK(tryGetGPURingBufferOffset(&ring, 64, 16, &offset) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(retainGPURingBufferOffset(&ring, &offset) == GPU_RING_BUFFER_RESULT_OK);
    endGPURingBufferFrame(&ring);

    CHECK(retireGPURingBufferFrame(&ring, offset.mFrameSlot, true) == GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED);
    CHECK(beginGPURingBufferFrame(&ring, 1) == GPU_RING_BUFFER_RESULT_EXTERNALLY_REFERENCED);
    CHECK(ring.mFrameSlots[offset.mFrameSlot].mInUse);

    CHECK(releaseGPURingBufferOffset(&ring, &offset) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(retireGPURingBufferFrame(&ring, offset.mFrameSlot, true) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(beginGPURingBufferFrame(&ring, 1) == GPU_RING_BUFFER_RESULT_OK);
    CHECK(retainGPURingBufferOffset(&ring, &offset) == GPU_RING_BUFFER_RESULT_INVALID_ARGUMENT);
}

static void testOutOfBoundsDetection()
{
    GPURingBuffer ring = makeRing(256, 2);
    CHECK(beginGPURingBufferFrame(&ring, 0) == GPU_RING_BUFFER_RESULT_OK);

    GPURingBufferOffset offset = {};
    const uint64_t writeOffsetBefore = ring.mCurrentBufferOffset;
    CHECK(tryGetGPURingBufferOffset(&ring, 512, 16, &offset) == GPU_RING_BUFFER_RESULT_TOO_SMALL);
    CHECK(ring.mCurrentBufferOffset == writeOffsetBefore);

    CHECK(tryGetGPURingBufferOffset(&ring, 1, 0xFFFFFFF0u, &offset) == GPU_RING_BUFFER_RESULT_TOO_SMALL);
    CHECK(ring.mCurrentBufferOffset == writeOffsetBefore);

    ring.mCurrentBufferOffset = ring.mMaxBufferSize + 1;
    CHECK(tryGetGPURingBufferOffset(&ring, 16, 16, &offset) == GPU_RING_BUFFER_RESULT_OUT_OF_BOUNDS);
    CHECK(ring.mCurrentBufferOffset == ring.mMaxBufferSize + 1);
}

static void testLegacyAllocationPath()
{
    GPURingBuffer ring = makeRing(256, 4);

    GPURingBufferOffset first = getGPURingBufferOffset(&ring, 128, 16);
    GPURingBufferOffset second = getGPURingBufferOffset(&ring, 128, 16);
    CHECK(first.pBuffer == ring.pBuffer);
    CHECK(first.mOffset == 0);
    CHECK(second.pBuffer == ring.pBuffer);
    CHECK(second.mOffset == 128);
    CHECK(ring.mCurrentBufferOffset == 0);
}

static void testValidationPerformance()
{
    GPURingBuffer ring = makeRing(65536, 4);
    CHECK(beginGPURingBufferFrame(&ring, 0) == GPU_RING_BUFFER_RESULT_OK);

    GPURingBufferOffset offset = {};
    for (uint32_t i = 0; i < 64; ++i)
    {
        CHECK(tryGetGPURingBufferOffset(&ring, 16, 16, &offset) == GPU_RING_BUFFER_RESULT_OK);
    }

    const auto start = std::chrono::high_resolution_clock::now();
    uint64_t   checksum = 0;
    for (uint32_t i = 0; i < 1000; ++i)
    {
        CHECK(tryGetGPURingBufferOffset(&ring, 16, 16, &offset) == GPU_RING_BUFFER_RESULT_OK);
        checksum += offset.mOffset;
    }
    const auto end = std::chrono::high_resolution_clock::now();

    const double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();
    std::printf("1000 allocation validation: %.6f ms (checksum=%llu)\n", elapsedMs, static_cast<unsigned long long>(checksum));
    CHECK(elapsedMs <= 0.2);
}

int main()
{
    testSameFrameMultipleAllocations();
    testCrossFrameWraparound();
    testFrameSlotExhaustionAndFenceReuse();
    testExternalReferenceProtectsFrame();
    testOutOfBoundsDetection();
    testLegacyAllocationPath();
    testValidationPerformance();

    if (gFailures != 0)
    {
        std::printf("%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }

    std::printf("All ring buffer frame tests passed\n");
    return EXIT_SUCCESS;
}
