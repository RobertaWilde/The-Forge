#include "../Interfaces/IVirtualTexture.h"

#include <cmath>
#include <new>

namespace
{
const uint32_t VT_STATE_MASK = 0xFu;
const uint32_t VT_PHYSICAL_SHIFT = 4u;
const uint32_t VT_PHYSICAL_BITS = 28u;
const uint32_t VT_PHYSICAL_MASK = (1u << VT_PHYSICAL_BITS) - 1u;
const uint32_t VT_GENERATION_SHIFT = 32u;

inline uint64_t packPageTableEntry(uint32_t state, uint32_t physicalPageIndex, uint32_t generation)
{
    return uint64_t(state & VT_STATE_MASK) | (uint64_t(physicalPageIndex & VT_PHYSICAL_MASK) << VT_PHYSICAL_SHIFT) |
           (uint64_t(generation) << VT_GENERATION_SHIFT);
}

inline uint32_t entryState(uint64_t packed) { return uint32_t(packed & VT_STATE_MASK); }
inline uint32_t entryPhysical(uint64_t packed) { return uint32_t((packed >> VT_PHYSICAL_SHIFT) & VT_PHYSICAL_MASK); }
inline uint32_t entryGeneration(uint64_t packed) { return uint32_t(packed >> VT_GENERATION_SHIFT); }

inline float clampUV(float value) { return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value); }
} // namespace

PageTableEntry::PageTableEntry(): mPacked(packPageTableEntry(VT_PAGE_UNMAPPED, VT_INVALID_PAGE_INDEX, 0)) {}

VirtualPage::VirtualPage():
    mPageX(0), mPageY(0), mSourceMipLevel(0), mFallbackMipLevel(0), mState(VT_PAGE_UNMAPPED),
    mPhysicalPageIndex(VT_INVALID_PAGE_INDEX)
{
}

PhysicalPage::PhysicalPage():
    mReferenceCount(0), mGeneration(0), mState(VT_PHYSICAL_FREE), mLastUseTick(0)
{
}

PageFaultCounter::PageFaultCounter(): mPageFaultCount(0), mLastFaultTick(0) {}

VirtualTexture::VirtualTexture():
    mDesc(), mVirtualPageCount(0), mInitialized(false), mTotalPageFaults(0), mPhysicalCursor(0), mUseTick(0),
    mWriterLock(false)
{
}

VirtualTexture::~VirtualTexture() { shutdown(); }

void VirtualTexture::lockWriter()
{
    while (mWriterLock.exchange(true, std::memory_order_acquire))
    {
    }
}

void VirtualTexture::unlockWriter() { mWriterLock.store(false, std::memory_order_release); }

