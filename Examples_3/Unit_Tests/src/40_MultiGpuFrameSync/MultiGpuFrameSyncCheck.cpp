#include "../../../../Common_3/Graphics/MultiGPU/ForgeMultiGpuFrameSync.h"
#include "../../../../Common_3/Graphics/MultiGPU/MultiGpuFrameSync.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace TheForge::MultiGpu;

static int gFailures = 0;

#define CHECK(expression)                                                                                                   \
    do                                                                                                                      \
    {                                                                                                                       \
        if (!(expression))                                                                                                  \
        {                                                                                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expression);                                               \
            ++gFailures;                                                                                                    \
        }                                                                                                                   \
    } while (0)

static bool reportHasIssue(const MGPValidationReport& report, MGPIssueCode code)
{
    for (const MGPValidationIssue& issue : report.issues)
    {
        if (issue.code == code)
        {
            return true;
        }
    }
    return false;
}

struct FakeBackend
{
    std::unordered_map<uint64_t, MGPFenceState> fenceStates;
    std::vector<MGPCopyRequest>                  copyRequests;
    uint64_t                                     nextCopyFence = 0x9000ULL;

    MGPFenceState poll(uint32_t, uint64_t fenceHandle)
    {
        auto it = fenceStates.find(fenceHandle);
        if (it != fenceStates.end())
        {
            return it->second;
        }
        return MGPFenceState::Complete;
    }

    MGPResult submitCopy(const MGPCopyRequest& request, uint64_t* outCopyFence, uint32_t* outCopyFenceGpu)
    {
        copyRequests.push_back(request);
        uint64_t fence = nextCopyFence++;
        fenceStates[fence] = MGPFenceState::Complete;
        if (outCopyFence != nullptr)
        {
            *outCopyFence = fence;
        }
        if (outCopyFenceGpu != nullptr)
        {
            *outCopyFenceGpu = request.sourceGpu;
        }
        return MGPResult::Ok;
    }

    void setFenceState(uint64_t fenceHandle, MGPFenceState state) { fenceStates[fenceHandle] = state; }

    static MGPFenceState pollTrampoline(void* userData, uint32_t gpuIndex, uint64_t fenceHandle)
    {
        return static_cast<FakeBackend*>(userData)->poll(gpuIndex, fenceHandle);
    }

    static MGPResult copyTrampoline(void* userData, const MGPCopyRequest& request, uint64_t* outCopyFence,
                                    uint32_t* outCopyFenceGpu)
    {
        return static_cast<FakeBackend*>(userData)->submitCopy(request, outCopyFence, outCopyFenceGpu);
    }

    MGPBackend backend()
    {
        MGPBackend result{};
        result.userData = this;
        result.pollFence = &pollTrampoline;
        result.submitCopy = &copyTrampoline;
        return result;
    }
};

static MGPConfig makeTestConfig(uint64_t timeoutNs = 1'000'000ULL)
{
    MGPConfig config{};
    config.gpuCount = 2;
    config.fenceTimeoutNs = timeoutNs;
    config.drainTimeoutNs = timeoutNs * 10;
    config.maxTableRows = 65536;
    config.maxTrackedFrames = 1024;
    return config;
}

