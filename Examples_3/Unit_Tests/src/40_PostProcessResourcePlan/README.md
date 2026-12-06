# Post-Process Resource Reuse Plan

RHI-independent chain-level resource planner for The-Forge post-processing chains.
It replaces one render target per pass with a deterministic reuse-group plan, inserts
copies only for read/write hazards, and validates the resulting table before command
recording.

## Build and Run

```sh
cd Examples_3/Unit_Tests/src/40_PostProcessResourcePlan
make test
make perf
```

- `make test` builds with C++17 and runs all deterministic boundary/consistency checks.
- `make perf` runs the same checks and the 50-pass planning benchmark. The benchmark
  fails when the median or p95 of 201 planning calls exceeds `0.3 ms`.
- `make clean` removes the local check executable.

The implementation is in
`Common_3/Graphics/PostProcess/PostProcessResourcePlan.h` and
`Common_3/Graphics/PostProcess/PostProcessResourcePlan.cpp`.

On Windows, open `Examples_3/Unit_Tests/PC_VS2019/Unit_Tests.sln` and build the
standalone `40_PostProcessResourcePlan` console project. It compiles the same checker
and planner without requiring the Renderer or OS libraries.

## Plan Structure

`planPostProcessChain(chain)` returns a `PostProcessChainResourcePlan` containing:

- `table`: one `PostProcessResourceTableRow` per input pass. The required columns are
  `passIndex/passId`, `inputTarget`, `outputTarget`, and `reuseGroup`. The row also
  records the actual `inputReuseGroup` and `outputReuseGroup` after conflict-copy
  rerouting.
- `reuseGroups`: physical render-target reuse slots. Each group stores one compatible
  descriptor and the logical targets whose step lifetimes do not overlap.
- `copies`: exact copies inserted for same-target read/write conflicts.
- `executionOrder`: recording order consisting of copy steps and enabled pass steps.
- `validation`: structural, lifetime, descriptor, dependency, and ordering checks.

`formatPostProcessResourceTableCsv(plan)` emits the auditable CSV table with the header
`pass,pass_id,input_target,output_target,reuse_group,input_reuse_group,output_reuse_group,conflict_copy_id,enabled,planned`.

## Reuse Algorithm

1. Preserve pass order and exclude disabled passes from execution steps.
2. Build one ordered step sequence. If an enabled pass declares the same logical target
   as both input and output and does not explicitly support in-place execution, insert
   an exact copy immediately before the pass. The copy source is the original target
   group; the pass input is rerouted to the copy destination group while its output
   remains the original group.
3. Compute closed step lifetimes for every logical target and every synthetic copy
   target. A target used at step `s` occupies that step; two records used at the same
   step cannot share a group.
4. Partition targets by compatibility key: width, height, depth, array size, mip count,
   sample count, and format.
5. Greedy interval coloring assigns each compatible, non-overlapping target to an
   existing reuse group whose last use ended before the new lifetime starts. Otherwise a
   new group is created. A normal 50-level same-size linear chain therefore uses two
   ping-pong groups instead of 50 targets.
6. Fill the pass-input/output/reuse-group table, copy plans, and execution order, then
   run `validatePostProcessChainPlan`.

## Boundary Coverage

| Boundary | Covered behavior |
| --- | --- |
| Same frame reads and writes one target | A copy is inserted before the pass; original and copy bind to different groups, and execution order is `producer -> copy -> conflicting pass`. Explicit `inPlaceSafe` avoids the copy; disabling copy insertion is rejected by validation. |
| Target sizes differ | Width/height/format are part of the group compatibility key. Full-resolution and half-resolution targets receive separate groups; matching sizes can still reuse a group after non-overlapping lifetimes. A corrupted group/row mapping reports `DimensionMismatch`. |
| Pass disabled | Disabled rows remain in the audit table with `enabled=false`, `planned=false`, and invalid groups; they are absent from `executionOrder`. An enabled consumer whose only producer is disabled reports `UnresolvedProducer`. |
| Reuse group empty | The planner never emits an empty group for a valid chain; empty and all-disabled chains produce an empty group set and a valid report. A manually supplied empty group is rejected with `EmptyReuseGroup`. |

The checker also verifies overlapping group lifetimes, duplicate group membership,
invalid group IDs, copy aliasing, copy ordering, missing execution steps, and input
producer ordering.

## The-Forge Integration

The planner is intentionally RHI-independent. Convert `RenderTargetDesc` values to
`PostProcessTargetDescriptor` by copying `mWidth`, `mHeight`, `mDepth`, `mArraySize`,
`mMipLevels`, `mSampleCount`, and `static_cast<uint32_t>(mFormat)`. Use stable chain-local
target IDs (for example a slot index or a mapped `RenderTarget*` identifier) so that one
pass output ID equals the next pass input ID when they form a dependency.

After planning and checking `plan.validation.valid()`, create one `RenderTarget` per
`plan.reuseGroups` entry using that group's descriptor. During recording, iterate
`plan.executionOrder`:

- For a `Copy` step, record the engine's copy/resolve operation between the resolved
  targets for `inputGroup` and `outputGroup`.
- For a `Pass` step, bind the resolved targets for
  `plan.table[step.passIndex].inputReuseGroup` and
  `plan.table[step.passIndex].outputReuseGroup`.

The plan is constructed once per chain configuration/frame topology before command
recording. Dynamic enable/disable or resize changes should produce a new plan; the
50-pass benchmark measures repeated planning including the default validation report.