bool VirtualTexture::initialize(const VirtualTextureDesc& desc)
{
    if (isInitialized())
        return false;

    if (desc.mVirtualPageCountX == 0 || desc.mVirtualPageCountY == 0 || desc.mPhysicalPageCount == 0 ||
        desc.mPhysicalPageCount > VT_PHYSICAL_MASK || desc.mPageSize == 0)
        return false;

    const uint64_t virtualPageCount = uint64_t(desc.mVirtualPageCountX) * uint64_t(desc.mVirtualPageCountY);
    if (virtualPageCount == 0 || virtualPageCount > uint64_t(VT_INVALID_PAGE_INDEX))
        return false;

    VirtualPage*      virtualPages = new (std::nothrow) VirtualPage[size_t(virtualPageCount)];
    PhysicalPage*     physicalPages = new (std::nothrow) PhysicalPage[desc.mPhysicalPageCount];
    PageTableEntry*   pageTable = new (std::nothrow) PageTableEntry[size_t(virtualPageCount)];
    PageFaultCounter* faultCounters = new (std::nothrow) PageFaultCounter[size_t(virtualPageCount)];

    if (!virtualPages || !physicalPages || !pageTable || !faultCounters)
    {
        delete[] virtualPages;
        delete[] physicalPages;
        delete[] pageTable;
        delete[] faultCounters;
        return false;
    }

    mpVirtualPages.reset(virtualPages);
    mpPhysicalPages.reset(physicalPages);
    mpPageTable.reset(pageTable);
    mpPageFaultCounters.reset(faultCounters);

    mDesc = desc;
    mVirtualPageCount = uint32_t(virtualPageCount);
    mTotalPageFaults.store(0, std::memory_order_relaxed);
    mPhysicalCursor.store(0, std::memory_order_relaxed);
    mUseTick.store(0, std::memory_order_relaxed);

    const uint32_t pageCountX = desc.mVirtualPageCountX;
    for (uint32_t i = 0; i < mVirtualPageCount; ++i)
    {
        mpVirtualPages[i].mPageX = i % pageCountX;
        mpVirtualPages[i].mPageY = i / pageCountX;
        mpVirtualPages[i].mSourceMipLevel.store(0, std::memory_order_relaxed);
        mpVirtualPages[i].mFallbackMipLevel.store(desc.mFallbackMipLevel, std::memory_order_relaxed);
        mpVirtualPages[i].mState.store(VT_PAGE_UNMAPPED, std::memory_order_relaxed);
        mpVirtualPages[i].mPhysicalPageIndex.store(VT_INVALID_PAGE_INDEX, std::memory_order_relaxed);
        mpPageTable[i].mPacked.store(packPageTableEntry(VT_PAGE_UNMAPPED, VT_INVALID_PAGE_INDEX, 0),
                                     std::memory_order_relaxed);
        mpPageFaultCounters[i].mPageFaultCount.store(0, std::memory_order_relaxed);
        mpPageFaultCounters[i].mLastFaultTick.store(0, std::memory_order_relaxed);
    }

    // Publish the fully initialized tables only after every element is ready.
    mInitialized.store(true, std::memory_order_release);
    return true;
}

void VirtualTexture::shutdown()
{
    mInitialized.store(false, std::memory_order_release);
    mpPageFaultCounters.reset();
    mpPageTable.reset();
    mpPhysicalPages.reset();
    mpVirtualPages.reset();
    mVirtualPageCount = 0;
    mDesc = VirtualTextureDesc();
}

bool VirtualTexture::configureVirtualPage(uint32_t virtualPageIndex, uint32_t sourceMipLevel, uint32_t fallbackMipLevel)
{
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount)
        return false;

    VirtualPage& page = mpVirtualPages[virtualPageIndex];
    page.mSourceMipLevel.store(sourceMipLevel, std::memory_order_relaxed);
    page.mFallbackMipLevel.store(fallbackMipLevel, std::memory_order_relaxed);
    return true;
}

uint32_t VirtualTexture::virtualPageIndexFromUV(float u, float v, bool* pInBounds) const
{
    *pInBounds = false;
    if (!(u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f))
        return VT_INVALID_PAGE_INDEX;

    const uint32_t pageX = uint32_t(clampUV(u) * float(mDesc.mVirtualPageCountX));
    const uint32_t pageY = uint32_t(clampUV(v) * float(mDesc.mVirtualPageCountY));
    const uint32_t x = pageX < mDesc.mVirtualPageCountX ? pageX : mDesc.mVirtualPageCountX - 1u;
    const uint32_t y = pageY < mDesc.mVirtualPageCountY ? pageY : mDesc.mVirtualPageCountY - 1u;
    *pInBounds = true;
    return y * mDesc.mVirtualPageCountX + x;
}

VirtualTextureLookup VirtualTexture::makeFallbackLookup(uint32_t virtualPageIndex, VirtualTextureSampleStatus status, float u,
                                                        float v) const
{
    VirtualTextureLookup result;
    result.mStatus = status;
    result.mVirtualPageIndex = virtualPageIndex;
    result.mFallbackU = clampUV(u);
    result.mFallbackV = clampUV(v);
    if (virtualPageIndex != VT_INVALID_PAGE_INDEX && virtualPageIndex < mVirtualPageCount)
        result.mFallbackMipLevel = mpVirtualPages[virtualPageIndex].mFallbackMipLevel.load(std::memory_order_relaxed);
    return result;
}

