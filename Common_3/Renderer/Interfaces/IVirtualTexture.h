#pragma once

#include "../../Application/Config.h"

#include <atomic>
#include <cstdint>
#include <memory>

// Sparse terrain textures need two things that are too easy to get wrong:
// a stable indirection table that shading can query every sample, and a
// streaming path that can make progress while the table changes.
//
// Page table entries are published with one 64-bit atomic store. Readers
// never take the writer lock. A physical page is only recycled after its
// reference count reaches zero, and its generation is bumped before reuse.
// A reader that races with reuse therefore either sees the old complete
// mapping or detects a generation mismatch and uses the fallback.

enum VirtualTexturePageState : uint32_t
{
    VT_PAGE_UNMAPPED = 0,
    VT_PAGE_LOADING = 1,
    VT_PAGE_RESIDENT = 2,
    VT_PAGE_EVICTED = 3,
};

enum VirtualTextureSampleStatus : uint32_t
{
    VT_SAMPLE_UNINITIALIZED = 0,
    VT_SAMPLE_RESIDENT = 1,
    VT_SAMPLE_FALLBACK_UNMAPPED = 2,
    VT_SAMPLE_FALLBACK_LOADING = 3,
    VT_SAMPLE_FALLBACK_EVICTED = 4,
    VT_SAMPLE_INVALID_PAGE = 5,
};

enum PhysicalTexturePageState : uint32_t
{
    VT_PHYSICAL_FREE = 0,
    VT_PHYSICAL_RESIDENT = 1,
    // A streamer reserved the slot but has not uploaded/published it yet.
    // Samplers can never observe this state through a page-table entry.
    VT_PHYSICAL_RESERVED = 2,
};

static const uint32_t VT_INVALID_PAGE_INDEX = 0xFFFFFFFFu;

// The page table is intentionally an array of one naturally aligned 64-bit
// value per virtual page. It is cheap to copy to a GPU page-table buffer and
// cheap to read from the CPU streaming path.
struct PageTableEntry
{
    std::atomic<uint64_t> mPacked;

    PageTableEntry();
    PageTableEntry(const PageTableEntry&) = delete;
    PageTableEntry& operator=(const PageTableEntry&) = delete;
};

struct VirtualPage
{
    // Immutable virtual-space description. These fields are configured
    // before the page is made visible to samplers.
    uint32_t mPageX;
    uint32_t mPageY;
    std::atomic<uint32_t> mSourceMipLevel;
    std::atomic<uint32_t> mFallbackMipLevel;

    // Updated when a page suspension/resume operation changes the page
    // request state. The page-table entry remains the source of truth for
    // sample-time indirection.
    std::atomic<uint32_t> mState;
    std::atomic<uint32_t> mPhysicalPageIndex;

    VirtualPage();
    VirtualPage(const VirtualPage&) = delete;
    VirtualPage& operator=(const VirtualPage&) = delete;
};

struct PhysicalPage
{
    // Number of page-table entries that currently reference this physical
    // page. Aliasing several virtual pages onto one physical page is valid.
    std::atomic<uint32_t> mReferenceCount;
    // Incremented whenever a zero-reference physical page is returned to
    // the allocator. Page-table entries carry the generation they observed.
    std::atomic<uint32_t> mGeneration;
    std::atomic<uint32_t> mState;
    std::atomic<uint64_t> mLastUseTick;

    PhysicalPage();
    PhysicalPage(const PhysicalPage&) = delete;
    PhysicalPage& operator=(const PhysicalPage&) = delete;
};

// One counter per virtual page plus a global counter in VirtualTexture.
// Counters are relaxed because they are diagnostics/telemetry; the page
// state transitions themselves use release/acquire ordering.
struct PageFaultCounter
{
    std::atomic<uint64_t> mPageFaultCount;
    std::atomic<uint64_t> mLastFaultTick;

    PageFaultCounter();
    PageFaultCounter(const PageFaultCounter&) = delete;
    PageFaultCounter& operator=(const PageFaultCounter&) = delete;
};

struct VirtualTextureDesc
{
    // Sparse virtual texture dimensions measured in pages.
    uint32_t mVirtualPageCountX = 0;
    uint32_t mVirtualPageCountY = 0;

