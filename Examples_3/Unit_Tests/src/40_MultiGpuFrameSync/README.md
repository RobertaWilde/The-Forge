# 40_MultiGpuFrameSync

This check adds an explicit alternating-frame ownership and synchronization table for The-Forge's dual-GPU frame rendering path.

## Added modules

- `Common_3/Graphics/MultiGPU/MultiGpuFrameSync.h`
  - Standalone C++17 core with no GPU/OS dependency.
  - Defines the required `frame -> owning GPU -> resource replica -> fence state` table row `MGPFrameResourceRow`.
  - Implements parity assignment, replica registration, cross-GPU copy planning, bounded fence waiting, pre-submit validation, conflict reporting, GPU-count generation changes, metrics, and CSV export.
- `Common_3/Graphics/MultiGPU/ForgeMultiGpuFrameSync.h`
  - Forge adapter that maps `Renderer*`, `Fence*`, and `getFenceStatus()` to the core backend callbacks.
  - Cross-GPU command/resource copying remains supplied by the application because The-Forge exposes several valid copy paths: linked-node command copies, `copyResource(TextureCopyDesc*)`, or the unlinked GPU-to-staging-buffer plus CPU/upload path.
- `MultiGpuFrameSyncCheck.cpp`
  - Runnable boundary and performance checks using deterministic fake fences and copy backends.
  - Includes a Forge adapter link contract with a small `getFenceStatus` test stub.

## Table shape

`MGPFrameSyncTable::rows` is the auditable table. Its CSV columns are:

```text
row_id,frame_id,frame_parity,owner_gpu,gpu_count,generation,resource_id,
source_replica_id,destination_replica_id,source_handle,destination_handle,
access,copy_id,dependency_count,fence_gpu,fence_handle,fence_state,row_state,issue
```

For the default two-GPU parity policy:

- frame `0,2,4,...` is assigned to GPU `0`;
- frame `1,3,5,...` is assigned to GPU `1`;
- when the active GPU count is one, every frame is assigned to GPU `0`;
- changing topology drains outstanding fences, increments `gpuGeneration`, and starts a new table epoch.

Each logical resource has one replica slot per GPU. When ownership moves from GPU `A` to GPU `B`, the planner creates a `MGPCopyOperation` from the last writer's replica to the current owner's replica and records the source frame fence as a happens-before dependency. The copy callback may return a copy fence; the scheduler waits on that fence with the configured timeout.

## Pre-submit validation

Call `validateSubmission(frameId, &report)` after command recording and before `queueSubmit`. It checks:

- parity/GPU assignment and topology generation;
- resource and owner-replica existence;
- duplicate frame/resource/replica rows;
- submitted rows with missing fences;
- fence timeout/error state;
- concurrent cross-GPU writes to the same logical resource without a fence/copy ordering edge;
- cross-GPU read/write hazards without an ordering edge.

The scheduler does not replace Forge barriers, queue semaphores, or command-list transitions. It records and validates the ownership/dependency contract that those GPU synchronization primitives must implement.

## Boundary coverage

`MultiGpuFrameSyncCheck.cpp` maps directly to the requested edge cases:

- `testResourceOnlyOnOneGpu`: a resource registered only on GPU 1 is used by odd frame 1 without a copy; an even GPU-0 frame without a replica is rejected; adding the GPU-0 replica produces the expected GPU1 -> GPU0 copy.
- `testFenceWaitTimeout`: an incomplete fence returns `MGPResult::FenceTimeout` after the bounded deadline, marks the row `TimedOut`, and retries successfully after the fence completes.
- `testConcurrentGpuWriteConflict`: two active write rows for the same resource on different GPUs with dependency resolution disabled produce `ConflictConcurrentWrite` from `validateSubmission`.
- `testGpuCountChanges`: a busy fence blocks a 2 -> 1 topology change and keeps generation 0; after completion the change succeeds and generation becomes 1; 1 -> 2 starts generation 2; counts `0` and `5` are rejected.
- `testParityAssignmentAndCrossGpuCopies`: four frames verify `[0,1,0,1]` ownership and copy directions `0->1`, `1->0`, `0->1`.
- `testTamperedTableAudit`: invalid GPU and missing resource rows are rejected by full-table audit.
- `testPerformanceBudget`: 64 resources per frame, 32 warmup frames and 129/513 measured frames; every measured pre-submit validation sample must be at most `500000 ns` (`0.5 ms`).

## Build and run

From this directory on Linux with `g++` and `make`:

```bash
make clean test
make perf
make table
```

`make test` compiles with C++17 and runs the complete correctness suite plus the 129-sample budget check. `make perf` runs the longer 513-sample budget check. `make table` prints a four-frame CSV table and writes it to `/tmp/multi_gpu_frame_sync_table.csv`.

Observed development-machine results with `g++ 15.2.0 -O2` and 64 resources per frame were approximately:

```text
pre-submit table validation: median ~3.3 us, p95 ~5 us, max < 0.05 ms
All Multi-GPU frame sync checks passed
```

The machine-dependent maximum can increase under heavy parallel build load; the asserted gate remains `max <= 0.5 ms`. The timed region is the mandatory CPU table validation/fence-state reconciliation. Actual GPU execution and driver copy submission are asynchronous backend work and are not counted as table-validation CPU time.

## Forge integration sketch

```cpp
#include "Common_3/Graphics/MultiGPU/ForgeMultiGpuFrameSync.h"

using namespace TheForge::MultiGpu;

MGPForgeBackendContext context{};
context.rendererCount = gViewCount;
for (uint32_t gpu = 0; gpu < gViewCount; ++gpu)
    context.pRenderers[gpu] = pRenderer[gpu]; // linked mode may pass the same Renderer with node indices
context.copySubmit = myForgeCrossGpuCopyCallback;

MultiGpuFrameSyncScheduler scheduler(MGPConfig{}, makeForgeBackend(context));

scheduler.registerResource(kSharedResourceId, resourceSize, /*kind=*/2);
scheduler.addReplica(kSharedResourceId, 0, 0, mgpForgeResourceHandle(pResourceOnGpu0));
scheduler.addReplica(kSharedResourceId, 1, 1, mgpForgeResourceHandle(pResourceOnGpu1));

for (uint64_t frameId = 0; frameId < frameCount; ++frameId)
{
    scheduler.beginFrame(frameId);
    scheduler.declareAccess(frameId, kSharedResourceId, MGP_ACCESS_READ_WRITE);
    scheduler.prepareSubmission(frameId);

    // Record command buffers, barriers, and cross-GPU copies here.

    MGPValidationReport report;
    if (scheduler.validateSubmission(frameId, &report) != MGPResult::Ok)
    {
        LOGF(LogLevel::eERROR, "%s", report.toString().c_str());
        continue; // Do not call queueSubmit for an invalid frame.
    }

    QueueSubmitDesc submitDesc{};
    submitDesc.pSignalFence = pFrameFence;
    queueSubmit(pGraphicsQueue[scheduler.assignGpu(frameId)], &submitDesc);
    scheduler.markSubmitted(frameId, scheduler.assignGpu(frameId), mgpForgeFenceHandle(pFrameFence));
    scheduler.pollFences();
}
```

For the existing unlinked sample, the copy callback should implement the same two-hop transfer already used by `11a_UnlinkedMultiGPU`: source GPU texture -> persistently mapped transfer buffer via `copyResource(TextureCopyDesc*)`, then mapped data upload into the destination GPU's `Texture`/`Buffer`. The scheduler records the ownership transition and timeout/conflict contract around that path.
