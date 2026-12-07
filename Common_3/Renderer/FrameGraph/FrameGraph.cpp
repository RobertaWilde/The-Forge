#include "../Interfaces/IFrameGraph.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <unordered_map>

namespace TheForge
{
namespace FrameGraph
{
namespace
{

void addIssue(FrameGraphPlan& plan, FrameGraphIssueCode code, FrameGraphIssueSeverity severity, uint32_t passIndex,
			  uint32_t resourceId, const std::string& message)
{
	FrameGraphIssue issue;
	issue.mCode = code;
	issue.mSeverity = severity;
	issue.mPassIndex = passIndex;
	issue.mResourceId = resourceId;
	issue.mMessage = message;
	plan.mIssues.push_back(issue);
}

void setError(FrameGraphPlan& plan, FrameGraphStatus status)
{
	if (plan.mStatus == FrameGraphStatus::Ok)
	{
		plan.mStatus = status;
	}
}

bool containsValue(const std::vector<uint32_t>& values, uint32_t value)
{
	return std::find(values.begin(), values.end(), value) != values.end();
}

void appendUnique(std::vector<uint32_t>& values, uint32_t value)
{
	if (!containsValue(values, value))
	{
		values.push_back(value);
	}
}

uint32_t findResourceIndex(const std::unordered_map<uint32_t, uint32_t>& resourceMap, uint32_t id)
{
	auto found = resourceMap.find(id);
	return found == resourceMap.end() ? kInvalidFrameGraphId : found->second;
}

uint32_t findPassIndex(const std::unordered_map<uint32_t, uint32_t>& passMap, uint32_t id)
{
	auto found = passMap.find(id);
	return found == passMap.end() ? kInvalidFrameGraphId : found->second;
}

std::string joinIds(const std::vector<uint32_t>& ids)
{
	std::string result;
	for (size_t i = 0; i < ids.size(); ++i)
	{
		if (i != 0)
		{
			result.push_back(';');
		}
		result += std::to_string(ids[i]);
	}
	return result;
}

void addDependency(FrameGraphPlan& plan, std::vector<std::vector<uint32_t>>& orderingAdjacency,
				   std::vector<uint32_t>& indegree, std::vector<std::vector<uint32_t>>& reachabilityParents,
				   uint32_t producerPassIndex, uint32_t consumerPassIndex, uint32_t resourceId,
				   FrameGraphDependencyKind kind)
{
	FrameGraphDependencyEdge edge;
	edge.mProducerPassIndex = producerPassIndex;
	edge.mConsumerPassIndex = consumerPassIndex;
	edge.mResourceId = resourceId;
	edge.mKind = kind;
	plan.mDependencies.push_back(edge);

	orderingAdjacency[producerPassIndex].push_back(consumerPassIndex);
	++indegree[consumerPassIndex];

	FrameGraphPassNode& consumer = plan.mPasses[consumerPassIndex];
	appendUnique(consumer.mDependencies, producerPassIndex);
	appendUnique(plan.mPasses[producerPassIndex].mConsumers, consumerPassIndex);

	// Ordering edges also participate in reachability. If a later writer is
	// reachable, its earlier writers must execute too; writes may clear,
	// accumulate, or partially update the same resource.
	reachabilityParents[consumerPassIndex].push_back(producerPassIndex);
}

uint32_t countEnabledPasses(const FrameGraphPlan& plan)
{
	uint32_t count = 0;
	for (size_t i = 0; i < plan.mPasses.size(); ++i)
	{
		if (plan.mPasses[i].mEnabled)
		{
			++count;
		}
	}
	return count;
}

} // namespace

const char* frameGraphStatusName(FrameGraphStatus status)
{
	switch (status)
	{
	case FrameGraphStatus::Ok:
		return "ok";
	case FrameGraphStatus::EmptyGraph:
		return "empty-graph";
	case FrameGraphStatus::InvalidArgument:
		return "invalid-argument";
	case FrameGraphStatus::DuplicateResource:
		return "duplicate-resource";
	case FrameGraphStatus::DuplicatePass:
		return "duplicate-pass";
	case FrameGraphStatus::UnknownResource:
		return "unknown-resource";
	case FrameGraphStatus::UnknownPassDependency:
		return "unknown-pass-dependency";
	case FrameGraphStatus::SelfDependency:
		return "self-dependency";
	case FrameGraphStatus::DependencyCycle:
		return "dependency-cycle";
	default:
		return "unknown";
	}
}

const char* frameGraphCullReasonName(FrameGraphCullReason reason)
{
	switch (reason)
	{
	case FrameGraphCullReason::None:
		return "none";
	case FrameGraphCullReason::Disabled:
		return "disabled";
	case FrameGraphCullReason::NoOutput:
		return "no-output";
	case FrameGraphCullReason::NoPathToOutput:
		return "no-path-to-output";
	default:
		return "unknown";
	}
}

const char* frameGraphIssueCodeName(FrameGraphIssueCode code)
{
	switch (code)
	{
	case FrameGraphIssueCode::None:
		return "none";
	case FrameGraphIssueCode::EmptyGraph:
		return "empty-graph";
	case FrameGraphIssueCode::DuplicateResource:
		return "duplicate-resource";
	case FrameGraphIssueCode::DuplicatePass:
		return "duplicate-pass";
	case FrameGraphIssueCode::UnknownReadResource:
		return "unknown-read-resource";
	case FrameGraphIssueCode::UnknownWriteResource:
		return "unknown-write-resource";
	case FrameGraphIssueCode::DuplicateRead:
		return "duplicate-read";
	case FrameGraphIssueCode::DuplicateWrite:
		return "duplicate-write";
	case FrameGraphIssueCode::UnknownPassDependency:
		return "unknown-pass-dependency";
	case FrameGraphIssueCode::SelfDependency:
		return "self-dependency";
	case FrameGraphIssueCode::DependencyCycle:
		return "dependency-cycle";
	case FrameGraphIssueCode::MultipleWriters:
		return "multiple-writers";
	case FrameGraphIssueCode::UnresolvedProducer:
		return "unresolved-producer";
	case FrameGraphIssueCode::DisabledProducer:
		return "disabled-producer";
	case FrameGraphIssueCode::NoOutputRoot:
		return "no-output-root";
	default:
		return "unknown";
	}
}

const char* frameGraphDependencyKindName(FrameGraphDependencyKind kind)
{
	switch (kind)
	{
	case FrameGraphDependencyKind::Data:
		return "data";
	case FrameGraphDependencyKind::Ordering:
		return "ordering";
	case FrameGraphDependencyKind::Explicit:
		return "explicit";
	default:
		return "unknown";
	}
}

FrameGraphPlan resolveFrameGraph(const FrameGraphDesc& desc, const FrameGraphOptions& options)
{
	FrameGraphPlan plan;

	const uint32_t passCount = static_cast<uint32_t>(desc.mPasses.size());
	const uint32_t resourceCount = static_cast<uint32_t>(desc.mResources.size());

	plan.mPasses.resize(passCount);
	plan.mResources.resize(resourceCount);

	std::unordered_map<uint32_t, uint32_t> resourceMap;
	std::unordered_map<uint32_t, uint32_t> passMap;
	resourceMap.reserve(resourceCount * 2 + 1);
	passMap.reserve(passCount * 2 + 1);

	for (uint32_t i = 0; i < resourceCount; ++i)
	{
		const FrameGraphResourceDesc& resourceDesc = desc.mResources[i];
		FrameGraphResourceNode&       node = plan.mResources[i];
		node.mResourceIndex = i;
		node.mId = resourceDesc.mId;
		node.mName = resourceDesc.mName;
		node.mExternal = resourceDesc.mExternal;
		node.mIsOutput = resourceDesc.mIsOutput;

		if (resourceDesc.mId == kInvalidFrameGraphId)
		{
			setError(plan, FrameGraphStatus::InvalidArgument);
			addIssue(plan, FrameGraphIssueCode::DuplicateResource, FrameGraphIssueSeverity::Error, kInvalidFrameGraphId,
					 resourceDesc.mId, "resource has an invalid id");
			continue;
		}

		auto inserted = resourceMap.emplace(resourceDesc.mId, i);
		if (!inserted.second)
		{
			setError(plan, FrameGraphStatus::DuplicateResource);
			addIssue(plan, FrameGraphIssueCode::DuplicateResource, FrameGraphIssueSeverity::Error, kInvalidFrameGraphId,
					 resourceDesc.mId, "resource id is declared more than once");
		}
	}

	for (uint32_t i = 0; i < passCount; ++i)
	{
		const FrameGraphPassDesc& passDesc = desc.mPasses[i];
		FrameGraphPassNode&       node = plan.mPasses[i];
		node.mPassIndex = i;
		node.mId = passDesc.mId;
		node.mName = passDesc.mName;
		node.mEnabled = passDesc.mEnabled;
		node.mSideEffect = passDesc.mSideEffect;

		if (passDesc.mId == kInvalidFrameGraphId)
		{
			setError(plan, FrameGraphStatus::InvalidArgument);
			addIssue(plan, FrameGraphIssueCode::DuplicatePass, FrameGraphIssueSeverity::Error, i, kInvalidFrameGraphId,
					 "pass has an invalid id");
			continue;
		}

		auto inserted = passMap.emplace(passDesc.mId, i);
		if (!inserted.second)
		{
			setError(plan, FrameGraphStatus::DuplicatePass);
			addIssue(plan, FrameGraphIssueCode::DuplicatePass, FrameGraphIssueSeverity::Error, i, kInvalidFrameGraphId,
					 "pass id is declared more than once");
		}
	}

	// Sanitize reads/writes and populate the resource side of the graph.
	std::vector<uint32_t> readStamp(resourceCount, 0);
	std::vector<uint32_t> writeStamp(resourceCount, 0);
	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		const FrameGraphPassDesc& passDesc = desc.mPasses[passIndex];
		FrameGraphPassNode&       passNode = plan.mPasses[passIndex];
		const uint32_t            stamp = passIndex + 1;

		for (size_t readIndex = 0; readIndex < passDesc.mReads.size(); ++readIndex)
		{
			const uint32_t resourceId = passDesc.mReads[readIndex];
			const uint32_t resourceIndex = findResourceIndex(resourceMap, resourceId);
			if (resourceIndex == kInvalidFrameGraphId)
			{
				setError(plan, FrameGraphStatus::UnknownResource);
				addIssue(plan, FrameGraphIssueCode::UnknownReadResource, FrameGraphIssueSeverity::Error, passIndex,
						 resourceId, "pass reads an undeclared resource");
				continue;
			}

			if (readStamp[resourceIndex] == stamp)
			{
				addIssue(plan, FrameGraphIssueCode::DuplicateRead, FrameGraphIssueSeverity::Warning, passIndex, resourceId,
						 "pass declares the same read resource more than once");
				continue;
			}

			readStamp[resourceIndex] = stamp;
			passNode.mReadResources.push_back(resourceId);
			plan.mResources[resourceIndex].mReaders.push_back(passIndex);
		}

		for (size_t writeIndex = 0; writeIndex < passDesc.mWrites.size(); ++writeIndex)
		{
			const uint32_t resourceId = passDesc.mWrites[writeIndex];
			const uint32_t resourceIndex = findResourceIndex(resourceMap, resourceId);
			if (resourceIndex == kInvalidFrameGraphId)
			{
				setError(plan, FrameGraphStatus::UnknownResource);
				addIssue(plan, FrameGraphIssueCode::UnknownWriteResource, FrameGraphIssueSeverity::Error, passIndex,
						 resourceId, "pass writes an undeclared resource");
				continue;
			}

			if (writeStamp[resourceIndex] == stamp)
			{
				addIssue(plan, FrameGraphIssueCode::DuplicateWrite, FrameGraphIssueSeverity::Warning, passIndex,
						 resourceId, "pass declares the same write resource more than once");
				continue;
			}

			writeStamp[resourceIndex] = stamp;
			passNode.mWriteResources.push_back(resourceId);
			plan.mResources[resourceIndex].mWriters.push_back(passIndex);
			if (plan.mResources[resourceIndex].mIsOutput)
			{
				passNode.mHasOutput = true;
			}
		}
	}

