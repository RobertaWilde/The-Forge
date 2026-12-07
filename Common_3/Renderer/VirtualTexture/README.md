# Virtual Texture Page Tables

`IVirtualTexture.h` adds a sparse virtual texture page table for the terrain path. It
has four explicit tables:

- `VirtualPage`: virtual page identity, source mip and fallback mip.
- `PhysicalPage`: physical slot, alias reference count, residency and reuse generation.
- `PageTableEntry`: one atomic 64-bit indirection entry per virtual page.
- `PageFaultCounter`: one fault counter per virtual page, plus a global counter.

The page table is checked before every sample. A resident page returns its physical
slot. An unmapped, loading or evicted page immediately returns fallback coordinates at
the configured low-resolution mip and records a fault.

## Streaming Flow

1. Create the texture with `VirtualTexture::initialize()` (or `initVirtualTexture()`).
2. Call `configureVirtualPage()` for every virtual page while building the terrain.
3. During shading call `lookupPage()` / `lookupUV()` or `sample()`. `sample()` performs
   the lookup first, then records a fault if the page is not resident.
4. The IO thread calls `requestPage()`. Exactly one request wins the transition to
   `VT_PAGE_LOADING`; duplicate requests report `mAlreadyInFlight`.
5. After upload, call `acquirePhysicalPage()` and `commitPageLoad()`.
6. If the physical pool is full, callers explicitly evict a page with
   `evictVirtualPage()` (or `evictPhysicalPage()` for all aliases) before acquiring.

Upload the page table array to a `Buffer` with `snapshotPageTable()`. The packed layout
is:

| Bits | Meaning |
| --- | --- |
| 0..3 | `VirtualTexturePageState` |
| 4..31 | physical slot index (28 bits) |
| 32..63 | physical page generation |

The shader performs the same atomic snapshot lookup: decode the 64-bit entry, reject
non-resident states, then select a texel inside the physical page. When the physical
generation does not match, use the fallback texture.

## Concurrency

Page-table publications use one release store. Sampling uses one acquire load and takes
no lock. Writers are serialized only against other writers.

Physical pages carry a reference count, so one physical page can back several virtual
pages. A physical slot is not recycled until its last alias is evicted. Its generation
is bumped before reuse; a reader that raced an eviction either returns the old mapping
or detects the generation mismatch and falls back.

`snapshotPageTable()` holds the writer lock while copying, producing a table version
that is coherent across all entries.

## Validation

Run the standalone tests:

```bash
Common_3/Renderer/VirtualTexture/Tests/run_tests.sh
```

They cover:

- uninitialized tables and invalid descriptors;
- page fault, duplicate request suppression, and fallback-to-resident transition;
- one physical page aliased by multiple virtual pages;
- eviction, generation guard and physical-slot reuse;
- concurrent sampling while a writer remaps and evicts pages;
- the 1,000,000-lookup performance gate (5 ms limit).

Reference result on the development machine (`-O2`, g++ 14):

```text
1,000,000 page-table lookups: direct 1.685 ms, API 1.475 ms (limit 5.000 ms)
```

The test also passes under ThreadSanitizer; the benchmark gate is intentionally skipped
there because instrumentation changes timing.