VirtualTextureLookup VirtualTexture::lookupPage(uint32_t virtualPageIndex) const
{
    if (!isInitialized())
        return VirtualTextureLookup();
    if (virtualPageIndex >= mVirtualPageCount)
        return makeFallbackLookup(virtualPageIndex, VT_SAMPLE_INVALID_PAGE, 0.0f, 0.0f);

    // This is the page-table read every shader/CPU sample must perform. A
    // single acquire load gives a coherent (state, physical page, generation)
    // tuple, even while the streamer replaces the entry.
    const uint64_t packed = mpPageTable[virtualPageIndex].mPacked.load(std::memory_order_acquire);
    const uint32_t state = entryState(packed);
    const VirtualPage& page = mpVirtualPages[virtualPageIndex];

    VirtualTextureLookup result;
    result.mVirtualPageIndex = virtualPageIndex;
    result.mMipLevel = page.mSourceMipLevel.load(std::memory_order_relaxed);
    result.mFallbackMipLevel = page.mFallbackMipLevel.load(std::memory_order_relaxed);

    if (state == VT_PAGE_LOADING)
    {
        result.mStatus = VT_SAMPLE_FALLBACK_LOADING;
        return result;
    }
    if (state == VT_PAGE_EVICTED)
    {
        result.mStatus = VT_SAMPLE_FALLBACK_EVICTED;
        return result;
    }
    if (state != VT_PAGE_RESIDENT)
    {
        result.mStatus = VT_SAMPLE_FALLBACK_UNMAPPED;
        return result;
    }

    const uint32_t physicalPageIndex = entryPhysical(packed);
    const uint32_t entryGen = entryGeneration(packed);
    if (physicalPageIndex >= mDesc.mPhysicalPageCount)
    {
        result.mStatus = VT_SAMPLE_FALLBACK_EVICTED;
        return result;
    }

    const PhysicalPage& physicalPage = mpPhysicalPages[physicalPageIndex];
    const uint32_t physicalState = physicalPage.mState.load(std::memory_order_acquire);
    const uint32_t physicalGen = physicalPage.mGeneration.load(std::memory_order_acquire);
    if (physicalState != VT_PHYSICAL_RESIDENT || physicalGen != entryGen)
    {
        // An old reader raced a page retirement. The slot was recycled, so
        // serving its new contents would be a torn mapping.
        result.mStatus = VT_SAMPLE_FALLBACK_EVICTED;
        return result;
    }

    result.mStatus = VT_SAMPLE_RESIDENT;
    result.mPhysicalPageIndex = physicalPageIndex;
    result.mPhysicalPageGeneration = physicalGen;
    result.mResident = true;
    return result;
}

VirtualTextureLookup VirtualTexture::lookupUV(float u, float v) const
{
    if (!isInitialized())
        return VirtualTextureLookup();
    bool inBounds = false;
    const uint32_t index = virtualPageIndexFromUV(u, v, &inBounds);
    if (!inBounds)
        return makeFallbackLookup(VT_INVALID_PAGE_INDEX, VT_SAMPLE_INVALID_PAGE, u, v);

    VirtualTextureLookup result = lookupPage(index);
    fillSampleCoordinates(result, index, u, v);
    return result;
}

void VirtualTexture::fillSampleCoordinates(VirtualTextureLookup& result, uint32_t virtualPageIndex, float u, float v) const
{
    result.mFallbackU = clampUV(u);
    result.mFallbackV = clampUV(v);

    const float localU =
        clampUV(u) * float(mDesc.mVirtualPageCountX) - float(mpVirtualPages[virtualPageIndex].mPageX);
    const float localV =
        clampUV(v) * float(mDesc.mVirtualPageCountY) - float(mpVirtualPages[virtualPageIndex].mPageY);
    result.mPhysicalU = localU < 1.0f ? localU : 0.99999994f;
    result.mPhysicalV = localV < 1.0f ? localV : 0.99999994f;
}