static void testParityAssignmentAndCrossGpuCopies()
{
    FakeBackend fake;
    MultiGpuFrameSyncScheduler scheduler(makeTestConfig(), fake.backend());

    CHECK(scheduler.registerResource(1001, 4096, 2) == MGPResult::Ok);
    CHECK(scheduler.addReplica(1001, 0, 10, 0x1000ULL) == MGPResult::Ok);
    CHECK(scheduler.addReplica(1001, 1, 11, 0x2000ULL) == MGPResult::Ok);

    for (uint64_t frameId = 0; frameId < 4; ++frameId)
    {
        CHECK(scheduler.beginFrame(frameId) == MGPResult::Ok);
        CHECK(scheduler.declareAccess(frameId, 1001, MGP_ACCESS_READ_WRITE) == MGPResult::Ok);
        CHECK(scheduler.prepareSubmission(frameId) == MGPResult::Ok);
        MGPValidationReport report;
        CHECK(scheduler.validateSubmission(frameId, &report) == MGPResult::Ok);
        CHECK(report.valid);
        CHECK(scheduler.markSubmitted(frameId, static_cast<uint32_t>(frameId & 1ULL), 0x10000ULL + frameId) ==
              MGPResult::Ok);
        CHECK(scheduler.pollFences() == MGPResult::Ok);
    }

    const std::vector<MGPFrameState>& frames = scheduler.frames();
    CHECK(frames.size() == 4);
    CHECK(frames[0].ownerGpu == 0);
    CHECK(frames[1].ownerGpu == 1);
    CHECK(frames[2].ownerGpu == 0);
    CHECK(frames[3].ownerGpu == 1);
    CHECK(scheduler.assignGpu(0) == 0);
    CHECK(scheduler.assignGpu(1) == 1);
    CHECK(scheduler.assignGpu(2) == 0);
    CHECK(scheduler.assignGpu(3) == 1);

    CHECK(scheduler.table().rows.size() == 4);
    CHECK(scheduler.copies().size() == 3);
    CHECK(fake.copyRequests.size() == 3);
    CHECK(scheduler.copies()[0].sourceGpu == 0);
    CHECK(scheduler.copies()[0].destinationGpu == 1);
    CHECK(scheduler.copies()[1].sourceGpu == 1);
    CHECK(scheduler.copies()[1].destinationGpu == 0);
    CHECK(scheduler.copies()[2].sourceGpu == 0);
    CHECK(scheduler.copies()[2].destinationGpu == 1);

    const MGPFrameResourceRow& secondRow = scheduler.table().rows[1];
    CHECK(secondRow.frameId == 1);
    CHECK(secondRow.ownerGpu == 1);
    CHECK(secondRow.resourceId == 1001);
    CHECK(secondRow.sourceReplicaId == 10);
    CHECK(secondRow.destinationReplicaId == 11);
    CHECK(secondRow.copyOperationId == 1);
    CHECK(secondRow.fenceState == MGPFenceState::Complete);

    const std::string csv = scheduler.formatTableCsv();
    CHECK(csv.find("frame_id") != std::string::npos);
    CHECK(csv.find(",1,1,1,2,0,1001,10,11,4096,8192,0x3,1,1,") != std::string::npos);
    std::printf("parity AFR table CSV bytes=%zu copies=%zu\n", csv.size(), scheduler.copies().size());
}

