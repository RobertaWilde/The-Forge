#include "../../Interfaces/IFrameGraph.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace TheForge::FrameGraph;

namespace
{

int gFailures = 0;

#define CHECK(condition)                                                                                       \
	do                                                                                                         \
	{                                                                                                          \
		if (!(condition))                                                                                      \
		{                                                                                                      \
			std::printf("CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);                           \
			++gFailures;                                                                                       \
		}                                                                                                      \
	} while (0)

template <typename Actual, typename Expected>
void checkEqualImpl(const char* file, int line, const char* actualExpression, const char* expectedExpression,
					const Actual& actual, const Expected& expected)
{
	if (static_cast<bool>(actual == expected))
	{
		return;
	}
	std::printf("CHECK_EQ failed %s:%d: %s != %s\n", file, line, actualExpression, expectedExpression);
	++gFailures;
}

#define CHECK_EQ(actual, expected) checkEqualImpl(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

bool containsPass(const std::vector<uint32_t>& passes, uint32_t passIndex)
{
	return std::find(passes.begin(), passes.end(), passIndex) != passes.end();
}

bool findIssue(const FrameGraphPlan& plan, FrameGraphIssueCode code)
{
	for (size_t i = 0; i < plan.mIssues.size(); ++i)
	{
		if (plan.mIssues[i].mCode == code)
		{
			return true;
		}
	}
	return false;
}

FrameGraphResourceDesc makeResource(uint32_t id, bool external, bool output, const char* name)
{
	FrameGraphResourceDesc resource;
	resource.mId = id;
	resource.mExternal = external;
	resource.mIsOutput = output;
	resource.mName = name;
	return resource;
}

FrameGraphPassDesc makePass(uint32_t id, std::vector<uint32_t> reads, std::vector<uint32_t> writes, const char* name)
{
	FrameGraphPassDesc pass;
	pass.mId = id;
	pass.mReads = reads;
	pass.mWrites = writes;
	pass.mName = name;
	return pass;
}

void checkValid(const FrameGraphPlan& plan, const char* context)
{
	if (!plan.isValid())
	{
		std::printf("expected valid plan for %s, status=%s cycle=%d\n", context, frameGraphStatusName(plan.mStatus),
					plan.mHasCycle ? 1 : 0);
		std::printf("%s\n", formatFrameGraphCullingReport(plan).c_str());
		++gFailures;
	}
}

void testLinearDependencyResolution()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, true, false, "scene"));
	desc.mResources.push_back(makeResource(1, false, false, "gbuffer"));
	desc.mResources.push_back(makeResource(2, false, false, "lighting"));
	desc.mResources.push_back(makeResource(3, false, true, "backbuffer"));

	desc.mPasses.push_back(makePass(100, { 0 }, { 1 }, "gbuffer-pass"));
	desc.mPasses.push_back(makePass(101, { 1 }, { 2 }, "lighting-pass"));
	desc.mPasses.push_back(makePass(102, { 2 }, { 3 }, "present-pass"));

	FrameGraphPlan plan = resolveFrameGraph(desc);
	checkValid(plan, "linear chain");

	CHECK_EQ(plan.mExecutionOrder.size(), 3u);
	CHECK_EQ(plan.mExecutionOrder[0], 0u);
	CHECK_EQ(plan.mExecutionOrder[1], 1u);
	CHECK_EQ(plan.mExecutionOrder[2], 2u);
	CHECK_EQ(plan.mCulling.mReachablePassCount, 3u);
	CHECK_EQ(plan.mCulling.mCulledPassCount, 0u);
	CHECK_EQ(plan.mCulling.mDependencyCount, 2u);

	CHECK_EQ(plan.mPasses[0].mReadResources.size(), 1u);
	CHECK_EQ(plan.mPasses[0].mReadResources[0], 0u);
	CHECK_EQ(plan.mPasses[0].mWriteResources[0], 1u);
	CHECK(plan.mPasses[0].mReachable);
	CHECK_EQ(plan.mPasses[0].mDependencies.size(), 0u);
	CHECK_EQ(plan.mPasses[1].mDependencies.size(), 1u);
	CHECK_EQ(plan.mPasses[1].mDependencies[0], 0u);
	CHECK_EQ(plan.mResources[1].mReaders.size(), 1u);
	CHECK_EQ(plan.mResources[1].mWriters.size(), 1u);

	const std::string csv = formatFrameGraphPassTableCsv(plan);
	CHECK(csv.find("pass,pass_id,reads,writes,reachable,culled,reason\n") == 0);
	CHECK_EQ(static_cast<uint32_t>(std::count(csv.begin(), csv.end(), '\n')), 4u);
	CHECK(csv.find("0,100,0,1,1,0,none\n") != std::string::npos);
}

void testDeadPassCullingAndReport()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, true, false, "scene"));
	desc.mResources.push_back(makeResource(1, false, false, "used"));
	desc.mResources.push_back(makeResource(2, false, false, "dead"));
	desc.mResources.push_back(makeResource(3, false, true, "backbuffer"));
	desc.mResources.push_back(makeResource(4, false, false, "disabled-out"));

	desc.mPasses.push_back(makePass(10, { 0 }, { 1 }, "producer"));
	desc.mPasses.push_back(makePass(11, { 1 }, { 3 }, "present"));
	desc.mPasses.push_back(makePass(12, { 0 }, { 2 }, "dead-producer"));
	desc.mPasses.push_back(makePass(13, { 2 }, {}, "no-output-pass"));

	FrameGraphPassDesc disabled = makePass(14, { 2 }, { 4 }, "disabled-pass");
	disabled.mEnabled = false;
	desc.mPasses.push_back(disabled);

	FrameGraphPlan plan = resolveFrameGraph(desc);
	checkValid(plan, "dead pass culling");

	CHECK_EQ(plan.mExecutionOrder.size(), 2u);
	CHECK_EQ(plan.mExecutionOrder[0], 0u);
	CHECK_EQ(plan.mExecutionOrder[1], 1u);
	CHECK_EQ(plan.mCulling.mReachablePassCount, 2u);
	CHECK_EQ(plan.mCulling.mCulledPassCount, 3u);
	CHECK_EQ(plan.mCulling.mDisabledPassCount, 1u);
	CHECK_EQ(plan.mCulling.mNoOutputPassCount, 1u);
	CHECK_EQ(plan.mCulling.mNoPathToOutputPassCount, 1u);
	CHECK(containsPass(plan.mCulling.mCulledPasses, 2u));
	CHECK(containsPass(plan.mCulling.mCulledPasses, 3u));
	CHECK(containsPass(plan.mCulling.mCulledPasses, 4u));
	CHECK_EQ(plan.mPasses[2].mCullReason, FrameGraphCullReason::NoPathToOutput);
	CHECK_EQ(plan.mPasses[3].mCullReason, FrameGraphCullReason::NoOutput);
	CHECK_EQ(plan.mPasses[4].mCullReason, FrameGraphCullReason::Disabled);

	const std::string report = formatFrameGraphCullingReport(plan);
	CHECK(report.find("culled=3") != std::string::npos);
	CHECK(report.find("reason=no-output") != std::string::npos);
	CHECK(report.find("reason=no-path-to-output") != std::string::npos);
	CHECK(report.find("reason=disabled") != std::string::npos);

	// A no-output pass can opt into execution when it has external work.
	desc.mPasses[3].mSideEffect = true;
	FrameGraphPlan sideEffectPlan = resolveFrameGraph(desc);
	checkValid(sideEffectPlan, "side-effect root");
	CHECK(sideEffectPlan.mPasses[3].mReachable);
	CHECK(containsPass(sideEffectPlan.mExecutionOrder, 3u));
	CHECK_EQ(sideEffectPlan.mCulling.mNoOutputPassCount, 0u);
}

