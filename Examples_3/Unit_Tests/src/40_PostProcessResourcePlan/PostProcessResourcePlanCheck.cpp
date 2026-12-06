#include "PostProcessResourcePlan.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using namespace TheForge::PostProcess;

namespace
{

int g_failures = 0;

#define CHECK(condition)                                                                              \
    do                                                                                                \
    {                                                                                                 \
        if (!(condition))                                                                             \
        {                                                                                             \
            std::printf("CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
            ++g_failures;                                                                             \
        }                                                                                             \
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
    ++g_failures;
}

#define CHECK_EQ(actual, expected)                                                                   \
    checkEqualImpl(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

template <typename Actual, typename Expected>
void checkNotEqualImpl(const char* file, int line, const char* actualExpression, const char* expectedExpression,
                       const Actual& actual, const Expected& expected)
{
    if (!(actual == expected))
    {
        return;
    }

    std::printf("CHECK_NE failed %s:%d: %s == %s\n", file, line, actualExpression, expectedExpression);
    ++g_failures;
}

#define CHECK_NE(actual, expected)                                                                    \
    checkNotEqualImpl(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

double nowMilliseconds()
{
    using namespace std::chrono;
    const int64_t nanosecondCount =
        duration_cast<std::chrono::nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return static_cast<double>(nanosecondCount) * 1.0e-6;
}

void printValidationReport(const PostProcessValidationReport& report)
{
    std::printf("validation: %u errors, %u warnings, %u info\n", report.errorCount, report.warningCount,
                report.infoCount);
    for (const PostProcessPlanIssue& issue : report.issues)
    {
        std::printf("  [%s] %s pass=%u group=%u copy=%u: %s\n", postProcessIssueCodeName(issue.code),
                    issue.severity == PostProcessIssueSeverity::Error
                        ? "error"
                        : issue.severity == PostProcessIssueSeverity::Warning ? "warning" : "info",
                    issue.passIndex, issue.groupId, issue.copyId, issue.message.c_str());
    }
}

void checkPlanValid(const PostProcessChainResourcePlan& plan, const char* context)
{
    if (!plan.validation.valid())
    {
        std::printf("plan validation failed in %s\n", context);
        printValidationReport(plan.validation);
        ++g_failures;
    }
}

PostProcessTargetDesc makeTargetDescriptor(uint32_t width, uint32_t height, uint32_t format = 1)
{
    PostProcessTargetDesc target;
    target.width = width;
    target.height = height;
    target.format = format;
    return target;
}

PostProcessChainDesc makeLinearChain(uint32_t levels, uint32_t width = 1920, uint32_t height = 1080,
                                     uint32_t format = 1)
{
    PostProcessChainDesc chain;

    PostProcessTargetDesc scene = makeTargetDescriptor(width, height, format);
    scene.id = 0;
    scene.external = true;
    chain.targets.push_back(scene);

    for (uint32_t targetId = 1; targetId <= levels; ++targetId)
    {
        PostProcessTargetDesc target = makeTargetDescriptor(width, height, format);
        target.id = targetId;
        chain.targets.push_back(target);
    }

    for (uint32_t passIndex = 0; passIndex < levels; ++passIndex)
    {
        PostProcessPassDesc pass;
        pass.id = 1000u + passIndex;
        pass.inputTarget = passIndex == 0 ? 0u : passIndex;
        pass.outputTarget = passIndex + 1u;
        pass.enabled = true;
        chain.passes.push_back(pass);
    }

    return chain;
}

void testFiftyLevelReusePlan()
{
    PostProcessChainDesc chain = makeLinearChain(50);
    PostProcessChainResourcePlan plan = planPostProcessChain(chain);
    checkPlanValid(plan, "50-level linear chain");

    CHECK_EQ(plan.status, PostProcessPlanStatus::Ok);
    CHECK_EQ(plan.table.size(), 50u);
    CHECK_EQ(plan.enabledPassCount, 50u);
    CHECK_EQ(plan.disabledPassCount, 0u);
    CHECK_EQ(plan.reuseGroups.size(), 2u);
    CHECK_EQ(plan.copies.size(), 0u);
    CHECK_EQ(plan.executionOrder.size(), 50u);
    CHECK_EQ(plan.logicalTargetCount, 51u);

    for (uint32_t passIndex = 0; passIndex < plan.table.size(); ++passIndex)
    {
        const PostProcessResourceTableRow& row = plan.table[passIndex];
        CHECK_EQ(row.passIndex, passIndex);
        CHECK_EQ(row.passId, 1000u + passIndex);
        CHECK(row.enabled);
        CHECK(row.planned);
        CHECK_EQ(row.reuseGroup, row.outputReuseGroup);
        CHECK(row.outputReuseGroup != kInvalidPostProcessId);
        CHECK(row.inputReuseGroup != row.outputReuseGroup);
        if (passIndex == 0)
        {
            CHECK_EQ(row.inputReuseGroup, kInvalidPostProcessId);
        }
        else
        {
            CHECK(row.inputReuseGroup != kInvalidPostProcessId);
        }
    }

    CHECK_EQ(plan.reuseGroups[0].members.size(), 25u);
    CHECK_EQ(plan.reuseGroups[1].members.size(), 25u);
    CHECK_EQ(plan.reuseGroups[0].members[0].targetId, 1u);
    CHECK_EQ(plan.reuseGroups[0].members[1].targetId, 3u);
    CHECK_EQ(plan.reuseGroups[1].members[0].targetId, 2u);
    CHECK_EQ(plan.reuseGroups[1].members[1].targetId, 4u);
    CHECK(plan.reuseGroups[0].descriptor.compatibleWith(plan.reuseGroups[1].descriptor));

    for (uint32_t stepIndex = 0; stepIndex < plan.executionOrder.size(); ++stepIndex)
    {
        const PostProcessPlanStep& step = plan.executionOrder[stepIndex];
        CHECK(step.type == PostProcessPlanStepType::Pass);
        CHECK_EQ(step.referenceIndex, stepIndex);
        CHECK_EQ(step.passIndex, stepIndex);
        CHECK_EQ(step.inputGroup, plan.table[stepIndex].inputReuseGroup);
        CHECK_EQ(step.outputGroup, plan.table[stepIndex].outputReuseGroup);
    }

    const std::string csv = formatPostProcessResourceTableCsv(plan);
    const std::string expectedHeader =
        "pass,pass_id,input_target,output_target,reuse_group,input_reuse_group,output_reuse_group,"
        "conflict_copy_id,enabled,planned\n";
    CHECK(csv.compare(0, expectedHeader.size(), expectedHeader) == 0);
    CHECK_EQ(static_cast<uint32_t>(std::count(csv.begin(), csv.end(), '\n')), 51u);

    std::printf("50-level plan: %u logical targets -> %zu reuse groups; CSV rows=%zu\n",
                plan.logicalTargetCount, plan.reuseGroups.size(), plan.table.size());
}

void testSameFrameReadWriteSameTarget()
{
    PostProcessChainDesc chain;
    PostProcessTargetDesc scene = makeTargetDescriptor(1920, 1080);
    scene.id = 0;
    scene.external = true;
    chain.targets.push_back(scene);

    PostProcessTargetDesc shared = makeTargetDescriptor(1920, 1080);
    shared.id = 1;
    chain.targets.push_back(shared);

    PostProcessPassDesc producer;
    producer.id = 1000;
    producer.inputTarget = 0;
    producer.outputTarget = 1;
    producer.enabled = true;
    chain.passes.push_back(producer);

    PostProcessPassDesc conflict;
    conflict.id = 1001;
    conflict.inputTarget = 1;
    conflict.outputTarget = 1;
    conflict.enabled = true;
    chain.passes.push_back(conflict);

    PostProcessChainResourcePlan plan = planPostProcessChain(chain);
    checkPlanValid(plan, "same-frame read/write same target");

    CHECK_EQ(plan.table.size(), 2u);
    CHECK_EQ(plan.copies.size(), 1u);
    CHECK_EQ(plan.executionOrder.size(), 3u);
    CHECK(plan.executionOrder[0].type == PostProcessPlanStepType::Pass);
    CHECK_EQ(plan.executionOrder[0].passIndex, 0u);
    CHECK(plan.executionOrder[1].type == PostProcessPlanStepType::Copy);
    CHECK_EQ(plan.executionOrder[1].referenceIndex, 0u);
    CHECK_EQ(plan.executionOrder[1].passIndex, 1u);
    CHECK(plan.executionOrder[2].type == PostProcessPlanStepType::Pass);
    CHECK_EQ(plan.executionOrder[2].passIndex, 1u);

    const PostProcessResourceTableRow& conflictRow = plan.table[1];
    CHECK_EQ(conflictRow.inputTarget, 1u);
    CHECK_EQ(conflictRow.outputTarget, 1u);
    CHECK_EQ(conflictRow.conflictCopyId, 0u);
    CHECK_NE(conflictRow.inputReuseGroup, conflictRow.outputReuseGroup);
    CHECK_EQ(conflictRow.reuseGroup, conflictRow.outputReuseGroup);
    CHECK_EQ(conflictRow.outputReuseGroup, plan.table[0].outputReuseGroup);

    const PostProcessCopyPlan& copy = plan.copies[0];
    CHECK_EQ(copy.passIndex, 1u);
    CHECK_EQ(copy.sourceTarget, 1u);
    CHECK_EQ(copy.sourceGroup, plan.table[0].outputReuseGroup);
    CHECK_EQ(copy.destinationGroup, conflictRow.inputReuseGroup);
    CHECK_NE(copy.sourceGroup, copy.destinationGroup);
    CHECK_EQ(copy.descriptor.width, 1920u);
    CHECK_EQ(copy.descriptor.height, 1080u);
    CHECK_EQ(plan.reuseGroups.size(), 2u);

    PostProcessChainDesc inPlaceChain = chain;
    inPlaceChain.passes[1].inPlaceSafe = true;
    PostProcessChainResourcePlan inPlacePlan = planPostProcessChain(inPlaceChain);
    checkPlanValid(inPlacePlan, "explicit in-place pass");
    CHECK_EQ(inPlacePlan.copies.size(), 0u);
    CHECK_EQ(inPlacePlan.executionOrder.size(), 2u);
    CHECK_EQ(inPlacePlan.table[1].inputReuseGroup, inPlacePlan.table[1].outputReuseGroup);

    PostProcessChainDesc noCopyChain = chain;
    noCopyChain.options.insertCopiesOnReadWriteConflict = false;
    PostProcessChainResourcePlan unsafePlan = planPostProcessChain(noCopyChain);
    CHECK(!unsafePlan.validation.valid());
    CHECK(unsafePlan.validation.findIssue(PostProcessIssueCode::MissingConflictCopy) != nullptr);
}

void testTargetSizeMismatch()
{
    PostProcessChainDesc chain;

    PostProcessTargetDesc scene = makeTargetDescriptor(1920, 1080);
    scene.id = 0;
    scene.external = true;
    chain.targets.push_back(scene);

    PostProcessTargetDesc fullA = makeTargetDescriptor(1920, 1080);
    fullA.id = 1;
    chain.targets.push_back(fullA);

    PostProcessTargetDesc halfB = makeTargetDescriptor(960, 540);
    halfB.id = 2;
    chain.targets.push_back(halfB);

    PostProcessTargetDesc fullC = makeTargetDescriptor(1920, 1080);
    fullC.id = 3;
    chain.targets.push_back(fullC);

    auto addPass = [&](uint32_t input, uint32_t output)
    {
        PostProcessPassDesc pass;
        pass.id = 1000u + static_cast<uint32_t>(chain.passes.size());
        pass.inputTarget = input;
        pass.outputTarget = output;
        pass.enabled = true;
        chain.passes.push_back(pass);
    };
    addPass(0, 1);
    addPass(1, 2);
    addPass(2, 3);

    PostProcessChainResourcePlan plan = planPostProcessChain(chain);
    checkPlanValid(plan, "mixed target sizes");
    CHECK_EQ(plan.reuseGroups.size(), 2u);

    uint32_t fullGroup = kInvalidPostProcessId;
    uint32_t halfGroup = kInvalidPostProcessId;
    for (const PostProcessReuseGroup& group : plan.reuseGroups)
    {
        if (group.descriptor.width == 1920 && group.descriptor.height == 1080)
        {
            fullGroup = group.id;
        }
        if (group.descriptor.width == 960 && group.descriptor.height == 540)
        {
            halfGroup = group.id;
        }
    }
    CHECK(fullGroup != kInvalidPostProcessId);
    CHECK(halfGroup != kInvalidPostProcessId);

    CHECK_EQ(plan.table[0].outputReuseGroup, fullGroup);
    CHECK_EQ(plan.table[1].inputReuseGroup, fullGroup);
    CHECK_EQ(plan.table[1].outputReuseGroup, halfGroup);
    CHECK_EQ(plan.table[2].inputReuseGroup, halfGroup);
    CHECK_EQ(plan.table[2].outputReuseGroup, fullGroup);
    CHECK_NE(plan.table[0].outputReuseGroup, plan.table[1].outputReuseGroup);

    PostProcessChainResourcePlan corrupted = plan;
    corrupted.reuseGroups[halfGroup].descriptor.width = 1280;
    PostProcessValidationReport report = validatePostProcessChainPlan(chain, corrupted);
    CHECK(!report.valid());
    CHECK(report.findIssue(PostProcessIssueCode::DimensionMismatch) != nullptr);
}

void testDisabledPasses()
{
    PostProcessChainDesc chain = makeLinearChain(50);
    chain.passes[49].enabled = false;

    PostProcessChainResourcePlan plan = planPostProcessChain(chain);
    checkPlanValid(plan, "last pass disabled");

    CHECK_EQ(plan.table.size(), 50u);
    CHECK_EQ(plan.enabledPassCount, 49u);
    CHECK_EQ(plan.disabledPassCount, 1u);
    CHECK_EQ(plan.disabledPassIndices.size(), 1u);
    CHECK_EQ(plan.disabledPassIndices[0], 49u);
    CHECK_EQ(plan.reuseGroups.size(), 2u);
    CHECK_EQ(plan.copies.size(), 0u);
    CHECK_EQ(plan.executionOrder.size(), 49u);

    const PostProcessResourceTableRow& disabledRow = plan.table[49];
    CHECK(!disabledRow.enabled);
    CHECK(!disabledRow.planned);
    CHECK_EQ(disabledRow.reuseGroup, kInvalidPostProcessId);
    CHECK_EQ(disabledRow.inputReuseGroup, kInvalidPostProcessId);
    CHECK_EQ(disabledRow.outputReuseGroup, kInvalidPostProcessId);
    CHECK_EQ(disabledRow.conflictCopyId, kInvalidPostProcessId);
    CHECK(plan.validation.findIssue(PostProcessIssueCode::DisabledPass) != nullptr);

    PostProcessChainDesc brokenChain;
    PostProcessTargetDesc scene = makeTargetDescriptor(1920, 1080);
    scene.id = 0;
    scene.external = true;
    brokenChain.targets.push_back(scene);
    for (uint32_t id = 1; id <= 3; ++id)
    {
        PostProcessTargetDesc target = makeTargetDescriptor(1920, 1080);
        target.id = id;
        brokenChain.targets.push_back(target);
    }

    PostProcessPassDesc first;
    first.id = 1000;
    first.inputTarget = 0;
    first.outputTarget = 1;
    first.enabled = true;
    brokenChain.passes.push_back(first);

    PostProcessPassDesc disabledMiddle;
    disabledMiddle.id = 1001;
    disabledMiddle.inputTarget = 1;
    disabledMiddle.outputTarget = 2;
    disabledMiddle.enabled = false;
    brokenChain.passes.push_back(disabledMiddle);

    PostProcessPassDesc consumer;
    consumer.id = 1002;
    consumer.inputTarget = 2;
    consumer.outputTarget = 3;
    consumer.enabled = true;
    brokenChain.passes.push_back(consumer);

    PostProcessChainResourcePlan brokenPlan = planPostProcessChain(brokenChain);
    CHECK(!brokenPlan.validation.valid());
    CHECK(brokenPlan.validation.findIssue(PostProcessIssueCode::UnresolvedProducer) != nullptr);
    CHECK_EQ(brokenPlan.enabledPassCount, 2u);
    CHECK_EQ(brokenPlan.disabledPassCount, 1u);
}

void testEmptyReuseGroup()
{
    PostProcessChainDesc emptyChain;
    PostProcessChainResourcePlan emptyPlan = planPostProcessChain(emptyChain);
    checkPlanValid(emptyPlan, "empty chain");
    CHECK(emptyPlan.table.empty());
    CHECK(emptyPlan.reuseGroups.empty());
    CHECK(emptyPlan.copies.empty());
    CHECK(emptyPlan.executionOrder.empty());

    PostProcessChainDesc allDisabledChain = makeLinearChain(4);
    for (PostProcessPassDesc& pass : allDisabledChain.passes)
    {
        pass.enabled = false;
    }
    PostProcessChainResourcePlan allDisabledPlan = planPostProcessChain(allDisabledChain);
    checkPlanValid(allDisabledPlan, "all passes disabled");
    CHECK_EQ(allDisabledPlan.table.size(), 4u);
    CHECK(allDisabledPlan.reuseGroups.empty());
    CHECK(allDisabledPlan.executionOrder.empty());
    CHECK_EQ(allDisabledPlan.disabledPassCount, 4u);

    PostProcessChainDesc chain = makeLinearChain(1);
    PostProcessChainResourcePlan validPlan = planPostProcessChain(chain);
    checkPlanValid(validPlan, "single-pass chain");
    CHECK_EQ(validPlan.reuseGroups.size(), 1u);

    PostProcessChainResourcePlan corrupted = validPlan;
    PostProcessReuseGroup emptyGroup;
    emptyGroup.id = static_cast<uint32_t>(corrupted.reuseGroups.size());
    corrupted.reuseGroups.push_back(emptyGroup);

    PostProcessValidationReport report = validatePostProcessChainPlan(chain, corrupted);
    CHECK(!report.valid());
    CHECK(report.findIssue(PostProcessIssueCode::EmptyReuseGroup) != nullptr);
}

void testValidationRejectsOverlappingLifetimes()
{
    PostProcessChainDesc chain = makeLinearChain(3);
    PostProcessChainResourcePlan plan = planPostProcessChain(chain);
    checkPlanValid(plan, "three-level chain");

    PostProcessChainResourcePlan corrupted = plan;
    CHECK(corrupted.reuseGroups[0].members.size() >= 2u);
    corrupted.reuseGroups[0].members[1].firstStep = 0;

    PostProcessValidationReport report = validatePostProcessChainPlan(chain, corrupted);
    CHECK(!report.valid());
    CHECK(report.findIssue(PostProcessIssueCode::OverlappingGroupLifetime) != nullptr);
}

void testPerformanceFiftyLevels()
{
    const PostProcessChainDesc chain = makeLinearChain(50);

    for (uint32_t warmup = 0; warmup < 32; ++warmup)
    {
        PostProcessChainResourcePlan warmupPlan = planPostProcessChain(chain);
        if (!warmupPlan.validation.valid())
        {
            printValidationReport(warmupPlan.validation);
            ++g_failures;
        }
    }

    constexpr uint32_t kRunCount = 201;
    std::vector<double> samplesMilliseconds;
    samplesMilliseconds.reserve(kRunCount);

    for (uint32_t run = 0; run < kRunCount; ++run)
    {
        const double start = nowMilliseconds();
        PostProcessChainResourcePlan plan = planPostProcessChain(chain);
        const double end = nowMilliseconds();
        samplesMilliseconds.push_back(end - start);

        if (!plan.validation.valid())
        {
            printValidationReport(plan.validation);
            ++g_failures;
        }
    }

    std::sort(samplesMilliseconds.begin(), samplesMilliseconds.end());
    const double minimum = samplesMilliseconds.front();
    const double median = samplesMilliseconds[kRunCount / 2u];
    const double p95 = samplesMilliseconds[static_cast<size_t>(kRunCount * 95u / 100u)];
    const double maximum = samplesMilliseconds.back();

    std::printf("50-level planning timing ms: min=%.5f median=%.5f p95=%.5f max=%.5f (gate median/p95 <= 0.30000)\n",
                minimum, median, p95, maximum);

    CHECK(median <= 0.300);
    CHECK(p95 <= 0.300);
}

} // namespace

int main(int argc, char** argv)
{
    bool runPerformance = true;
    for (int argument = 1; argument < argc; ++argument)
    {
        const std::string option = argv[argument];
        if (option == "--test-only")
        {
            runPerformance = false;
        }
        else if (option == "--require-perf")
        {
            runPerformance = true;
        }
    }

    testFiftyLevelReusePlan();
    testSameFrameReadWriteSameTarget();
    testTargetSizeMismatch();
    testDisabledPasses();
    testEmptyReuseGroup();
    testValidationRejectsOverlappingLifetimes();

    if (runPerformance)
    {
        testPerformanceFiftyLevels();
    }

    if (g_failures == 0)
    {
        std::printf("PostProcessResourcePlan checks PASSED\n");
        return 0;
    }

    std::printf("PostProcessResourcePlan checks FAILED with %d failure(s)\n", g_failures);
    return 1;
}