PageFaultRequest VirtualTexture::requestPage(uint32_t virtualPageIndex)
{
    PageFaultRequest request;
    request.mVirtualPageIndex = virtualPageIndex;
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount)
        return request;

    uint64_t expected = mpPageTable[virtualPageIndex].mPacked.load(std::memory_order_acquire);
    for (;;)
    {
        const uint32_t state = entryState(expected);
        if (state == VT_PAGE_RESIDENT)
        {
            request.mLookup = lookupPage(virtualPageIndex);
            return request;
        }
        if (state == VT_PAGE_LOADING)
        {
            request.mAlreadyInFlight = true;
            request.mLookup = lookupPage(virtualPageIndex);
            return request;
        }

        const uint32_t nextGeneration = entryGeneration(expected) + 1u;
        const uint64_t desired = packPageTableEntry(VT_PAGE_LOADING, VT_INVALID_PAGE_INDEX, nextGeneration);
        if (mpPageTable[virtualPageIndex].mPacked.compare_exchange_weak(expected, desired, std::memory_order_acq_rel,
                                                                     std::memory_order_acquire))
        {
            const uint64_t tick = mUseTick.fetch_add(1, std::memory_order_relaxed) + 1;
            request.mNeedsLoad = true;
            request.mPageFaultCount =
                mpPageFaultCounters[virtualPageIndex].mPageFaultCount.fetch_add(1, std::memory_order_relaxed) + 1;
            mpPageFaultCounters[virtualPageIndex].mLastFaultTick.store(tick, std::memory_order_relaxed);
            mTotalPageFaults.fetch_add(1, std::memory_order_relaxed);
            mpVirtualPages[virtualPageIndex].mState.store(VT_PAGE_LOADING, std::memory_order_release);
            mpVirtualPages[virtualPageIndex].mPhysicalPageIndex.store(VT_INVALID_PAGE_INDEX, std::memory_order_relaxed);
            request.mFallbackMipLevel =
                mpVirtualPages[virtualPageIndex].mFallbackMipLevel.load(std::memory_order_relaxed);
            request.mLookup = lookupPage(virtualPageIndex);
            return request;
        }
        // CAS failure reloads expected. Another streamer request may have won
        // the LOADING transition; report that instead of issuing duplicate IO.
    }
}

bool VirtualTexture::abortPageLoad(uint32_t virtualPageIndex)
{
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount)
        return false;

    uint64_t expected = mpPageTable[virtualPageIndex].mPacked.load(std::memory_order_acquire);
    for (;;)
    {
        if (entryState(expected) != VT_PAGE_LOADING)
            return false;
        const uint64_t desired = packPageTableEntry(VT_PAGE_EVICTED, VT_INVALID_PAGE_INDEX, entryGeneration(expected) + 1u);
        if (mpPageTable[virtualPageIndex].mPacked.compare_exchange_weak(expected, desired, std::memory_order_acq_rel,
                                                                     std::memory_order_acquire))
        {
            mpVirtualPages[virtualPageIndex].mState.store(VT_PAGE_EVICTED, std::memory_order_release);
            return true;
        }
    }
}