void testReadOwnWrite()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, true, true, "backbuffer"));
	desc.mPasses.push_back(makePass(20, { 0 }, { 0 }, "in-place-present"));

	FrameGraphPlan plan = resolveFrameGraph(desc);
	checkValid(plan, "read own write");
	CHECK_EQ(plan.mExecutionOrder.size(), 1u);
	CHECK_EQ(plan.mExecutionOrder[0], 0u);
	CHECK_EQ(plan.mCulling.mDependencyCount, 0u);
	CHECK_EQ(plan.mPasses[0].mDependencies.size(), 0u);
	CHECK(plan.mPasses[0].mReachable);
	CHECK(!plan.mHasCycle);

	// The pass still consumes the previous writer, not itself.
	FrameGraphDesc chain;
	chain.mResources.push_back(makeResource(0, true, false, "scene"));
	chain.mResources.push_back(makeResource(1, false, false, "scratch"));
	chain.mResources.push_back(makeResource(2, false, true, "backbuffer"));
	chain.mPasses.push_back(makePass(30, { 0 }, { 1 }, "seed"));
	chain.mPasses.push_back(makePass(31, { 1 }, { 1 }, "in-place"));
	chain.mPasses.push_back(makePass(32, { 1 }, { 2 }, "present"));

	FrameGraphPlan chainPlan = resolveFrameGraph(chain);
	checkValid(chainPlan, "in-place chain");
	CHECK_EQ(chainPlan.mExecutionOrder.size(), 3u);
	CHECK_EQ(chainPlan.mExecutionOrder[0], 0u);
	CHECK_EQ(chainPlan.mExecutionOrder[1], 1u);
	CHECK_EQ(chainPlan.mExecutionOrder[2], 2u);
	CHECK(chainPlan.mPasses[1].mDependencies.size() >= 1u);
	CHECK_EQ(chainPlan.mPasses[1].mDependencies[0], 0u);
	CHECK(!containsPass(chainPlan.mPasses[1].mDependencies, 1u));
}

