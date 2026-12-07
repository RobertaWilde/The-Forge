# Frame Graph Dependency Resolution and Dead Pass Culling

This module resolves a frame graph once, before command recording. It derives
producer/consumer dependencies from declared resource reads and writes, detects
dependency cycles, and culls passes that cannot reach an output resource.

The graph has three kinds of explicit rows and columns:

- `FrameGraphPassNode`: pass index/id, deduplicated read resource IDs, write
  resource IDs, dependencies, consumers, and the `mReachable`/`mCulled` result.
- `FrameGraphResourceNode`: resource id/name, external/output flags, reader
  pass indices, and writer pass indices.
- `FrameGraphDependencyEdge`: producer pass, consumer pass, resource, and edge
  kind (`Data`, `Ordering`, or `Explicit`).

`resolveFrameGraph()` produces a `FrameGraphPlan`. Record only
`plan.mExecutionOrder`; it contains reachable passes in deterministic
topological order. `formatFrameGraphPassTableCsv()` emits the auditable table
with the header:

```text
pass,pass_id,reads,writes,reachable,culled,reason
```

`formatFrameGraphCullingReport()` lists every culled pass and its reason
(`disabled`, `no-output`, or `no-path-to-output`) plus structural issues.

Typical frame setup:

```cpp
FrameGraphDesc desc = buildFrameGraphForThisFrame();
FrameGraphPlan plan = resolveFrameGraph(desc);
if (!plan.isValid())
{
    logFrameGraphReport(formatFrameGraphCullingReport(plan));
    return;
}
for (uint32_t passIndex : plan.mExecutionOrder)
{
    recordPass(plan.mPasses[passIndex]);
}
```

## Build and Run

```sh
cd Common_3/Renderer/FrameGraph/Tests
make test
```

or directly:

```sh
Common_3/Renderer/FrameGraph/Tests/run_tests.sh
```

The standalone tests compile only the frame-graph header/source and do not
require a Renderer or OS library. The same source/header are listed in the
Windows, Android, Quest, and SteamOS Renderer projects.

## Resolution Rules

1. Passes are visited in declaration order. Disabled passes are not producers.
2. For a read, the producer is the nearest active writer before the reader.
   If there is no earlier writer and the resource is not external, the first
   future writer is used. This makes a genuine read/write cycle visible.
3. Consecutive writers of one resource get ordering edges, preserving write
   order. These edges are used for topological ordering but not for culling.
4. Explicit `mDependencies` entries add prerequisites. Unknown, self, and
   cyclic dependencies are reported before recording.
5. Culling roots are every active writer of each output resource and every
   pass with `mSideEffect`. Reachability walks data, ordering, and explicit
   prerequisites backwards. Passes without a path to a root are culled.
6. A pass with no writes is culled with `no-output` unless it declares a side
   effect. A pass whose writes are all dead is culled with `no-path-to-output`.

The output reachability check is conservative where it must be: without
explicit overwrite metadata, a reachable write cannot prove that an earlier
write was completely replaced, so write-order predecessors are retained too.

## Boundary Coverage

| Boundary | Behavior |
| --- | --- |
| Pass reads the resource it writes | In-place read consumes the previous version or imported content. Its own write never creates a self edge; an earlier writer is still an ancestor. |
| Resource written by two passes | Writers are ordered by declaration; the nearest preceding writer produces each read and write-order edges keep earlier writers with reachable later writes. Every writer of an output resource is a root. `MultipleWriters` is reported as info. |
| Pass with no output | Culled with `no-output` by default; `mSideEffect=true` makes it a root and executes it. |
| Cyclic dependency | Detected by iterative Kahn topological sorting from either explicit dependencies or inferred resource read/write cycles. The plan reports `dependency-cycle`, `mHasCycle`, and an empty execution order instead of recursing or looping. |

## Performance

`resolveFrameGraph()` uses allocation-bounded vectors and id maps. The test
suite resolves a 200-pass linear graph 51 times after warm-up and enforces a
1 ms median limit:

```text
200-pass resolve: median 0.0xxxxx ms, p95 0.0xxxxx ms (limit 1.000 ms)
```

The resolver does not depend on the RHI. Convert engine resource handles to
stable frame-local IDs when building `FrameGraphDesc`, call
`resolveFrameGraph()`, then record the returned `mExecutionOrder`.