VirtualTextureSample VirtualTexture::sample(float u, float v)
{
    VirtualTextureSample result;
    if (!isInitialized())
    {
        result.mLookup = VirtualTextureLookup();
        return result;
    }

    bool inBounds = false;
    const uint32_t virtualPageIndex = virtualPageIndexFromUV(u, v, &inBounds);
    if (!inBounds)
    {
        result.mLookup = makeFallbackLookup(VT_INVALID_PAGE_INDEX, VT_SAMPLE_INVALID_PAGE, u, v);
        return result;
    }

    // Mandatory table lookup before any sample fetch.
    result.mLookup = lookupPage(virtualPageIndex);
    fillSampleCoordinates(result.mLookup, virtualPageIndex, u, v);
    if (result.mLookup.mResident)
    {
        result.mPageFaultCount = getPageFaultCount(virtualPageIndex);
        return result;
    }
    if (result.mLookup.mStatus == VT_SAMPLE_FALLBACK_LOADING)
    {
        result.mLoadAlreadyInFlight = true;
        result.mPageFaultCount = getPageFaultCount(virtualPageIndex);
        return result;
    }

    PageFaultRequest request = requestPage(virtualPageIndex);
    result.mRequestedPageLoad = request.mNeedsLoad;
    result.mLoadAlreadyInFlight = request.mAlreadyInFlight;
    result.mPageFaultCount = request.mPageFaultCount;
    result.mLookup = request.mLookup;
    fillSampleCoordinates(result.mLookup, virtualPageIndex, u, v);
    return result;
}

uint32_t VirtualTexture::acquirePhysicalPage()
{
    if (!isInitialized())
        return VT_INVALID_PAGE_INDEX;

    lockWriter();
    const uint32_t count = mDesc.mPhysicalPageCount;
    const uint32_t start = mPhysicalCursor.fetch_add(1, std::memory_order_relaxed) % count;
    uint32_t selected = VT_INVALID_PAGE_INDEX;

    for (uint32_t offset = 0; offset < count; ++offset)
    {
        const uint32_t index = (start + offset) % count;
        PhysicalPage& page = mpPhysicalPages[index];
        const uint32_t state = page.mState.load(std::memory_order_acquire);
        const uint32_t refs = page.mReferenceCount.load(std::memory_order_acquire);
        if (state == VT_PHYSICAL_FREE || (state == VT_PHYSICAL_RESIDENT && refs == 0))
        {
            selected = index;
            break;
        }
    }

    if (selected != VT_INVALID_PAGE_INDEX)
    {
        PhysicalPage& page = mpPhysicalPages[selected];
        const uint32_t generation = page.mGeneration.fetch_add(1, std::memory_order_acq_rel) + 1u;
        page.mReferenceCount.store(0, std::memory_order_relaxed);
        page.mLastUseTick.store(mUseTick.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        page.mState.store(VT_PHYSICAL_RESERVED, std::memory_order_release);
        (void)generation;
    }

    unlockWriter();
    return selected;
}

void VirtualTexture::releasePhysicalReference(uint32_t physicalPageIndex)
{
    if (physicalPageIndex >= mDesc.mPhysicalPageCount)
        return;

    PhysicalPage& page = mpPhysicalPages[physicalPageIndex];
    const uint32_t previous = page.mReferenceCount.fetch_sub(1, std::memory_order_acq_rel);
    if (previous == 1)
    {
        // Bump first, then mark free. A stale table reader that still holds
        // the old entry will fail the generation comparison.
        page.mGeneration.fetch_add(1, std::memory_order_acq_rel);
        page.mState.store(VT_PHYSICAL_FREE, std::memory_order_release);
    }
}

bool VirtualTexture::releasePhysicalPage(uint32_t physicalPageIndex)
{
    if (!isInitialized() || physicalPageIndex >= mDesc.mPhysicalPageCount)
        return false;

    lockWriter();
    PhysicalPage& page = mpPhysicalPages[physicalPageIndex];
    const uint32_t refs = page.mReferenceCount.load(std::memory_order_acquire);
    bool released = false;
    if (refs == 0)
    {
        page.mGeneration.fetch_add(1, std::memory_order_acq_rel);
        page.mState.store(VT_PHYSICAL_FREE, std::memory_order_release);
        released = true;
    }
    unlockWriter();
    return released;
}

bool VirtualTexture::mapVirtualPage(uint32_t virtualPageIndex, uint32_t physicalPageIndex)
{
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount || physicalPageIndex >= mDesc.mPhysicalPageCount)
        return false;

    lockWriter();
    PhysicalPage& physicalPage = mpPhysicalPages[physicalPageIndex];
    uint32_t physicalState = physicalPage.mState.load(std::memory_order_acquire);
    if (physicalState == VT_PHYSICAL_FREE)
    {
        physicalPage.mReferenceCount.store(0, std::memory_order_relaxed);
        physicalPage.mGeneration.fetch_add(1, std::memory_order_acq_rel);
        physicalPage.mState.store(VT_PHYSICAL_RESIDENT, std::memory_order_release);
        physicalState = VT_PHYSICAL_RESIDENT;
    }
    else if (physicalState == VT_PHYSICAL_RESERVED)
    {
        physicalPage.mState.store(VT_PHYSICAL_RESIDENT, std::memory_order_release);
        physicalState = VT_PHYSICAL_RESIDENT;
    }
    if (physicalState != VT_PHYSICAL_RESIDENT)
    {
        unlockWriter();
        return false;
    }

    const uint64_t oldPacked = mpPageTable[virtualPageIndex].mPacked.load(std::memory_order_acquire);
    const bool oldResident = entryState(oldPacked) == VT_PAGE_RESIDENT;
    const uint32_t oldPhysical = entryPhysical(oldPacked);
    const uint32_t generation = physicalPage.mGeneration.load(std::memory_order_acquire);

    if (!oldResident || oldPhysical != physicalPageIndex)
        physicalPage.mReferenceCount.fetch_add(1, std::memory_order_acq_rel);
    physicalPage.mLastUseTick.store(mUseTick.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);

    // The one and only publication point. State, slot and generation become
    // visible together; readers never observe half of a remap.
    mpPageTable[virtualPageIndex].mPacked.store(packPageTableEntry(VT_PAGE_RESIDENT, physicalPageIndex, generation),
                                               std::memory_order_release);
    mpVirtualPages[virtualPageIndex].mState.store(VT_PAGE_RESIDENT, std::memory_order_release);
    mpVirtualPages[virtualPageIndex].mPhysicalPageIndex.store(physicalPageIndex, std::memory_order_relaxed);

    if (oldResident && oldPhysical != physicalPageIndex)
        releasePhysicalReference(oldPhysical);

    unlockWriter();
    return true;
}