	if (passCount == 0)
	{
		plan.mStatus = FrameGraphStatus::EmptyGraph;
		addIssue(plan, FrameGraphIssueCode::EmptyGraph, FrameGraphIssueSeverity::Warning, kInvalidFrameGraphId,
				 kInvalidFrameGraphId, "frame graph contains no passes");
		plan.mCulling.mTotalPassCount = 0;
		plan.mCulling.mDependencyCount = 0;
		return plan;
	}

	// Active writers are the only producers considered by resolution. A
	// disabled pass cannot satisfy a dependency.
	std::vector<std::vector<uint32_t>> activeWriters(resourceCount);
	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		if (!plan.mPasses[passIndex].mEnabled)
		{
			continue;
		}

		const FrameGraphPassNode& passNode = plan.mPasses[passIndex];
		for (size_t writeIndex = 0; writeIndex < passNode.mWriteResources.size(); ++writeIndex)
		{
			const uint32_t resourceIndex = findResourceIndex(resourceMap, passNode.mWriteResources[writeIndex]);
			if (resourceIndex == kInvalidFrameGraphId)
			{
				continue;
			}

			activeWriters[resourceIndex].push_back(passIndex);
		}
	}

	for (uint32_t resourceIndex = 0; resourceIndex < resourceCount; ++resourceIndex)
	{
		const std::vector<uint32_t>& writers = activeWriters[resourceIndex];
		if (writers.size() > 1)
		{
			const FrameGraphResourceNode& resource = plan.mResources[resourceIndex];
			std::string message = "resource '" + resource.mName + "' has " + std::to_string(writers.size()) +
								  " active writers; readers consume the nearest preceding version";
			addIssue(plan, FrameGraphIssueCode::MultipleWriters, FrameGraphIssueSeverity::Info, writers[0],
					 resource.mId, message);
		}
	}