void testResourceWrittenByTwoPasses()
{
	// Two writers of the presented target: both contribute to the output
	// resource and are roots. The resolver must not assume that the later
	// write replaces the earlier one.
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, false, true, "backbuffer"));
	desc.mPasses.push_back(makePass(40, {}, { 0 }, "first-output-write"));
	desc.mPasses.push_back(makePass(41, {}, { 0 }, "present-write"));

	FrameGraphPlan plan = resolveFrameGraph(desc);
	checkValid(plan, "two writers of output");
	CHECK_EQ(plan.mExecutionOrder.size(), 2u);
	CHECK_EQ(plan.mExecutionOrder[0], 0u);
	CHECK_EQ(plan.mExecutionOrder[1], 1u);
	CHECK(plan.mPasses[0].mReachable);
	CHECK(plan.mPasses[1].mReachable);
	CHECK_EQ(plan.mCulling.mCulledPassCount, 0u);
	CHECK(findIssue(plan, FrameGraphIssueCode::MultipleWriters));
	CHECK_EQ(plan.mResources[0].mWriters.size(), 2u);

	// Both writers are live when an earlier version is consumed before the
	// second write and the second version feeds the output.
	FrameGraphDesc shared;
	shared.mResources.push_back(makeResource(0, true, false, "scene"));
	shared.mResources.push_back(makeResource(1, false, false, "shared"));
	shared.mResources.push_back(makeResource(2, false, false, "lighting"));
	shared.mResources.push_back(makeResource(3, false, true, "backbuffer"));
	shared.mPasses.push_back(makePass(50, { 0 }, { 1 }, "first-writer"));
	shared.mPasses.push_back(makePass(51, { 1 }, { 2 }, "consume-before-rewrite"));
	shared.mPasses.push_back(makePass(52, { 2 }, { 1 }, "second-writer"));
	shared.mPasses.push_back(makePass(53, { 1 }, { 3 }, "present"));

	FrameGraphPlan sharedPlan = resolveFrameGraph(shared);
	checkValid(sharedPlan, "two writers, both live");
	CHECK_EQ(sharedPlan.mExecutionOrder.size(), 4u);
	CHECK_EQ(sharedPlan.mExecutionOrder[0], 0u);
	CHECK_EQ(sharedPlan.mExecutionOrder[1], 1u);
	CHECK_EQ(sharedPlan.mExecutionOrder[2], 2u);
	CHECK_EQ(sharedPlan.mExecutionOrder[3], 3u);
	CHECK(sharedPlan.mPasses[0].mReachable);
	CHECK(sharedPlan.mPasses[1].mReachable);
	CHECK(sharedPlan.mPasses[2].mReachable);
	CHECK(sharedPlan.mPasses[3].mReachable);
	CHECK_EQ(sharedPlan.mResources[1].mWriters.size(), 2u);
	CHECK(findIssue(sharedPlan, FrameGraphIssueCode::MultipleWriters));
}

void testExplicitDependencyCycle()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, false, true, "backbuffer"));
	desc.mPasses.push_back(makePass(60, {}, { 0 }, "cycle-a"));
	desc.mPasses.push_back(makePass(61, {}, { 0 }, "cycle-b"));
	desc.mPasses[0].mDependencies.push_back(61);
	desc.mPasses[1].mDependencies.push_back(60);

	FrameGraphPlan plan = resolveFrameGraph(desc);
	CHECK_EQ(plan.mStatus, FrameGraphStatus::DependencyCycle);
	CHECK(plan.mHasCycle);
	CHECK(!plan.isValid());
	CHECK(plan.mExecutionOrder.empty());
	CHECK(findIssue(plan, FrameGraphIssueCode::DependencyCycle));
	CHECK_EQ(plan.mCulling.mCycleCount, 1u);
}

