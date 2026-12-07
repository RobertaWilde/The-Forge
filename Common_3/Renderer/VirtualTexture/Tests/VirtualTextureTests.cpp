#include "../../Interfaces/IVirtualTexture.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <thread>
#include <vector>

#define CHECK(condition)                                                                                                         \
    do                                                                                                                           \
    {                                                                                                                            \
        if (!(condition))                                                                                                        \
        {                                                                                                                        \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition);                                \
            std::exit(1);                                                                                                        \
        }                                                                                                                        \
    } while (0)

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define VT_TEST_INSTRUMENTED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define VT_TEST_INSTRUMENTED 1
#endif
#endif

static VirtualTextureDesc makeDesc()
{
    VirtualTextureDesc desc;
    desc.mVirtualPageCountX = 8;
    desc.mVirtualPageCountY = 8;
    desc.mPhysicalPageCount = 16;
    desc.mPageSize = 128;
    desc.mFallbackMipLevel = 5;
    return desc;
}

static void testUninitialized()
{
    VirtualTexture texture;
    VirtualTextureLookup lookup = texture.lookupPage(0);
    CHECK(lookup.mStatus == VT_SAMPLE_UNINITIALIZED);
    CHECK(!lookup.mResident);

    VirtualTextureSample sample = texture.sample(0.5f, 0.5f);
    CHECK(sample.mLookup.mStatus == VT_SAMPLE_UNINITIALIZED);
    CHECK(!sample.mRequestedPageLoad);
    CHECK(texture.getTotalPageFaultCount() == 0);

    VirtualTextureDesc invalid;
    invalid.mVirtualPageCountX = 1;
    invalid.mVirtualPageCountY = 1;
    invalid.mPhysicalPageCount = 0;
    invalid.mPageSize = 128;
    VirtualTexture invalidTexture;
    CHECK(!invalidTexture.initialize(invalid));
    CHECK(invalidTexture.lookupPage(0).mStatus == VT_SAMPLE_UNINITIALIZED);

    VirtualTexture* pApiTexture = initVirtualTexture(nullptr);
    CHECK(pApiTexture == nullptr);
    VirtualTextureSample nullSample = sampleVirtualTexture(nullptr, 0.5f, 0.5f);
    CHECK(nullSample.mLookup.mStatus == VT_SAMPLE_UNINITIALIZED);

    VirtualTextureDesc apiDesc = makeDesc();
    pApiTexture = initVirtualTexture(&apiDesc);
    CHECK(pApiTexture != nullptr);
    CHECK(lookupVirtualTexturePage(pApiTexture, 0).mStatus == VT_SAMPLE_FALLBACK_UNMAPPED);
    exitVirtualTexture(pApiTexture);
}

static void testPageFaultFallbackAndCommit()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    uint32_t virtualPage = 3u * texture.getVirtualPageCountX() + 4u;
    CHECK(texture.configureVirtualPage(virtualPage, 2, 5));

    VirtualTextureLookup miss = texture.lookupPage(virtualPage);
    CHECK(miss.mStatus == VT_SAMPLE_FALLBACK_UNMAPPED);
    CHECK(!miss.mResident);
    CHECK(miss.mFallbackMipLevel == 5);

    VirtualTextureSample firstSample = texture.sample(0.5625f, 0.4375f);
    CHECK(firstSample.mLookup.mStatus == VT_SAMPLE_FALLBACK_LOADING);
    CHECK(firstSample.mRequestedPageLoad);
    CHECK(firstSample.mPageFaultCount == 1);

    PageFaultRequest duplicate = texture.requestPage(virtualPage);
    CHECK(!duplicate.mNeedsLoad);
    CHECK(duplicate.mAlreadyInFlight);
    CHECK(texture.getPageFaultCount(virtualPage) == 1);

    uint32_t physicalPage = texture.acquirePhysicalPage();
    CHECK(physicalPage != VT_INVALID_PAGE_INDEX);
    CHECK(texture.commitPageLoad(virtualPage, physicalPage));

    VirtualTextureLookup resident = texture.lookupPage(virtualPage);
    CHECK(resident.mStatus == VT_SAMPLE_RESIDENT);
    CHECK(resident.mResident);
    CHECK(resident.mPhysicalPageIndex == physicalPage);
    CHECK(resident.mMipLevel == 2);
    CHECK(resident.mFallbackMipLevel == 5);

    VirtualTextureSample residentSample = texture.sample(0.5625f, 0.4375f);
    CHECK(residentSample.mLookup.mStatus == VT_SAMPLE_RESIDENT);
    CHECK(!residentSample.mRequestedPageLoad);
    CHECK(residentSample.mPageFaultCount == 1);
}