	std::vector<std::vector<uint32_t>> orderingAdjacency(passCount);
	std::vector<std::vector<uint32_t>> reachabilityParents(passCount);
	std::vector<uint32_t>              indegree(passCount, 0);

	// Infer data dependencies. For a normal read this is the nearest active
	// writer before the reader. If there is no preceding writer, a non-external
	// resource is assumed to consume the first future writer, which is what
	// lets a true read/write cycle be detected instead of silently dropped.
	// A pass that reads and writes the same resource consumes the previous
	// version; its own write never creates a self edge.
	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		const FrameGraphPassNode& passNode = plan.mPasses[passIndex];
		if (!passNode.mEnabled)
		{
			continue;
		}

		for (size_t readIndex = 0; readIndex < passNode.mReadResources.size(); ++readIndex)
		{
			const uint32_t resourceId = passNode.mReadResources[readIndex];
			const uint32_t resourceIndex = findResourceIndex(resourceMap, resourceId);
			if (resourceIndex == kInvalidFrameGraphId)
			{
				continue;
			}

			const FrameGraphResourceNode& resource = plan.mResources[resourceIndex];
			const std::vector<uint32_t>&  writers = activeWriters[resourceIndex];
			const bool                    readerWritesResource = containsValue(passNode.mWriteResources, resourceId);
			const auto firstNotEarlier = std::lower_bound(writers.begin(), writers.end(), passIndex);

			if (firstNotEarlier != writers.begin())
			{
				const uint32_t producerPassIndex = *(firstNotEarlier - 1);
				addDependency(plan, orderingAdjacency, indegree, reachabilityParents, producerPassIndex, passIndex,
							  resourceId, FrameGraphDependencyKind::Data);
				continue;
			}

			if (readerWritesResource)
			{
				// In-place pass: the read consumes the value already in the
				// resource. No producer edge is possible unless an earlier
				// writer existed, which was handled above.
				if (!resource.mExternal && writers.size() == 1)
				{
					addIssue(plan, FrameGraphIssueCode::UnresolvedProducer, FrameGraphIssueSeverity::Warning, passIndex,
							 resourceId,
							 "in-place pass reads and writes a resource with no in-frame producer; treated as imported");
				}
				continue;
			}

			if (resource.mExternal)
			{
				continue;
			}

			if (firstNotEarlier != writers.end())
			{
				const uint32_t producerPassIndex = *firstNotEarlier;
				addDependency(plan, orderingAdjacency, indegree, reachabilityParents, producerPassIndex, passIndex,
							  resourceId, FrameGraphDependencyKind::Data);
				continue;
			}

			addIssue(plan, FrameGraphIssueCode::UnresolvedProducer, FrameGraphIssueSeverity::Warning, passIndex,
					 resourceId, "pass reads a resource with no in-frame producer");
		}
	}

	// Explicit dependencies are ordering prerequisites and also participate
	// in output reachability: a reachable pass requires its prerequisites.
	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		const FrameGraphPassDesc& passDesc = desc.mPasses[passIndex];
		if (!plan.mPasses[passIndex].mEnabled)
		{
			continue;
		}

		for (size_t dependencyIndex = 0; dependencyIndex < passDesc.mDependencies.size(); ++dependencyIndex)
		{
			const uint32_t dependencyId = passDesc.mDependencies[dependencyIndex];
			const uint32_t producerPassIndex = findPassIndex(passMap, dependencyId);
			if (producerPassIndex == kInvalidFrameGraphId)
			{
				setError(plan, FrameGraphStatus::UnknownPassDependency);
				addIssue(plan, FrameGraphIssueCode::UnknownPassDependency, FrameGraphIssueSeverity::Error, passIndex,
						 kInvalidFrameGraphId, "pass declares an unknown dependency pass");
				continue;
			}

			if (producerPassIndex == passIndex)
			{
				setError(plan, FrameGraphStatus::SelfDependency);
				addIssue(plan, FrameGraphIssueCode::SelfDependency, FrameGraphIssueSeverity::Error, passIndex,
						 kInvalidFrameGraphId, "pass depends on itself");
				addDependency(plan, orderingAdjacency, indegree, reachabilityParents, producerPassIndex, passIndex,
							  kInvalidFrameGraphId, FrameGraphDependencyKind::Explicit);
				continue;
			}

			if (!plan.mPasses[producerPassIndex].mEnabled)
			{
				addIssue(plan, FrameGraphIssueCode::DisabledProducer, FrameGraphIssueSeverity::Warning, passIndex,
						 kInvalidFrameGraphId, "pass depends on a disabled pass");
				continue;
			}

			addDependency(plan, orderingAdjacency, indegree, reachabilityParents, producerPassIndex, passIndex,
						  kInvalidFrameGraphId, FrameGraphDependencyKind::Explicit);
		}
	}

	// Consecutive writers of one resource are serialized in declaration order.
	// A reachable later writer keeps its earlier writers alive.
	for (uint32_t resourceIndex = 0; resourceIndex < resourceCount; ++resourceIndex)
	{
		const std::vector<uint32_t>& writers = activeWriters[resourceIndex];
		const uint32_t               resourceId = plan.mResources[resourceIndex].mId;
		for (size_t i = 1; i < writers.size(); ++i)
		{
			addDependency(plan, orderingAdjacency, indegree, reachabilityParents, writers[i - 1], writers[i], resourceId,
						  FrameGraphDependencyKind::Ordering);
		}
	}

	const uint32_t enabledPassCount = countEnabledPasses(plan);

	// Detect cycles with a stable Kahn topological sort. The resolver never
	// recursively walks the graph, so a cycle can only produce a report, not
	// an infinite loop.
	std::vector<uint32_t> topologicalOrder;
	topologicalOrder.reserve(enabledPassCount);
	std::priority_queue<uint32_t, std::vector<uint32_t>, std::greater<uint32_t>> ready;
	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		if (plan.mPasses[passIndex].mEnabled && indegree[passIndex] == 0)
		{
			ready.push(passIndex);
		}
	}

	while (!ready.empty())
	{
		const uint32_t passIndex = ready.top();
		ready.pop();
		topologicalOrder.push_back(passIndex);

		const std::vector<uint32_t>& consumers = orderingAdjacency[passIndex];
		for (size_t consumerIndex = 0; consumerIndex < consumers.size(); ++consumerIndex)
		{
			const uint32_t consumer = consumers[consumerIndex];
			if (indegree[consumer] > 0)
			{
				--indegree[consumer];
				if (indegree[consumer] == 0)
				{
					ready.push(consumer);
				}
			}
		}
	}

	if (topologicalOrder.size() < enabledPassCount)
	{
		plan.mHasCycle = true;
		setError(plan, FrameGraphStatus::DependencyCycle);

		std::vector<uint32_t> cyclePasses;
		for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
		{
			if (plan.mPasses[passIndex].mEnabled && indegree[passIndex] > 0)
			{
				cyclePasses.push_back(passIndex);
			}
		}

		addIssue(plan, FrameGraphIssueCode::DependencyCycle, FrameGraphIssueSeverity::Error,
				 cyclePasses.empty() ? kInvalidFrameGraphId : cyclePasses[0], kInvalidFrameGraphId,
				 "dependency cycle involves " + std::to_string(cyclePasses.size()) + " pass(es)");
		plan.mCulling.mCycleCount = 1;
	}

	// Culling roots are every active writer of an output resource and every
	// side-effecting pass. Walk producer edges backwards to mark ancestors.
	std::vector<uint32_t> roots;
	for (uint32_t resourceIndex = 0; resourceIndex < resourceCount; ++resourceIndex)
	{
		if (!plan.mResources[resourceIndex].mIsOutput)
		{
			continue;
		}
		const std::vector<uint32_t>& writers = activeWriters[resourceIndex];
		for (size_t writerIndex = 0; writerIndex < writers.size(); ++writerIndex)
		{
			roots.push_back(writers[writerIndex]);
		}
	}

	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		if (plan.mPasses[passIndex].mEnabled && plan.mPasses[passIndex].mSideEffect)
		{
			roots.push_back(passIndex);
		}
	}

	std::sort(roots.begin(), roots.end());
	roots.erase(std::unique(roots.begin(), roots.end()), roots.end());

	if (roots.empty() && passCount > 0)
	{
		addIssue(plan, FrameGraphIssueCode::NoOutputRoot, FrameGraphIssueSeverity::Warning, kInvalidFrameGraphId,
				 kInvalidFrameGraphId, "frame graph has no output resource writer or side-effecting pass");
	}

	std::vector<uint32_t> reachStack = roots;
	while (!reachStack.empty())
	{
		const uint32_t passIndex = reachStack.back();
		reachStack.pop_back();
		if (plan.mPasses[passIndex].mReachable)
		{
			continue;
		}

		plan.mPasses[passIndex].mReachable = true;
		const std::vector<uint32_t>& parents = reachabilityParents[passIndex];
		for (size_t parentIndex = 0; parentIndex < parents.size(); ++parentIndex)
		{
			const uint32_t parent = parents[parentIndex];
			if (!plan.mPasses[parent].mReachable)
			{
				reachStack.push_back(parent);
			}
		}
	}

	FrameGraphCullingReport& report = plan.mCulling;
	report.mTotalPassCount = passCount;
	report.mEnabledPassCount = enabledPassCount;
	report.mDependencyCount = static_cast<uint32_t>(plan.mDependencies.size());

	for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
	{
		FrameGraphPassNode& passNode = plan.mPasses[passIndex];

		if (!passNode.mEnabled)
		{
			passNode.mCulled = true;
			passNode.mCullReason = FrameGraphCullReason::Disabled;
			++report.mDisabledPassCount;
		}
		else if (!passNode.mReachable)
		{
			passNode.mCulled = options.mCullDeadPasses;
			if (passNode.mWriteResources.empty() && !passNode.mSideEffect)
			{
				passNode.mCullReason = FrameGraphCullReason::NoOutput;
				++report.mNoOutputPassCount;
			}
			else
			{
				passNode.mCullReason = FrameGraphCullReason::NoPathToOutput;
				++report.mNoPathToOutputPassCount;
			}
		}

		if (passNode.mCulled)
		{
			report.mCulledPasses.push_back(passIndex);
		}
		if (passNode.mReachable && passNode.mEnabled)
		{
			++report.mReachablePassCount;
		}
	}
	report.mCulledPassCount = static_cast<uint32_t>(report.mCulledPasses.size());

	// Build the recording order only for a structurally valid graph. Dead
	// passes are omitted unless culling was explicitly disabled.
	if (!plan.mHasCycle && plan.mStatus == FrameGraphStatus::Ok && enabledPassCount > 0)
	{
		std::vector<uint8_t> live(passCount, 0);
		uint32_t             liveCount = 0;
		for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
		{
			const FrameGraphPassNode& passNode = plan.mPasses[passIndex];
			if (passNode.mEnabled && (options.mCullDeadPasses ? passNode.mReachable : true))
			{
				live[passIndex] = 1;
				++liveCount;
			}
		}

		std::vector<std::vector<uint32_t>> liveAdjacency(passCount);
		std::vector<uint32_t>              liveIndegree(passCount, 0);
		for (size_t edgeIndex = 0; edgeIndex < plan.mDependencies.size(); ++edgeIndex)
		{
			const FrameGraphDependencyEdge& edge = plan.mDependencies[edgeIndex];
			if (!live[edge.mProducerPassIndex] || !live[edge.mConsumerPassIndex])
			{
				continue;
			}
			liveAdjacency[edge.mProducerPassIndex].push_back(edge.mConsumerPassIndex);
			++liveIndegree[edge.mConsumerPassIndex];
		}

		std::priority_queue<uint32_t, std::vector<uint32_t>, std::greater<uint32_t>> liveReady;
		for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
		{
			if (live[passIndex] && liveIndegree[passIndex] == 0)
			{
				liveReady.push(passIndex);
			}
		}

		plan.mExecutionOrder.reserve(liveCount);
		while (!liveReady.empty())
		{
			const uint32_t passIndex = liveReady.top();
			liveReady.pop();
			plan.mExecutionOrder.push_back(passIndex);

			const std::vector<uint32_t>& consumers = liveAdjacency[passIndex];
			for (size_t consumerIndex = 0; consumerIndex < consumers.size(); ++consumerIndex)
			{
				const uint32_t consumer = consumers[consumerIndex];
				if (liveIndegree[consumer] > 0)
				{
					--liveIndegree[consumer];
					if (liveIndegree[consumer] == 0)
					{
						liveReady.push(consumer);
					}
				}
			}
		}
	}

	return plan;
}