    // Number of slots in the physical page pool/atlas.
    uint32_t mPhysicalPageCount = 0;

    // Texels per page edge. Pages are square in this implementation.
    uint32_t mPageSize = 0;

    // Coarsest mip available for page-fault fallback. Virtual pages can
    // override this through configureVirtualPage().
    uint32_t mFallbackMipLevel = 0;
};

struct VirtualTextureLookup
{
    VirtualTextureSampleStatus mStatus = VT_SAMPLE_UNINITIALIZED;
    uint32_t                   mVirtualPageIndex = VT_INVALID_PAGE_INDEX;
    uint32_t                   mPhysicalPageIndex = VT_INVALID_PAGE_INDEX;
    uint32_t                   mPhysicalPageGeneration = 0;
    uint32_t                   mMipLevel = 0;
    uint32_t                   mFallbackMipLevel = 0;
    // Coordinates inside the resident physical page, in [0, 1).
    float mPhysicalU = 0.0f;
    float mPhysicalV = 0.0f;
    // Coordinates in the fallback texture, in [0, 1].
    float mFallbackU = 0.0f;
    float mFallbackV = 0.0f;
    bool  mResident = false;
};

struct VirtualTextureSample
{
    VirtualTextureLookup mLookup;
    // True when this call moved the page to LOADING and counted a fault.
    bool     mRequestedPageLoad = false;
    bool     mLoadAlreadyInFlight = false;
    uint64_t mPageFaultCount = 0;
};

struct PageFaultRequest
{
    bool                   mNeedsLoad = false;
    bool                   mAlreadyInFlight = false;
    uint32_t               mVirtualPageIndex = VT_INVALID_PAGE_INDEX;
    uint32_t               mFallbackMipLevel = 0;
    uint64_t               mPageFaultCount = 0;
    VirtualTextureLookup   mLookup;
};

struct VirtualTextureStats
{
    uint32_t mVirtualPageCount = 0;
    uint32_t mPhysicalPageCount = 0;
    uint32_t mResidentPageCount = 0;
    uint32_t mLoadingPageCount = 0;
    uint32_t mEvictedPageCount = 0;
    uint64_t mTotalPageFaults = 0;
};

class VirtualTexture
{
public:
    VirtualTexture();
    ~VirtualTexture();

    VirtualTexture(const VirtualTexture&) = delete;
    VirtualTexture& operator=(const VirtualTexture&) = delete;

    // Table allocation is explicit so a default-constructed texture is
    // harmless: lookups report VT_SAMPLE_UNINITIALIZED instead of dereferencing
    // null tables.
    bool initialize(const VirtualTextureDesc& desc);
    // shutdown() requires all sampling and streaming calls to have stopped.
    void shutdown();
    bool isInitialized() const { return mInitialized.load(std::memory_order_acquire); }

    uint32_t getVirtualPageCount() const { return mVirtualPageCount; }
    uint32_t getVirtualPageCountX() const { return mDesc.mVirtualPageCountX; }
    uint32_t getVirtualPageCountY() const { return mDesc.mVirtualPageCountY; }
    uint32_t getPhysicalPageCount() const { return mDesc.mPhysicalPageCount; }
    uint32_t getPageSize() const { return mDesc.mPageSize; }

    // Call before pages can be sampled. The source mip is the mip the
    // streamer should extract for this page; fallback mip is used while
    // the page is unmapped, loading or evicted.
    bool configureVirtualPage(uint32_t virtualPageIndex, uint32_t sourceMipLevel, uint32_t fallbackMipLevel);

    // Hot path. This is the mandatory page-table lookup before sampling.
    // It does not update fault counters, so it is safe to call from any
    // number of sampling threads while the streamer updates page tables.
    VirtualTextureLookup lookupPage(uint32_t virtualPageIndex) const;
    VirtualTextureLookup lookupUV(float u, float v) const;

    // Same lookup, but a miss also transitions the page to LOADING and
    // counts a page fault. The caller receives fallback coordinates immediately,
    // so no frame has to wait for disk/GPU upload completion.
    VirtualTextureSample sample(float u, float v);