static void testAliasedPhysicalPage()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    const uint32_t virtualA = 1;
    const uint32_t virtualB = 17;
    const uint32_t physical = texture.acquirePhysicalPage();
    CHECK(physical != VT_INVALID_PAGE_INDEX);

    CHECK(texture.mapVirtualPage(virtualA, physical));
    CHECK(texture.mapVirtualPage(virtualB, physical));

    VirtualTextureLookup a = texture.lookupPage(virtualA);
    VirtualTextureLookup b = texture.lookupPage(virtualB);
    CHECK(a.mStatus == VT_SAMPLE_RESIDENT);
    CHECK(b.mStatus == VT_SAMPLE_RESIDENT);
    CHECK(a.mPhysicalPageIndex == physical);
    CHECK(b.mPhysicalPageIndex == physical);

    // Evicting one alias must not retire the shared physical slot.
    CHECK(texture.evictVirtualPage(virtualA));
    CHECK(texture.lookupPage(virtualA).mStatus == VT_SAMPLE_FALLBACK_EVICTED);
    CHECK(texture.lookupPage(virtualB).mStatus == VT_SAMPLE_RESIDENT);

    CHECK(texture.evictVirtualPage(virtualB));
    CHECK(texture.lookupPage(virtualB).mStatus == VT_SAMPLE_FALLBACK_EVICTED);
    CHECK(texture.getPhysicalPages()[physical].mReferenceCount.load() == 0);
    CHECK(texture.getPhysicalPages()[physical].mState.load() == VT_PHYSICAL_FREE);
}

static void testEvictionAndGenerationGuard()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    const uint32_t virtualPage = 9;
    const uint32_t physicalA = texture.acquirePhysicalPage();
    CHECK(texture.mapVirtualPage(virtualPage, physicalA));
    uint32_t generationA = texture.lookupPage(virtualPage).mPhysicalPageGeneration;

    CHECK(texture.evictVirtualPage(virtualPage));
    CHECK(texture.lookupPage(virtualPage).mStatus == VT_SAMPLE_FALLBACK_EVICTED);

    VirtualTextureSample fault = texture.sample(1.5f / 8.0f, 1.5f / 8.0f);
    CHECK(fault.mLookup.mStatus == VT_SAMPLE_FALLBACK_LOADING);
    CHECK(texture.getPageFaultCount(virtualPage) == 1);

    // Reusing the freed physical slot changes its generation. A table entry
    // from the old mapping can no longer validate against the new contents.
    CHECK(texture.mapVirtualPage(virtualPage, physicalA));
    uint32_t generationB = texture.lookupPage(virtualPage).mPhysicalPageGeneration;
    CHECK(generationA != generationB);

    CHECK(texture.evictPhysicalPage(physicalA));
    CHECK(texture.lookupPage(virtualPage).mStatus == VT_SAMPLE_FALLBACK_EVICTED);
}

static void testConcurrentSamplingAndUpdates()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    const uint32_t virtualPage = 0;
    const uint32_t otherVirtualPage = 32;
    const uint32_t physicalPage = texture.acquirePhysicalPage();
    CHECK(physicalPage != VT_INVALID_PAGE_INDEX);
    CHECK(texture.mapVirtualPage(otherVirtualPage, physicalPage));

    std::atomic<bool> stop(false);
    std::atomic<uint64_t> samples(0);
    std::atomic<uint64_t> torn(0);
    std::vector<std::thread> readers;

    for (uint32_t threadIndex = 0; threadIndex < 2; ++threadIndex)
    {
        readers.emplace_back([&, threadIndex]() {
            uint32_t iteration = threadIndex;
            while (!stop.load(std::memory_order_relaxed))
            {
                const VirtualTextureSample sample = texture.sample(0.01f, 0.01f);
                const VirtualTextureLookup& lookup = sample.mLookup;
                CHECK(lookup.mStatus == VT_SAMPLE_UNINITIALIZED || lookup.mStatus == VT_SAMPLE_RESIDENT ||
                      lookup.mStatus == VT_SAMPLE_FALLBACK_UNMAPPED || lookup.mStatus == VT_SAMPLE_FALLBACK_LOADING ||
                      lookup.mStatus == VT_SAMPLE_FALLBACK_EVICTED);
                if (lookup.mResident)
                {
                    if (lookup.mPhysicalPageIndex >= texture.getPhysicalPageCount())
                    {
                        torn.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                samples.fetch_add(1, std::memory_order_relaxed);
                (void)iteration;
            }
        });
    }

    for (uint32_t iteration = 0; iteration < 20000; ++iteration)
    {
        texture.mapVirtualPage(virtualPage, physicalPage);
        texture.evictVirtualPage(virtualPage);
    }
    stop.store(true);
    for (std::thread& reader : readers)
        reader.join();

    CHECK(torn.load() == 0);
    CHECK(samples.load() > 0);
}

static void testDuplicatePageRequestRace()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    const uint32_t virtualPage = 20;
    std::atomic<uint32_t> winners(0);
    std::atomic<uint32_t> inFlight(0);
    std::atomic<bool> start(false);
    std::vector<std::thread> requesters;

    for (uint32_t i = 0; i < 8; ++i)
    {
        requesters.emplace_back([&]() {
            while (!start.load(std::memory_order_acquire))
            {
            }
            PageFaultRequest request = texture.requestPage(virtualPage);
            if (request.mNeedsLoad)
                winners.fetch_add(1, std::memory_order_relaxed);
            if (request.mAlreadyInFlight)
                inFlight.fetch_add(1, std::memory_order_relaxed);
        });
    }
    start.store(true, std::memory_order_release);
    for (std::thread& requester : requesters)
        requester.join();

    CHECK(winners.load() == 1);
    CHECK(inFlight.load() == 7);
    CHECK(texture.getPageFaultCount(virtualPage) == 1);
    CHECK(texture.lookupPage(virtualPage).mStatus == VT_SAMPLE_FALLBACK_LOADING);
}