bool VirtualTexture::commitPageLoad(uint32_t virtualPageIndex, uint32_t physicalPageIndex)
{
    return mapVirtualPage(virtualPageIndex, physicalPageIndex);
}

bool VirtualTexture::unmapVirtualPage(uint32_t virtualPageIndex)
{
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount)
        return false;

    lockWriter();
    const uint64_t oldPacked = mpPageTable[virtualPageIndex].mPacked.load(std::memory_order_acquire);
    const bool wasResident = entryState(oldPacked) == VT_PAGE_RESIDENT;
    const uint32_t oldPhysical = entryPhysical(oldPacked);
    const uint64_t evictedPacked =
        packPageTableEntry(VT_PAGE_EVICTED, oldPhysical, entryGeneration(oldPacked) + 1u);
    mpPageTable[virtualPageIndex].mPacked.store(evictedPacked, std::memory_order_release);
    mpVirtualPages[virtualPageIndex].mState.store(VT_PAGE_EVICTED, std::memory_order_release);
    mpVirtualPages[virtualPageIndex].mPhysicalPageIndex.store(VT_INVALID_PAGE_INDEX, std::memory_order_relaxed);
    if (wasResident)
        releasePhysicalReference(oldPhysical);
    unlockWriter();
    return wasResident;
}

bool VirtualTexture::evictVirtualPage(uint32_t virtualPageIndex) { return unmapVirtualPage(virtualPageIndex); }