    // Streamer-facing API.
    // requestPage() is a lock-free CAS transition to LOADING. Exactly one
    // requester wins for an unmapped/evicted page; later requesters observe
    // mAlreadyInFlight and may cancel their duplicate IO.
    PageFaultRequest requestPage(uint32_t virtualPageIndex);
    bool abortPageLoad(uint32_t virtualPageIndex);

    // Reserves a physical slot. This may reuse a resident slot with zero
    // references. It returns VT_INVALID_PAGE_INDEX when every slot is
    // referenced by a live mapping.
    uint32_t acquirePhysicalPage();
    bool releasePhysicalPage(uint32_t physicalPageIndex);

    // Atomically publishes a page-table entry and returns true. Mapping one
    // physical page to multiple virtual pages is supported through reference
    // counting. If physicalPageIndex is free, mapVirtualPage() makes it resident.
    bool mapVirtualPage(uint32_t virtualPageIndex, uint32_t physicalPageIndex);
    bool commitPageLoad(uint32_t virtualPageIndex, uint32_t physicalPageIndex);

    // Suspends one virtual page and returns to fallback sampling.
    bool evictVirtualPage(uint32_t virtualPageIndex);
    bool unmapVirtualPage(uint32_t virtualPageIndex);
    // Evicts every virtual page aliasing this physical page.
    bool evictPhysicalPage(uint32_t physicalPageIndex);

    uint64_t getPageFaultCount(uint32_t virtualPageIndex) const;
    uint64_t getTotalPageFaultCount() const { return mTotalPageFaults.load(std::memory_order_relaxed); }
    VirtualTextureStats getStats() const;

    // Exposed for renderer backends that need to upload the sparse table.
    const PageTableEntry* getPageTable() const { return mpPageTable.get(); }
    const PhysicalPage* getPhysicalPages() const { return mpPhysicalPages.get(); }
    const VirtualPage* getVirtualPages() const { return mpVirtualPages.get(); }
    const PageFaultCounter* getPageFaultCounters() const { return mpPageFaultCounters.get(); }

    // Copies a frame-consistent packed page table for GPU upload. The writer
    // lock prevents a remap from being split across successive table entries
    // in the snapshot. Entries use the same layout as PageTableEntry::mPacked.
    uint32_t snapshotPageTable(uint64_t* pPackedEntries, uint32_t capacity);

private:
    void lockWriter();
    void unlockWriter();
    uint32_t virtualPageIndexFromUV(float u, float v, bool* pInBounds) const;
    void fillSampleCoordinates(VirtualTextureLookup& lookup, uint32_t virtualPageIndex, float u, float v) const;
    VirtualTextureLookup makeFallbackLookup(uint32_t virtualPageIndex, VirtualTextureSampleStatus status, float u, float v) const;
    void releasePhysicalReference(uint32_t physicalPageIndex);

    VirtualTextureDesc                   mDesc;
    uint32_t                             mVirtualPageCount;
    std::atomic<bool>                    mInitialized;
    std::unique_ptr<VirtualPage[]>       mpVirtualPages;
    std::unique_ptr<PhysicalPage[]>      mpPhysicalPages;
    std::unique_ptr<PageTableEntry[]>    mpPageTable;
    std::unique_ptr<PageFaultCounter[]>  mpPageFaultCounters;
    std::atomic<uint64_t>                mTotalPageFaults;
    std::atomic<uint32_t>                mPhysicalCursor;
    std::atomic<uint64_t>                mUseTick;
    std::atomic<bool>                    mWriterLock;
};

// The-Forge-style init/exit entry points for callers that should not own
// the implementation type directly.
FORGE_RENDERER_API VirtualTexture* initVirtualTexture(const VirtualTextureDesc* pDesc);
FORGE_RENDERER_API void            exitVirtualTexture(VirtualTexture* pTexture);
FORGE_RENDERER_API VirtualTextureLookup lookupVirtualTexturePage(const VirtualTexture* pTexture, uint32_t virtualPageIndex);
FORGE_RENDERER_API VirtualTextureSample sampleVirtualTexture(VirtualTexture* pTexture, float u, float v);