std::string formatFrameGraphPassTableCsv(const FrameGraphPlan& plan)
{
	std::string result = "pass,pass_id,reads,writes,reachable,culled,reason\n";
	for (size_t passIndex = 0; passIndex < plan.mPasses.size(); ++passIndex)
	{
		const FrameGraphPassNode& passNode = plan.mPasses[passIndex];
		result += std::to_string(passIndex);
		result.push_back(',');
		result += std::to_string(passNode.mId);
		result.push_back(',');
		result += joinIds(passNode.mReadResources);
		result.push_back(',');
		result += joinIds(passNode.mWriteResources);
		result.push_back(',');
		result += passNode.mReachable ? "1" : "0";
		result.push_back(',');
		result += passNode.mCulled ? "1" : "0";
		result.push_back(',');
		result += frameGraphCullReasonName(passNode.mCullReason);
		result.push_back('\n');
	}
	return result;
}

std::string formatFrameGraphCullingReport(const FrameGraphPlan& plan)
{
	const FrameGraphCullingReport& report = plan.mCulling;
	std::string result = "frame graph: status=";
	result += frameGraphStatusName(plan.mStatus);
	result += " passes=" + std::to_string(report.mTotalPassCount);
	result += " enabled=" + std::to_string(report.mEnabledPassCount);
	result += " reachable=" + std::to_string(report.mReachablePassCount);
	result += " culled=" + std::to_string(report.mCulledPassCount);
	result += " dependencies=" + std::to_string(report.mDependencyCount);
	result += " cycles=" + std::to_string(report.mCycleCount);
	result.push_back('\n');

	for (size_t i = 0; i < plan.mPasses.size(); ++i)
	{
		const FrameGraphPassNode& passNode = plan.mPasses[i];
		if (!passNode.mCulled)
		{
			continue;
		}
		result += "  culled pass[" + std::to_string(i) + "] id=" + std::to_string(passNode.mId) + " name='" +
				  passNode.mName + "' reason=" + frameGraphCullReasonName(passNode.mCullReason) + "\n";
	}

	for (size_t i = 0; i < plan.mIssues.size(); ++i)
	{
		const FrameGraphIssue& issue = plan.mIssues[i];
		const char*            severity =
            issue.mSeverity == FrameGraphIssueSeverity::Error ? "error"
            : issue.mSeverity == FrameGraphIssueSeverity::Warning ? "warning"
                                                                  : "info";
		result += "  issue[" + std::string(severity) + "] " + frameGraphIssueCodeName(issue.mCode) + ": " +
				  issue.mMessage + "\n";
	}
	return result;
}

} // namespace FrameGraph
} // namespace TheForge
