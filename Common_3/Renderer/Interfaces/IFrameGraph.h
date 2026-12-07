#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

// RHI-independent frame-graph resolution.
//
// A frame graph is described by resources and passes. The resolver derives
// producer -> consumer edges from resource reads/writes, rejects dependency
// cycles, and keeps only passes that can contribute to an output resource (or
// that explicitly declare a side effect). resolveFrameGraph() must be called
// before command recording; record only plan.executionOrder.

namespace TheForge
{
namespace FrameGraph
{

constexpr uint32_t kInvalidFrameGraphId = std::numeric_limits<uint32_t>::max();

enum class FrameGraphStatus : uint8_t
{
	Ok = 0,
	EmptyGraph,
	InvalidArgument,
	DuplicateResource,
	DuplicatePass,
	UnknownResource,
	UnknownPassDependency,
	SelfDependency,
	DependencyCycle,
};

enum class FrameGraphCullReason : uint8_t
{
	None = 0,
	Disabled,
	NoOutput,
	NoPathToOutput,
};

enum class FrameGraphIssueCode : uint16_t
{
	None = 0,
	EmptyGraph,
	DuplicateResource,
	DuplicatePass,
	UnknownReadResource,
	UnknownWriteResource,
	DuplicateRead,
	DuplicateWrite,
	UnknownPassDependency,
	SelfDependency,
	DependencyCycle,
	MultipleWriters,
	UnresolvedProducer,
	DisabledProducer,
	NoOutputRoot,
};

enum class FrameGraphIssueSeverity : uint8_t
{
	Info = 0,
	Warning,
	Error,
};

enum class FrameGraphDependencyKind : uint8_t
{
	Data = 0,
	Ordering,
	Explicit,
};

struct FrameGraphIssue
{
	FrameGraphIssueCode     mCode = FrameGraphIssueCode::None;
	FrameGraphIssueSeverity mSeverity = FrameGraphIssueSeverity::Error;
	uint32_t                mPassIndex = kInvalidFrameGraphId;
	uint32_t                mResourceId = kInvalidFrameGraphId;
	std::string             mMessage;
};

struct FrameGraphResourceDesc
{
	uint32_t    mId = kInvalidFrameGraphId;
	std::string mName;
	// External resources already contain valid data when the frame starts.
	// Reads with no in-frame producer are legal for these resources.
	bool mExternal = false;
	// Output resources are the culling roots. Every active writer of an
	// output resource is a root: without explicit overwrite metadata the
	// resolver cannot assume that a later write completely replaces an
	// earlier one (clear/accumulate passes are common).
	bool mIsOutput = false;
};

struct FrameGraphPassDesc
{
	uint32_t mId = kInvalidFrameGraphId;
	std::string mName;
	std::vector<uint32_t> mReads;
	std::vector<uint32_t> mWrites;
	// Explicit pass IDs that must execute before this pass. Resource
	// dependencies are inferred automatically and do not need to be listed
	// here.
	std::vector<uint32_t> mDependencies;
	// A pass without resource output can still be a root when it has
	// externally visible work (for example, a GPU timestamp-only pass).
	bool mSideEffect = false;
	bool mEnabled = true;
};

struct FrameGraphDesc
{
	std::vector<FrameGraphResourceDesc> mResources;
	std::vector<FrameGraphPassDesc>     mPasses;
};

struct FrameGraphOptions
{
	// Culling is enabled by default. Disabling it retains every enabled
	// pass in executionOrder while still computing reachability.
	bool mCullDeadPasses = true;
};

struct FrameGraphResourceNode
{
	uint32_t    mResourceIndex = kInvalidFrameGraphId;
	uint32_t    mId = kInvalidFrameGraphId;
	std::string mName;
	bool        mExternal = false;
	bool        mIsOutput = false;
	// Declared pass indices, preserving pass declaration order.
	std::vector<uint32_t> mReaders;
	std::vector<uint32_t> mWriters;
};

// One row of the required "pass - reads - writes - reachable" graph.
struct FrameGraphPassNode
{
	uint32_t    mPassIndex = kInvalidFrameGraphId;
	uint32_t    mId = kInvalidFrameGraphId;
	std::string mName;
	bool        mEnabled = false;
	bool        mSideEffect = false;
	// Deduplicated resource IDs in declaration order.
	std::vector<uint32_t> mReadResources;
	std::vector<uint32_t> mWriteResources;
	// Unique pass-index prerequisites used for ordering and reachability.
	std::vector<uint32_t> mDependencies;
	std::vector<uint32_t> mConsumers;
	bool                   mHasOutput = false;
	bool                   mReachable = false;
	bool                   mCulled = false;
	FrameGraphCullReason   mCullReason = FrameGraphCullReason::None;
};

struct FrameGraphDependencyEdge
{
	uint32_t                mProducerPassIndex = kInvalidFrameGraphId;
	uint32_t                mConsumerPassIndex = kInvalidFrameGraphId;
	uint32_t                mResourceId = kInvalidFrameGraphId;
	FrameGraphDependencyKind mKind = FrameGraphDependencyKind::Data;
};

struct FrameGraphCullingReport
{
	uint32_t mTotalPassCount = 0;
	uint32_t mEnabledPassCount = 0;
	uint32_t mReachablePassCount = 0;
	uint32_t mCulledPassCount = 0;
	uint32_t mDisabledPassCount = 0;
	uint32_t mNoOutputPassCount = 0;
	uint32_t mNoPathToOutputPassCount = 0;
	uint32_t mDependencyCount = 0;
	uint32_t mCycleCount = 0;
	// Pass indices, in declaration order.
	std::vector<uint32_t> mCulledPasses;
};

struct FrameGraphPlan
{
	FrameGraphStatus mStatus = FrameGraphStatus::Ok;
	bool             mHasCycle = false;
	std::vector<FrameGraphResourceNode>   mResources;
	std::vector<FrameGraphPassNode>       mPasses;
	std::vector<FrameGraphDependencyEdge> mDependencies;
	// Reachable passes in deterministic topological order. Record exactly
	// this sequence. It is empty for invalid graphs, cycles and fully culled
	// graphs.
	std::vector<uint32_t> mExecutionOrder;
	std::vector<FrameGraphIssue> mIssues;
	FrameGraphCullingReport      mCulling;

	bool isValid() const { return mStatus == FrameGraphStatus::Ok && !mHasCycle; }
};

const char* frameGraphStatusName(FrameGraphStatus status);
const char* frameGraphCullReasonName(FrameGraphCullReason reason);
const char* frameGraphIssueCodeName(FrameGraphIssueCode code);
const char* frameGraphDependencyKindName(FrameGraphDependencyKind kind);

// Resolve the graph once, before recording. The function is allocation
// bounded by the graph size and is intended for per-frame use (200 passes
// resolve well below 1 ms on desktop CPUs).
FrameGraphPlan resolveFrameGraph(const FrameGraphDesc& desc, const FrameGraphOptions& options = FrameGraphOptions());

// Auditable pass table:
// pass,pass_id,reads,writes,reachable,culled,reason
std::string formatFrameGraphPassTableCsv(const FrameGraphPlan& plan);

// Human-readable culling report including every culled pass and its reason.
std::string formatFrameGraphCullingReport(const FrameGraphPlan& plan);

} // namespace FrameGraph
} // namespace TheForge