void testResourceDerivedCycle()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, false, false, "ping"));
	desc.mResources.push_back(makeResource(1, false, false, "pong"));
	desc.mResources.push_back(makeResource(2, false, true, "backbuffer"));
	desc.mPasses.push_back(makePass(70, { 0 }, { 1 }, "reads-ping-writes-pong"));
	desc.mPasses.push_back(makePass(71, { 1 }, { 0, 2 }, "reads-pong-writes-ping"));

	FrameGraphPlan plan = resolveFrameGraph(desc);
	CHECK_EQ(plan.mStatus, FrameGraphStatus::DependencyCycle);
	CHECK(plan.mHasCycle);
	CHECK(plan.mExecutionOrder.empty());
	CHECK(findIssue(plan, FrameGraphIssueCode::DependencyCycle));
	CHECK(!plan.mIssues.empty());
}

void testDisabledOutputDoesNotCreateRoot()
{
	FrameGraphDesc desc;
	desc.mResources.push_back(makeResource(0, false, true, "backbuffer"));
	FrameGraphPassDesc disabled = makePass(80, {}, { 0 }, "disabled-present");
	disabled.mEnabled = false;
	desc.mPasses.push_back(disabled);

	FrameGraphPlan plan = resolveFrameGraph(desc);
	CHECK_EQ(plan.mStatus, FrameGraphStatus::Ok);
	CHECK_EQ(plan.mCulling.mReachablePassCount, 0u);
	CHECK_EQ(plan.mCulling.mCulledPassCount, 1u);
	CHECK(plan.mExecutionOrder.empty());
	CHECK(findIssue(plan, FrameGraphIssueCode::NoOutputRoot));
}

FrameGraphDesc makeTwoHundredPassGraph()
{
	FrameGraphDesc desc;
	desc.mResources.reserve(201);
	desc.mPasses.reserve(200);
	desc.mResources.push_back(makeResource(0, true, false, "scene"));
	for (uint32_t i = 1; i <= 200; ++i)
	{
		desc.mResources.push_back(makeResource(i, false, i == 200, "transient"));
	}
	for (uint32_t i = 0; i < 200; ++i)
	{
		desc.mPasses.push_back(makePass(1000 + i, { i }, { i + 1 }, "chain-pass"));
	}
	return desc;
}

double nowMilliseconds()
{
	using namespace std::chrono;
	return static_cast<double>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count()) * 1.0e-6;
}

void testTwoHundredPassPerformance()
{
	const FrameGraphDesc desc = makeTwoHundredPassGraph();
	const uint32_t      warmupCount = 5;
	const uint32_t      sampleCount = 51;
	std::vector<double> samples;
	samples.reserve(sampleCount);

	for (uint32_t i = 0; i < warmupCount; ++i)
	{
		FrameGraphPlan warmup = resolveFrameGraph(desc);
		CHECK(warmup.isValid());
	}

	for (uint32_t i = 0; i < sampleCount; ++i)
	{
		const double start = nowMilliseconds();
		FrameGraphPlan plan = resolveFrameGraph(desc);
		const double elapsed = nowMilliseconds() - start;
		samples.push_back(elapsed);
		CHECK(plan.isValid());
		CHECK_EQ(plan.mExecutionOrder.size(), 200u);
	}

	std::sort(samples.begin(), samples.end());
	const double median = samples[samples.size() / 2];
	const double p95 = samples[(samples.size() * 95) / 100];
	std::printf("200-pass resolve: median %.6f ms, p95 %.6f ms (limit 1.000 ms)\n", median, p95);
	CHECK(median <= 1.0);
}

} // namespace

int main()
{
	testLinearDependencyResolution();
	testDeadPassCullingAndReport();
	testReadOwnWrite();
	testResourceWrittenByTwoPasses();
	testExplicitDependencyCycle();
	testResourceDerivedCycle();
	testDisabledOutputDoesNotCreateRoot();
	testTwoHundredPassPerformance();

	if (gFailures != 0)
	{
		std::printf("%d test(s) failed\n", gFailures);
		return EXIT_FAILURE;
	}

	std::printf("All frame graph tests passed\n");
	return EXIT_SUCCESS;
}