bool VirtualTexture::evictPhysicalPage(uint32_t physicalPageIndex)
{
    if (!isInitialized() || physicalPageIndex >= mDesc.mPhysicalPageCount)
        return false;

    lockWriter();
    uint32_t evictedCount = 0;
    for (uint32_t i = 0; i < mVirtualPageCount; ++i)
    {
        const uint64_t packed = mpPageTable[i].mPacked.load(std::memory_order_acquire);
        if (entryState(packed) == VT_PAGE_RESIDENT && entryPhysical(packed) == physicalPageIndex)
        {
            mpPageTable[i].mPacked.store(packPageTableEntry(VT_PAGE_EVICTED, physicalPageIndex, entryGeneration(packed) + 1u),
                                         std::memory_order_release);
            mpVirtualPages[i].mState.store(VT_PAGE_EVICTED, std::memory_order_release);
            mpVirtualPages[i].mPhysicalPageIndex.store(VT_INVALID_PAGE_INDEX, std::memory_order_relaxed);
            releasePhysicalReference(physicalPageIndex);
            ++evictedCount;
        }
    }

    PhysicalPage& page = mpPhysicalPages[physicalPageIndex];
    // Aliases can survive as resident slots with zero live mappings, but
    // evictPhysicalPage() retires the slot regardless.
    if (page.mReferenceCount.load(std::memory_order_acquire) == 0)
    {
        page.mGeneration.fetch_add(1, std::memory_order_acq_rel);
        page.mState.store(VT_PHYSICAL_FREE, std::memory_order_release);
    }

    unlockWriter();
    return evictedCount > 0;
}

uint64_t VirtualTexture::getPageFaultCount(uint32_t virtualPageIndex) const
{
    if (!isInitialized() || virtualPageIndex >= mVirtualPageCount)
        return 0;
    return mpPageFaultCounters[virtualPageIndex].mPageFaultCount.load(std::memory_order_relaxed);
}

VirtualTextureStats VirtualTexture::getStats() const
{
    VirtualTextureStats stats;
    if (!isInitialized())
        return stats;

    stats.mVirtualPageCount = mVirtualPageCount;
    stats.mPhysicalPageCount = mDesc.mPhysicalPageCount;
    stats.mTotalPageFaults = getTotalPageFaultCount();
    for (uint32_t i = 0; i < mVirtualPageCount; ++i)
    {
        const uint32_t state = entryState(mpPageTable[i].mPacked.load(std::memory_order_acquire));
        if (state == VT_PAGE_RESIDENT)
            ++stats.mResidentPageCount;
        else if (state == VT_PAGE_LOADING)
            ++stats.mLoadingPageCount;
        else if (state == VT_PAGE_EVICTED)
            ++stats.mEvictedPageCount;
    }
    return stats;
}

uint32_t VirtualTexture::snapshotPageTable(uint64_t* pPackedEntries, uint32_t capacity)
{
    if (!isInitialized() || !pPackedEntries || capacity == 0)
        return 0;

    lockWriter();
    const uint32_t count = mVirtualPageCount < capacity ? mVirtualPageCount : capacity;
    for (uint32_t i = 0; i < count; ++i)
        pPackedEntries[i] = mpPageTable[i].mPacked.load(std::memory_order_acquire);
    unlockWriter();
    return count;
}

VirtualTexture* initVirtualTexture(const VirtualTextureDesc* pDesc)
{
    if (!pDesc)
        return nullptr;
    VirtualTexture* pTexture = new (std::nothrow) VirtualTexture();
    if (!pTexture)
        return nullptr;
    if (!pTexture->initialize(*pDesc))
    {
        delete pTexture;
        return nullptr;
    }
    return pTexture;
}

void exitVirtualTexture(VirtualTexture* pTexture) { delete pTexture; }

VirtualTextureLookup lookupVirtualTexturePage(const VirtualTexture* pTexture, uint32_t virtualPageIndex)
{
    if (!pTexture)
        return VirtualTextureLookup();
    return pTexture->lookupPage(virtualPageIndex);
}

VirtualTextureSample sampleVirtualTexture(VirtualTexture* pTexture, float u, float v)
{
    if (!pTexture)
    {
        VirtualTextureSample sample;
        sample.mLookup = VirtualTextureLookup();
        return sample;
    }
    return pTexture->sample(u, v);
}