static void testResourceOnlyOnOneGpu()
{
    FakeBackend fake;
    MultiGpuFrameSyncScheduler scheduler(makeTestConfig(), fake.backend());

    CHECK(scheduler.addSingleGpuResource(2001, 1, 0x7000ULL, 2, 1024) == MGPResult::Ok);

    CHECK(scheduler.beginFrame(1) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(1, 2001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(1) == MGPResult::Ok);
    MGPValidationReport okReport;
    CHECK(scheduler.validateSubmission(1, &okReport) == MGPResult::Ok);
    CHECK(okReport.valid);
    CHECK(scheduler.copies().empty());

    const MGPFrameResourceRow& soloRow = scheduler.table().rows[0];
    CHECK(soloRow.ownerGpu == 1);
    CHECK(soloRow.destinationReplicaId == 1);
    CHECK(soloRow.destinationResourceHandle == 0x7000ULL);
    CHECK(scheduler.markSubmitted(1, 1, 0x7100ULL) == MGPResult::Ok);
    CHECK(scheduler.pollFences() == MGPResult::Ok);

    CHECK(scheduler.beginFrame(0) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(0, 2001, MGP_ACCESS_WRITE) == MGPResult::MissingReplica);
    MGPValidationReport missingReport;
    CHECK(scheduler.validateSubmission(0, &missingReport) != MGPResult::Ok);
    CHECK(reportHasIssue(missingReport, MGPIssueCode::ReplicaMissing));
    CHECK(scheduler.copies().empty());

    CHECK(scheduler.addReplica(2001, 0, 0, 0x7001ULL) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(0, 2001, MGP_ACCESS_READ_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(0) == MGPResult::Ok);
    MGPValidationReport recoveredReport;
    CHECK(scheduler.validateSubmission(0, &recoveredReport) == MGPResult::Ok);
    CHECK(recoveredReport.valid);
    CHECK(scheduler.copies().size() == 1);
    CHECK(scheduler.copies()[0].sourceGpu == 1);
    CHECK(scheduler.copies()[0].destinationGpu == 0);
}

static void testFenceWaitTimeout()
{
    FakeBackend fake;
    fake.setFenceState(0x5000ULL, MGPFenceState::Incomplete);
    MGPConfig config = makeTestConfig(120000);
    config.issueCopiesImmediately = false;
    MultiGpuFrameSyncScheduler scheduler(config, fake.backend());
    CHECK(scheduler.registerResource(3001, 128, 1) == MGPResult::Ok);
    CHECK(scheduler.addReplica(3001, 0, 0, 0x3000ULL) == MGPResult::Ok);
    CHECK(scheduler.addReplica(3001, 1, 1, 0x3100ULL) == MGPResult::Ok);

    CHECK(scheduler.beginFrame(0) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(0, 3001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(0) == MGPResult::Ok);
    CHECK(scheduler.markSubmitted(0, 0, 0x5000ULL) == MGPResult::Ok);

    const auto start = std::chrono::high_resolution_clock::now();
    MGPResult timeoutResult = scheduler.waitForFrame(0, 120000);
    const auto end = std::chrono::high_resolution_clock::now();
    const double elapsedMs = std::chrono::duration<double, std::milli>(end - start).count();
    CHECK(timeoutResult == MGPResult::FenceTimeout);
    CHECK(elapsedMs >= 0.05);
    std::printf("fence timeout wait: %.4f ms\n", elapsedMs);

    fake.setFenceState(0x5000ULL, MGPFenceState::Complete);
    CHECK(scheduler.waitForFrame(0, 1'000'000) == MGPResult::Ok);

    FakeBackend dependencyFake;
    dependencyFake.setFenceState(0x6000ULL, MGPFenceState::Incomplete);
    MGPConfig dependencyConfig = makeTestConfig(80000);
    dependencyConfig.issueCopiesImmediately = false;
    MultiGpuFrameSyncScheduler dependencyScheduler(dependencyConfig, dependencyFake.backend());
    CHECK(dependencyScheduler.registerResource(3002, 128, 1) == MGPResult::Ok);
    CHECK(dependencyScheduler.addReplica(3002, 0, 0, 0x3200ULL) == MGPResult::Ok);
    CHECK(dependencyScheduler.addReplica(3002, 1, 1, 0x3300ULL) == MGPResult::Ok);
    CHECK(dependencyScheduler.beginFrame(0) == MGPResult::Ok);
    CHECK(dependencyScheduler.declareAccess(0, 3002, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(dependencyScheduler.prepareSubmission(0) == MGPResult::Ok);
    CHECK(dependencyScheduler.markSubmitted(0, 0, 0x6000ULL) == MGPResult::Ok);

    CHECK(dependencyScheduler.beginFrame(1) == MGPResult::Ok);
    CHECK(dependencyScheduler.declareAccess(1, 3002, MGP_ACCESS_READ_WRITE) == MGPResult::Ok);
    CHECK(dependencyScheduler.prepareSubmission(1, 80000) == MGPResult::FenceTimeout);
    MGPValidationReport timeoutReport;
    CHECK(dependencyScheduler.validateSubmission(1, &timeoutReport) != MGPResult::Ok);
    CHECK(reportHasIssue(timeoutReport, MGPIssueCode::FenceTimeout));
    CHECK(dependencyScheduler.table().rows.back().rowState == MGPRowState::TimedOut);

    dependencyFake.setFenceState(0x6000ULL, MGPFenceState::Complete);
    CHECK(dependencyScheduler.prepareSubmission(1, 1'000'000) == MGPResult::Ok);
    MGPValidationReport recoveredReport;
    CHECK(dependencyScheduler.validateSubmission(1, &recoveredReport) == MGPResult::Ok);
    CHECK(recoveredReport.valid);
}

static void testConcurrentGpuWriteConflict()
{
    FakeBackend fake;
    fake.setFenceState(0x8000ULL, MGPFenceState::Incomplete);
    MGPConfig config = makeTestConfig();
    config.resolveDependencies = false;
    config.issueCopiesImmediately = false;
    config.waitDependencies = false;
    MultiGpuFrameSyncScheduler scheduler(config, fake.backend());

    CHECK(scheduler.registerResource(4001, 256, 2) == MGPResult::Ok);
    CHECK(scheduler.addReplica(4001, 0, 0, 0x4000ULL) == MGPResult::Ok);
    CHECK(scheduler.addReplica(4001, 1, 1, 0x4100ULL) == MGPResult::Ok);

    CHECK(scheduler.beginFrame(0) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(0, 4001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(0) == MGPResult::Ok);
    CHECK(scheduler.markSubmitted(0, 0, 0x8000ULL) == MGPResult::Ok);

    CHECK(scheduler.beginFrame(1) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(1, 4001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(1) == MGPResult::Ok);

    MGPValidationReport report;
    MGPResult result = scheduler.validateSubmission(1, &report);
    CHECK(result == MGPResult::ConflictConcurrentWrite);
    CHECK(reportHasIssue(report, MGPIssueCode::ConcurrentWrite));
    CHECK(scheduler.lastReport().errorCount >= 1);
}

static void testGpuCountChanges()
{
    FakeBackend fake;
    fake.setFenceState(0xA000ULL, MGPFenceState::Incomplete);
    MGPConfig config = makeTestConfig(200000);
    MultiGpuFrameSyncScheduler scheduler(config, fake.backend());

    CHECK(scheduler.registerResource(5001, 512, 2) == MGPResult::Ok);
    CHECK(scheduler.addReplica(5001, 0, 0, 0x5000ULL) == MGPResult::Ok);
    CHECK(scheduler.addReplica(5001, 1, 1, 0x5100ULL) == MGPResult::Ok);

    for (uint64_t frameId = 0; frameId < 2; ++frameId)
    {
        CHECK(scheduler.beginFrame(frameId) == MGPResult::Ok);
        CHECK(scheduler.declareAccess(frameId, 5001, MGP_ACCESS_READ_WRITE) == MGPResult::Ok);
        CHECK(scheduler.prepareSubmission(frameId) == MGPResult::Ok);
        CHECK(scheduler.validateSubmission(frameId) == MGPResult::Ok);
        CHECK(scheduler.markSubmitted(frameId, static_cast<uint32_t>(frameId), 0xB000ULL + frameId) ==
              MGPResult::Ok);
        CHECK(scheduler.pollFences() == MGPResult::Ok);
    }

    CHECK(scheduler.beginFrame(2) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(2, 5001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(2) == MGPResult::Ok);
    CHECK(scheduler.markSubmitted(2, 0, 0xA000ULL) == MGPResult::Ok);

    CHECK(scheduler.setGpuCount(1, 200000) == MGPResult::FenceTimeout);
    CHECK(scheduler.gpuCount() == 2);
    CHECK(scheduler.gpuGeneration() == 0);
    CHECK(scheduler.frames().size() == 3);

    fake.setFenceState(0xA000ULL, MGPFenceState::Complete);
    CHECK(scheduler.setGpuCount(1, 1'000'000) == MGPResult::Ok);
    CHECK(scheduler.gpuCount() == 1);
    CHECK(scheduler.gpuGeneration() == 1);
    CHECK(scheduler.table().empty());
    CHECK(scheduler.frames().empty());

    CHECK(scheduler.beginFrame(10) == MGPResult::Ok);
    CHECK(scheduler.assignGpu(10) == 0);
    CHECK(scheduler.beginFrame(11) == MGPResult::Ok);
    CHECK(scheduler.assignGpu(11) == 0);

    CHECK(scheduler.setGpuCount(2, 1'000'000) == MGPResult::Ok);
    CHECK(scheduler.gpuCount() == 2);
    CHECK(scheduler.gpuGeneration() == 2);
    CHECK(scheduler.beginFrame(20) == MGPResult::Ok);
    CHECK(scheduler.assignGpu(20) == 0);
    CHECK(scheduler.beginFrame(21) == MGPResult::Ok);
    CHECK(scheduler.assignGpu(21) == 1);

    CHECK(scheduler.setGpuCount(0) == MGPResult::GpuCountInvalid);
    CHECK(scheduler.gpuCount() == 2);
    CHECK(scheduler.setGpuCount(5) == MGPResult::GpuCountInvalid);
    CHECK(scheduler.gpuCount() == 2);
}

static void testTamperedTableAudit()
{
    MultiGpuFrameSyncScheduler scheduler(makeTestConfig(), MGPBackend{});
    MGPFrameResourceRow& row = scheduler.table().rows.emplace_back();
    row.frameId = 999;
    row.ownerGpu = 9;
    row.gpuCountAtFrame = 2;
    row.gpuGeneration = 0;
    row.resourceId = 9999;
    row.rowState = MGPRowState::Planned;

    MGPValidationReport report;
    CHECK(scheduler.validateTable(&report) != MGPResult::Ok);
    CHECK(reportHasIssue(report, MGPIssueCode::InvalidGpuAssignment));
    CHECK(reportHasIssue(report, MGPIssueCode::ResourceMissing));
}

static void testPerformanceBudget(bool requirePerf)
{
    FakeBackend fake;
    MGPConfig config = makeTestConfig(1'000'000);
    MultiGpuFrameSyncScheduler scheduler(config, fake.backend());

    constexpr uint32_t kResourceCount = 64;
    for (uint32_t resourceId = 1; resourceId <= kResourceCount; ++resourceId)
    {
        CHECK(scheduler.registerResource(resourceId, 65536, 2) == MGPResult::Ok);
        CHECK(scheduler.addReplica(resourceId, 0, resourceId, 0x10000ULL + resourceId) == MGPResult::Ok);
        CHECK(scheduler.addReplica(resourceId, 1, resourceId + 1000, 0x20000ULL + resourceId) == MGPResult::Ok);
    }

    auto planFrame = [&](uint64_t frameId)
    {
        CHECK(scheduler.beginFrame(frameId) == MGPResult::Ok);
        for (uint32_t resourceId = 1; resourceId <= kResourceCount; ++resourceId)
        {
            CHECK(scheduler.declareAccess(frameId, resourceId, MGP_ACCESS_READ_WRITE) == MGPResult::Ok);
        }
        CHECK(scheduler.prepareSubmission(frameId) == MGPResult::Ok);
    };

    for (uint64_t frameId = 0; frameId < 32; ++frameId)
    {
        planFrame(frameId);
        MGPValidationReport warmupReport;
        CHECK(scheduler.validateSubmission(frameId, &warmupReport) == MGPResult::Ok);
        CHECK(scheduler.markSubmitted(frameId, static_cast<uint32_t>(frameId & 1ULL), 0x400000ULL + frameId) ==
              MGPResult::Ok);
        CHECK(scheduler.pollFences() == MGPResult::Ok);
    }

    const uint32_t sampleCount = requirePerf ? 513u : 129u;
    std::vector<uint64_t> samples;
    samples.reserve(sampleCount);
    uint64_t sum = 0;
    uint64_t maximum = 0;
    for (uint32_t i = 0; i < sampleCount; ++i)
    {
        const uint64_t frameId = 1000ULL + i;
        planFrame(frameId);
        MGPValidationReport report;
        const auto start = std::chrono::high_resolution_clock::now();
        MGPResult validationResult = scheduler.validateSubmission(frameId, &report);
        const auto end = std::chrono::high_resolution_clock::now();
        CHECK(validationResult == MGPResult::Ok);
        CHECK(report.valid);
        uint64_t elapsed = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        samples.push_back(elapsed);
        sum += elapsed;
        maximum = std::max(maximum, elapsed);
        CHECK(scheduler.markSubmitted(frameId, static_cast<uint32_t>(frameId & 1ULL), 0x400000ULL + frameId) ==
              MGPResult::Ok);
        CHECK(scheduler.pollFences() == MGPResult::Ok);
    }
    std::sort(samples.begin(), samples.end());
    auto percentile = [&](double fraction) -> uint64_t
    {
        size_t index = static_cast<size_t>(fraction * static_cast<double>(samples.size() - 1));
        return samples[index];
    };
    uint64_t median = percentile(0.50);
    uint64_t p95 = percentile(0.95);
    std::printf("pre-submit table validation: resources=%u samples=%u min=%llu median=%llu p95=%llu max=%llu ns "
                "budget=%llu ns\n",
                kResourceCount, sampleCount,
                static_cast<unsigned long long>(samples.front()),
                static_cast<unsigned long long>(median), static_cast<unsigned long long>(p95),
                static_cast<unsigned long long>(maximum),
                static_cast<unsigned long long>(kFrameSyncBudgetNs));
    CHECK(maximum <= kFrameSyncBudgetNs);
    if (requirePerf)
    {
        CHECK(median <= kFrameSyncBudgetNs);
        CHECK(p95 <= kFrameSyncBudgetNs);
    }
    std::printf("validation average=%.3f us copies=%zu table_rows=%zu\n",
                static_cast<double>(sum) / static_cast<double>(samples.size()) / 1000.0,
                scheduler.copies().size(), scheduler.table().rows.size());
    std::printf("scheduler phases: plan_max=%llu validate_max=%llu wait_max=%llu budget_violations=%llu\n",
                static_cast<unsigned long long>(scheduler.metrics().planNsMax),
                static_cast<unsigned long long>(scheduler.metrics().validateNsMax),
                static_cast<unsigned long long>(scheduler.metrics().waitNsMax),
                static_cast<unsigned long long>(scheduler.metrics().budgetViolations));
}

std::unordered_map<uint64_t, FenceStatus> gForgeFenceStatus;

extern "C" void getFenceStatus(Renderer* pRenderer, Fence* pFence, FenceStatus* pFenceStatus)
{
    (void)pRenderer;
    auto it = gForgeFenceStatus.find(reinterpret_cast<uint64_t>(pFence));
    *pFenceStatus = it == gForgeFenceStatus.end() ? FENCE_STATUS_INCOMPLETE : it->second;
}

static void testForgeAdapterContract()
{
    Fence forgeFence{};
    gForgeFenceStatus[reinterpret_cast<uint64_t>(&forgeFence)] = FENCE_STATUS_COMPLETE;

    MGPForgeBackendContext context{};
    context.rendererCount = 1;
    context.pRenderers[0] = reinterpret_cast<Renderer*>(0x1);
    MGPBackend backend = makeForgeBackend(context);
    MultiGpuFrameSyncScheduler scheduler(makeTestConfig(), backend);

    CHECK(scheduler.addSingleGpuResource(6001, 1, 0x6000ULL) == MGPResult::Ok);
    CHECK(scheduler.beginFrame(1) == MGPResult::Ok);
    CHECK(scheduler.declareAccess(1, 6001, MGP_ACCESS_WRITE) == MGPResult::Ok);
    CHECK(scheduler.prepareSubmission(1) == MGPResult::Ok);
    CHECK(scheduler.validateSubmission(1) == MGPResult::Ok);
    CHECK(scheduler.markSubmitted(1, 1, mgpForgeFenceHandle(&forgeFence)) == MGPResult::Ok);
    CHECK(scheduler.pollFences() == MGPResult::Ok);
    CHECK(scheduler.frames()[0].fenceState == MGPFenceState::Complete);
}

static void printDemoTable()
{
    FakeBackend fake;
    MultiGpuFrameSyncScheduler scheduler(makeTestConfig(), fake.backend());
    scheduler.registerResource(7001, 1920 * 1080 * 4, 2);
    scheduler.addReplica(7001, 0, 0, 0x70000000ULL);
    scheduler.addReplica(7001, 1, 1, 0x71000000ULL);
    scheduler.registerResource(7002, 4096, 1);
    scheduler.addReplica(7002, 0, 0, 0x72000000ULL);
    scheduler.addReplica(7002, 1, 1, 0x73000000ULL);

    for (uint64_t frameId = 0; frameId < 4; ++frameId)
    {
        scheduler.beginFrame(frameId);
        scheduler.declareAccess(frameId, 7001, MGP_ACCESS_READ_WRITE);
        scheduler.declareAccess(frameId, 7002, MGP_ACCESS_READ_WRITE);
        scheduler.prepareSubmission(frameId);
        scheduler.validateSubmission(frameId);
        scheduler.markSubmitted(frameId, static_cast<uint32_t>(frameId & 1ULL), 0x74000000ULL + frameId);
        scheduler.pollFences();
    }
    std::printf("%s", scheduler.formatTableCsv().c_str());
}

int main(int argc, char** argv)
{
    bool requirePerf = false;
    bool printTable = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--require-perf")
        {
            requirePerf = true;
        }
        else if (std::string(argv[i]) == "--print-table")
        {
            printTable = true;
        }
    }

    if (printTable)
    {
        printDemoTable();
        return gFailures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    testParityAssignmentAndCrossGpuCopies();
    testResourceOnlyOnOneGpu();
    testFenceWaitTimeout();
    testConcurrentGpuWriteConflict();
    testGpuCountChanges();
    testTamperedTableAudit();
    testForgeAdapterContract();
    testPerformanceBudget(requirePerf);

    if (gFailures != 0)
    {
        std::printf("Multi-GPU frame sync checks FAILED with %d failure(s)\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("All Multi-GPU frame sync checks passed\n");
    return EXIT_SUCCESS;
}