static void testPageTableSnapshot()
{
    VirtualTexture texture;
    CHECK(texture.initialize(makeDesc()));

    const uint32_t physicalA = texture.acquirePhysicalPage();
    const uint32_t physicalB = texture.acquirePhysicalPage();
    CHECK(texture.mapVirtualPage(0, physicalA));
    CHECK(texture.mapVirtualPage(1, physicalB));
    CHECK(texture.mapVirtualPage(2, physicalA));

    std::vector<uint64_t> snapshot(texture.getVirtualPageCount());
    const uint32_t copied = texture.snapshotPageTable(snapshot.data(), uint32_t(snapshot.size()));
    CHECK(copied == texture.getVirtualPageCount());

    for (uint32_t i = 0; i < 3; ++i)
    {
        const uint32_t state = uint32_t(snapshot[i] & 0xFu);
        const uint32_t physical = uint32_t((snapshot[i] >> 4u) & 0x0FFFFFFFu);
        CHECK(state == VT_PAGE_RESIDENT);
        CHECK(physical == (i == 1 ? physicalB : physicalA));
    }
}

static void runLookupBenchmark(double* pDirectMs, double* pApiMs)
{
    VirtualTexture texture;
    VirtualTextureDesc desc;
    desc.mVirtualPageCountX = 64;
    desc.mVirtualPageCountY = 16;
    desc.mPhysicalPageCount = 1024;
    desc.mPageSize = 128;
    desc.mFallbackMipLevel = 7;
    CHECK(texture.initialize(desc));

    for (uint32_t i = 0; i < texture.getVirtualPageCount(); ++i)
        CHECK(texture.mapVirtualPage(i, i));

    const uint32_t queryCount = 1000000;
    volatile uint32_t sink = 0;

    for (uint32_t i = 0; i < queryCount; ++i)
        sink ^= texture.lookupPage(i).mPhysicalPageIndex;

    double bestMs = 1.0e9;
    for (uint32_t pass = 0; pass < 7; ++pass)
    {
        const auto start = std::chrono::high_resolution_clock::now();
        for (uint32_t i = 0; i < queryCount; ++i)
            sink ^= texture.lookupPage(i).mPhysicalPageIndex;
        const auto end = std::chrono::high_resolution_clock::now();
        const double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();
        bestMs = std::min(bestMs, elapsedMs);
    }

    double bestApiMs = 1.0e9;
    for (uint32_t pass = 0; pass < 7; ++pass)
    {
        const auto start = std::chrono::high_resolution_clock::now();
        for (uint32_t i = 0; i < queryCount; ++i)
            sink ^= lookupVirtualTexturePage(&texture, i).mPhysicalPageIndex;
        const auto end = std::chrono::high_resolution_clock::now();
        const double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();
        bestApiMs = std::min(bestApiMs, elapsedMs);
    }

    (void)sink;
    *pDirectMs = bestMs;
    *pApiMs = bestApiMs;
}

int main()
{
    testUninitialized();
    testPageFaultFallbackAndCommit();
    testAliasedPhysicalPage();
    testEvictionAndGenerationGuard();
    testConcurrentSamplingAndUpdates();
    testDuplicatePageRequestRace();
    testPageTableSnapshot();

    double directLookupMs = 0.0;
    double apiLookupMs = 0.0;
    runLookupBenchmark(&directLookupMs, &apiLookupMs);
#if defined(VT_TEST_INSTRUMENTED)
    std::printf("1,000,000 page-table lookups: direct %.3f ms, API %.3f ms (performance gate skipped under sanitizers)\n",
                directLookupMs, apiLookupMs);
#else
    std::printf("1,000,000 page-table lookups: direct %.3f ms, API %.3f ms (limit 5.000 ms)\n", directLookupMs, apiLookupMs);
    CHECK(directLookupMs <= 5.0);
    CHECK(apiLookupMs <= 5.0);
#endif

    std::printf("VirtualTexture tests passed\n");
    return 0;
}

