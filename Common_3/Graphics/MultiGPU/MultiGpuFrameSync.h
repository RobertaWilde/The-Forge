#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace TheForge
{
namespace MultiGpu
{

constexpr uint32_t kMaxGpus = 4u;
constexpr uint32_t kInvalidId = 0xFFFFFFFFu;
constexpr uint64_t kInvalidFrameId = 0xFFFFFFFFFFFFFFFFULL;
constexpr uint64_t kInvalidHandle = 0ULL;
constexpr uint64_t kWaitForeverNs = 0xFFFFFFFFFFFFFFFFULL;
constexpr uint64_t kFrameSyncBudgetNs = 500000ULL;

constexpr uint32_t MGP_ACCESS_NONE = 0u;
constexpr uint32_t MGP_ACCESS_READ = 1u << 0;
constexpr uint32_t MGP_ACCESS_WRITE = 1u << 1;
constexpr uint32_t MGP_ACCESS_READ_WRITE = MGP_ACCESS_READ | MGP_ACCESS_WRITE;

enum class MGPResult : uint32_t
{
    Ok = 0,
    InvalidArgument,
    NotInitialized,
    GpuCountInvalid,
    MissingResource,
    MissingReplica,
    DuplicateFrame,
    FrameNotFound,
    FenceTimeout,
    FenceError,
    CopyFailed,
    ConflictConcurrentWrite,
    ConflictReadWrite,
    TableInvalid,
    BackendMissing,
    CapacityExceeded,
    InternalError,
};

enum class MGPGpuAssignmentPolicy : uint32_t
{
    ParityAlternating = 0,
    RoundRobin = 1,
    FixedPrimary = 2,
};

enum class MGPFenceState : uint8_t
{
    Unknown = 0,
    NotSubmitted,
    Incomplete,
    Complete,
    Error,
    Timeout,
};

enum class MGPRowState : uint8_t
{
    Planned = 0,
    SyncReady,
    CopyIssued,
    WaitingFence,
    ReadyToSubmit,
    Submitted,
    Completed,
    Retired,
    TimedOut,
    Conflict,
    Invalid,
};

enum class MGPIssueCode : uint32_t
{
    NoIssue = 0,
    InvalidGpuAssignment,
    GpuGenerationMismatch,
    ResourceMissing,
    ReplicaMissing,
    DuplicateRow,
    FenceMissing,
    FenceTimeout,
    FenceError,
    ConcurrentWrite,
    ReadWriteHazard,
    DependencyMissing,
    CopyFailed,
    GpuCountChangeWhileBusy,
    InvalidTable,
};

enum class MGPSeverity : uint8_t
{
    Info = 0,
    Warning,
    Error,
};

struct MGPConfig
{
    uint32_t                    gpuCount = 2;
    MGPGpuAssignmentPolicy      assignmentPolicy = MGPGpuAssignmentPolicy::ParityAlternating;
    uint64_t                    fenceTimeoutNs = 1'000'000ULL;
    uint64_t                    drainTimeoutNs = 5'000'000ULL;
    uint32_t                    maxTrackedFrames = 1024;
    uint32_t                    maxTableRows = 65536;
    bool                        resolveDependencies = true;
    bool                        issueCopiesImmediately = true;
    bool                        waitDependencies = true;
    bool                        detectConflicts = true;
    bool                        pollFences = true;
};

struct MGPCopyRequest;
using MGPNowFn = uint64_t (*)(void* userData);
using MGPFencePollFn = MGPFenceState (*)(void* userData, uint32_t gpuIndex, uint64_t fenceHandle);
using MGPFenceWaitFn = MGPResult (*)(void* userData, uint32_t gpuIndex, uint64_t fenceHandle, uint64_t timeoutNs);
using MGPCopySubmitFn = MGPResult (*)(void* userData, const MGPCopyRequest& request, uint64_t* outCopyFence,
                                      uint32_t* outCopyFenceGpu);

struct MGPBackend
{
    void*             userData = nullptr;
    MGPNowFn          nowNs = nullptr;
    MGPFencePollFn    pollFence = nullptr;
    MGPFenceWaitFn    waitFence = nullptr;
    MGPCopySubmitFn   submitCopy = nullptr;
};

struct MGPCopyRequest
{
    uint32_t copyId = kInvalidId;
    uint64_t frameId = kInvalidFrameId;
    uint32_t resourceId = kInvalidId;
    uint32_t resourceKind = 0;
    uint64_t sizeBytes = 0;
    uint32_t sourceGpu = 0;
    uint32_t sourceReplicaId = kInvalidId;
    uint64_t sourceResource = kInvalidHandle;
    uint32_t destinationGpu = 0;
    uint32_t destinationReplicaId = kInvalidId;
    uint64_t destinationResource = kInvalidHandle;
    uint32_t dependencyGpu = 0;
    uint64_t dependencyFence = kInvalidHandle;
};

struct MGPCopyOperation
{
    uint32_t        copyId = kInvalidId;
    uint64_t        frameId = kInvalidFrameId;
    uint32_t        resourceId = kInvalidId;
    uint32_t        resourceKind = 0;
    uint64_t        sizeBytes = 0;
    uint32_t        sourceGpu = 0;
    uint32_t        sourceReplicaId = kInvalidId;
    uint64_t        sourceHandle = kInvalidHandle;
    uint32_t        destinationGpu = 0;
    uint32_t        destinationReplicaId = kInvalidId;
    uint64_t        destinationHandle = kInvalidHandle;
    uint32_t        dependencyGpu = 0;
    uint64_t        dependencyFence = kInvalidHandle;
    uint32_t        copyFenceGpu = 0;
    uint64_t        copyFence = kInvalidHandle;
    MGPFenceState   fenceState = MGPFenceState::Unknown;
    MGPRowState     state = MGPRowState::Planned;
};

// One auditable row for: frame -> owning GPU -> resource replica -> fence state.
struct MGPFrameResourceRow
{
    uint64_t        rowId = 0;
    uint64_t        frameId = kInvalidFrameId;
    uint32_t        frameParity = 0;
    uint32_t        ownerGpu = 0;
    uint32_t        gpuCountAtFrame = 0;
    uint32_t        gpuGeneration = 0;

    uint32_t        resourceId = kInvalidId;
    uint32_t        sourceReplicaId = kInvalidId;
    uint32_t        destinationReplicaId = kInvalidId;
    uint64_t        sourceResourceHandle = kInvalidHandle;
    uint64_t        destinationResourceHandle = kInvalidHandle;

    uint32_t        accessMask = MGP_ACCESS_NONE;
    uint32_t        copyOperationId = kInvalidId;

    uint32_t        dependencyCount = 0;
    uint32_t        dependencyGpus[2] = { 0, 0 };
    uint64_t        dependencyFrameIds[2] = { kInvalidFrameId, kInvalidFrameId };
    uint64_t        dependencyFences[2] = { kInvalidHandle, kInvalidHandle };

    uint32_t        fenceGpu = 0;
    uint64_t        fenceHandle = kInvalidHandle;
    MGPFenceState   fenceState = MGPFenceState::Unknown;
    MGPRowState     rowState = MGPRowState::Planned;
    MGPIssueCode    issueCode = MGPIssueCode::NoIssue;
};

struct MGPFrameSyncTable
{
    std::vector<MGPFrameResourceRow> rows;

    void clear() { rows.clear(); }
    size_t size() const { return rows.size(); }
    bool empty() const { return rows.empty(); }
};

struct MGPResourceReplica
{
    uint32_t gpu = kInvalidId;
    uint32_t replicaId = kInvalidId;
    uint64_t handle = kInvalidHandle;
    bool     exists = false;
};

struct MGPResource
{
    uint32_t                      id = kInvalidId;
    uint32_t                      kind = 0;
    uint64_t                      sizeBytes = 0;
    std::array<MGPResourceReplica, kMaxGpus> replicas{};
    uint32_t                      replicaCount = 0;
    uint64_t                      lastWriteFrame = kInvalidFrameId;
    uint32_t                      lastWriteGpu = kInvalidId;
    uint32_t                      lastWriteFenceGpu = 0;
    uint64_t                      lastWriteFence = kInvalidHandle;
};

struct MGPFrameState
{
    uint64_t      frameId = kInvalidFrameId;
    uint32_t      ownerGpu = 0;
    uint32_t      gpuCount = 0;
    uint32_t      generation = 0;
    MGPRowState   state = MGPRowState::Planned;
    uint32_t      fenceGpu = 0;
    uint64_t      frameFence = kInvalidHandle;
    MGPFenceState fenceState = MGPFenceState::Unknown;
    std::vector<uint32_t> rowIndices;
};

struct MGPValidationIssue
{
    MGPIssueCode code = MGPIssueCode::NoIssue;
    MGPSeverity  severity = MGPSeverity::Error;
    uint64_t     frameId = kInvalidFrameId;
    uint32_t     rowIndex = kInvalidId;
    uint32_t     resourceId = kInvalidId;
    uint32_t     gpuIndex = kInvalidId;
    std::string  message;
};

struct MGPValidationReport
{
    bool                            valid = true;
    uint32_t                        errorCount = 0;
    uint32_t                        warningCount = 0;
    std::vector<MGPValidationIssue> issues;

    void addIssue(MGPIssueCode code, MGPSeverity severity, uint64_t frameId, uint32_t rowIndex, uint32_t resourceId,
                  uint32_t gpuIndex, const std::string& message)
    {
        issues.push_back({ code, severity, frameId, rowIndex, resourceId, gpuIndex, message });
        if (severity == MGPSeverity::Error)
        {
            ++errorCount;
            valid = false;
        }
        else
        {
            ++warningCount;
        }
    }

    void error(MGPIssueCode code, uint64_t frameId, uint32_t rowIndex, uint32_t resourceId, uint32_t gpuIndex,
               const std::string& message)
    {
        addIssue(code, MGPSeverity::Error, frameId, rowIndex, resourceId, gpuIndex, message);
    }

    std::string toString() const;
};

struct MGPSyncMetrics
{
    uint64_t frameCount = 0;
    uint64_t planNsTotal = 0;
    uint64_t validateNsTotal = 0;
    uint64_t waitNsTotal = 0;
    uint64_t planNsMax = 0;
    uint64_t validateNsMax = 0;
    uint64_t waitNsMax = 0;
    uint64_t budgetViolations = 0;
};

inline const char* mgpResultName(MGPResult result)
{
    switch (result)
    {
    case MGPResult::Ok: return "Ok";
    case MGPResult::InvalidArgument: return "InvalidArgument";
    case MGPResult::NotInitialized: return "NotInitialized";
    case MGPResult::GpuCountInvalid: return "GpuCountInvalid";
    case MGPResult::MissingResource: return "MissingResource";
    case MGPResult::MissingReplica: return "MissingReplica";
    case MGPResult::DuplicateFrame: return "DuplicateFrame";
    case MGPResult::FrameNotFound: return "FrameNotFound";
    case MGPResult::FenceTimeout: return "FenceTimeout";
    case MGPResult::FenceError: return "FenceError";
    case MGPResult::CopyFailed: return "CopyFailed";
    case MGPResult::ConflictConcurrentWrite: return "ConflictConcurrentWrite";
    case MGPResult::ConflictReadWrite: return "ConflictReadWrite";
    case MGPResult::TableInvalid: return "TableInvalid";
    case MGPResult::BackendMissing: return "BackendMissing";
    case MGPResult::CapacityExceeded: return "CapacityExceeded";
    case MGPResult::InternalError: return "InternalError";
    }
    return "Unknown";
}

inline const char* mgpFenceStateName(MGPFenceState state)
{
    switch (state)
    {
    case MGPFenceState::Unknown: return "Unknown";
    case MGPFenceState::NotSubmitted: return "NotSubmitted";
    case MGPFenceState::Incomplete: return "Incomplete";
    case MGPFenceState::Complete: return "Complete";
    case MGPFenceState::Error: return "Error";
    case MGPFenceState::Timeout: return "Timeout";
    }
    return "Unknown";
}

inline const char* mgpRowStateName(MGPRowState state)
{
    switch (state)
    {
    case MGPRowState::Planned: return "Planned";
    case MGPRowState::SyncReady: return "SyncReady";
    case MGPRowState::CopyIssued: return "CopyIssued";
    case MGPRowState::WaitingFence: return "WaitingFence";
    case MGPRowState::ReadyToSubmit: return "ReadyToSubmit";
    case MGPRowState::Submitted: return "Submitted";
    case MGPRowState::Completed: return "Completed";
    case MGPRowState::Retired: return "Retired";
    case MGPRowState::TimedOut: return "TimedOut";
    case MGPRowState::Conflict: return "Conflict";
    case MGPRowState::Invalid: return "Invalid";
    }
    return "Unknown";
}

inline const char* mgpIssueCodeName(MGPIssueCode code)
{
    switch (code)
    {
    case MGPIssueCode::NoIssue: return "None";
    case MGPIssueCode::InvalidGpuAssignment: return "InvalidGpuAssignment";
    case MGPIssueCode::GpuGenerationMismatch: return "GpuGenerationMismatch";
    case MGPIssueCode::ResourceMissing: return "ResourceMissing";
    case MGPIssueCode::ReplicaMissing: return "ReplicaMissing";
    case MGPIssueCode::DuplicateRow: return "DuplicateRow";
    case MGPIssueCode::FenceMissing: return "FenceMissing";
    case MGPIssueCode::FenceTimeout: return "FenceTimeout";
    case MGPIssueCode::FenceError: return "FenceError";
    case MGPIssueCode::ConcurrentWrite: return "ConcurrentWrite";
    case MGPIssueCode::ReadWriteHazard: return "ReadWriteHazard";
    case MGPIssueCode::DependencyMissing: return "DependencyMissing";
    case MGPIssueCode::CopyFailed: return "CopyFailed";
    case MGPIssueCode::GpuCountChangeWhileBusy: return "GpuCountChangeWhileBusy";
    case MGPIssueCode::InvalidTable: return "InvalidTable";
    }
    return "Unknown";
}

inline uint32_t mgpAssignGpuForFrame(uint64_t frameId, uint32_t gpuCount, MGPGpuAssignmentPolicy policy)
{
    if (gpuCount <= 1u)
    {
        return 0;
    }
    switch (policy)
    {
    case MGPGpuAssignmentPolicy::ParityAlternating: return static_cast<uint32_t>(frameId & 1ULL);
    case MGPGpuAssignmentPolicy::RoundRobin: return static_cast<uint32_t>(frameId % gpuCount);
    case MGPGpuAssignmentPolicy::FixedPrimary: return 0;
    }
    return 0;
}

inline std::string MGPValidationReport::toString() const
{
    std::string result = "MGP validation: ";
    result += valid ? "OK" : "FAILED";
    result += " errors=" + std::to_string(errorCount) + " warnings=" + std::to_string(warningCount) + "\n";
    for (const MGPValidationIssue& issue : issues)
    {
        result += "  - ";
        result += mgpIssueCodeName(issue.code);
        result += " frame=" + std::to_string(issue.frameId) + " row=" + std::to_string(issue.rowIndex) +
                  " resource=" + std::to_string(issue.resourceId) + " gpu=" + std::to_string(issue.gpuIndex) + ": " +
                  issue.message + "\n";
    }
    return result;
}

class MultiGpuFrameSyncScheduler
{
public:
    MultiGpuFrameSyncScheduler() { configure(MGPConfig{}); }

    MultiGpuFrameSyncScheduler(const MGPConfig& config, const MGPBackend& backend = MGPBackend{})
    {
        m_backend = backend;
        configure(config);
    }

    MGPResult configure(const MGPConfig& config)
    {
        if (config.gpuCount < 1u || config.gpuCount > kMaxGpus)
        {
            return fail(MGPResult::GpuCountInvalid, "gpuCount must be in [1,4]");
        }
        m_config = config;
        m_config.gpuCount = config.gpuCount;
        m_table.rows.reserve(m_config.maxTableRows);
        m_copies.reserve(m_config.maxTableRows);
        m_frames.reserve(m_config.maxTrackedFrames);
        m_activeRows.reserve(m_config.maxTableRows);
        m_initialized = true;
        return succeed();
    }

    void setBackend(const MGPBackend& backend) { m_backend = backend; }
    const MGPConfig& config() const { return m_config; }
    const MGPBackend& backend() const { return m_backend; }
    uint32_t gpuCount() const { return m_config.gpuCount; }
    uint32_t gpuGeneration() const { return m_generation; }
    uint32_t assignGpu(uint64_t frameId) const
    {
        return mgpAssignGpuForFrame(frameId, m_config.gpuCount, m_config.assignmentPolicy);
    }

    MGPFrameSyncTable& table() { return m_table; }
    const MGPFrameSyncTable& table() const { return m_table; }
    const std::vector<MGPCopyOperation>& copies() const { return m_copies; }
    const std::vector<MGPFrameState>& frames() const { return m_frames; }
    const MGPValidationReport& lastReport() const { return m_lastReport; }
    const MGPSyncMetrics& metrics() const { return m_metrics; }
    MGPResult lastResult() const { return m_lastResult; }
    const std::string& lastMessage() const { return m_lastMessage; }

    MGPResult registerResource(uint32_t resourceId, uint64_t sizeBytes = 0, uint32_t kind = 0)
    {
        if (resourceId == kInvalidId)
        {
            return fail(MGPResult::InvalidArgument, "resourceId is invalid");
        }
        MGPResource& resource = m_resources[resourceId];
        resource.id = resourceId;
        resource.sizeBytes = sizeBytes;
        resource.kind = kind;
        return succeed();
    }

    MGPResult addReplica(uint32_t resourceId, uint32_t gpuIndex, uint32_t replicaId, uint64_t resourceHandle)
    {
        MGPResource* resource = findResource(resourceId);
        if (resource == nullptr)
        {
            return fail(MGPResult::MissingResource, "resource is not registered");
        }
        if (gpuIndex >= kMaxGpus)
        {
            return fail(MGPResult::InvalidArgument, "gpuIndex must be in [0,3]");
        }
        MGPResourceReplica& replica = resource->replicas[gpuIndex];
        replica.gpu = gpuIndex;
        replica.exists = true;
        replica.handle = resourceHandle;
        if (replicaId != kInvalidId)
        {
            replica.replicaId = replicaId;
        }
        else if (replica.replicaId == kInvalidId)
        {
            replica.replicaId = gpuIndex;
        }
        resource->replicaCount = 0;
        for (const MGPResourceReplica& candidate : resource->replicas)
        {
            if (candidate.exists)
            {
                ++resource->replicaCount;
            }
        }
        return succeed();
    }

    MGPResult addSingleGpuResource(uint32_t resourceId, uint32_t gpuIndex, uint64_t resourceHandle,
                                   uint32_t kind = 0, uint64_t sizeBytes = 0)
    {
        MGPResult result = registerResource(resourceId, sizeBytes, kind);
        if (result != MGPResult::Ok)
        {
            return result;
        }
        return addReplica(resourceId, gpuIndex, gpuIndex, resourceHandle);
    }

    MGPResult beginFrame(uint64_t frameId)
    {
        if (!m_initialized)
        {
            return fail(MGPResult::NotInitialized, "scheduler is not configured");
        }
        if (frameId == kInvalidFrameId)
        {
            return fail(MGPResult::InvalidArgument, "frameId is invalid");
        }
        if (findFrame(frameId) != nullptr)
        {
            return fail(MGPResult::DuplicateFrame, "frameId was already begun");
        }
        MGPFrameState frame{};
        frame.frameId = frameId;
        frame.ownerGpu = assignGpu(frameId);
        frame.gpuCount = m_config.gpuCount;
        frame.generation = m_generation;
        frame.state = MGPRowState::Planned;
        m_frames.push_back(frame);
        return succeed();
    }

    MGPResult declareAccess(uint64_t frameId, uint32_t resourceId, uint32_t accessMask,
                             uint64_t localReplicaHandle = kInvalidHandle, uint32_t localReplicaId = kInvalidId)
    {
        MGPFrameState* frame = findFrame(frameId);
        if (frame == nullptr)
        {
            return fail(MGPResult::FrameNotFound, "frame was not begun");
        }
        MGPResource* resource = findResource(resourceId);
        if (resource == nullptr)
        {
            return fail(MGPResult::MissingResource, "resource is not registered");
        }
        accessMask &= MGP_ACCESS_READ_WRITE;
        if (accessMask == MGP_ACCESS_NONE)
        {
            return fail(MGPResult::InvalidArgument, "accessMask contains no read/write bit");
        }

        const MGPResourceReplica* replica = findReplica(*resource, frame->ownerGpu);
        if (localReplicaHandle != kInvalidHandle)
        {
            MGPResourceReplica& local = resource->replicas[frame->ownerGpu];
            local.gpu = frame->ownerGpu;
            local.exists = true;
            local.handle = localReplicaHandle;
            if (localReplicaId != kInvalidId)
            {
                local.replicaId = localReplicaId;
            }
            else if (local.replicaId == kInvalidId)
            {
                local.replicaId = frame->ownerGpu;
            }
            replica = &local;
        }

        MGPFrameResourceRow* existing = nullptr;
        for (uint32_t rowIndex : frame->rowIndices)
        {
            if (m_table.rows[rowIndex].resourceId == resourceId)
            {
                existing = &m_table.rows[rowIndex];
                break;
            }
        }

        if (existing != nullptr)
        {
            existing->accessMask |= accessMask;
            existing->rowState = MGPRowState::Planned;
            existing->issueCode = MGPIssueCode::NoIssue;
            if (replica != nullptr)
            {
                existing->destinationReplicaId = replica->replicaId;
                existing->destinationResourceHandle = replica->handle;
            }
            return succeed();
        }

        if (m_table.rows.size() >= m_config.maxTableRows)
        {
            return fail(MGPResult::CapacityExceeded, "frame table capacity is exhausted");
        }

        MGPFrameResourceRow row{};
        row.rowId = m_nextRowId++;
        row.frameId = frameId;
        row.frameParity = static_cast<uint32_t>(frameId & 1ULL);
        row.ownerGpu = frame->ownerGpu;
        row.gpuCountAtFrame = frame->gpuCount;
        row.gpuGeneration = frame->generation;
        row.resourceId = resourceId;
        row.accessMask = accessMask;
        row.rowState = MGPRowState::Planned;
        if (replica != nullptr)
        {
            row.destinationReplicaId = replica->replicaId;
            row.destinationResourceHandle = replica->handle;
        }
        else
        {
            row.rowState = MGPRowState::Invalid;
            row.issueCode = MGPIssueCode::ReplicaMissing;
        }

        uint32_t rowIndex = static_cast<uint32_t>(m_table.rows.size());
        m_table.rows.push_back(row);
        frame->rowIndices.push_back(rowIndex);
        if (replica == nullptr)
        {
            return fail(MGPResult::MissingReplica, "owner GPU has no replica for resource");
        }
        return succeed();
    }

    MGPResult prepareSubmission(uint64_t frameId, uint64_t timeoutNs = kWaitForeverNs)
    {
        MGPFrameState* frame = findFrame(frameId);
        if (frame == nullptr)
        {
            return fail(MGPResult::FrameNotFound, "frame was not begun");
        }
        if (timeoutNs == kWaitForeverNs && m_config.fenceTimeoutNs != 0)
        {
            timeoutNs = m_config.fenceTimeoutNs;
        }
        uint64_t startNs = nowNs();
        MGPResult firstError = MGPResult::Ok;

        for (uint32_t rowIndex : frame->rowIndices)
        {
            MGPFrameResourceRow& row = m_table.rows[rowIndex];
            if (row.rowState == MGPRowState::Submitted || row.rowState == MGPRowState::Completed)
            {
                continue;
            }
            MGPResource* resource = findResource(row.resourceId);
            if (resource == nullptr)
            {
                row.rowState = MGPRowState::Invalid;
                row.issueCode = MGPIssueCode::ResourceMissing;
                firstError = MGPResult::MissingResource;
                continue;
            }
            const MGPResourceReplica* destination = findReplica(*resource, row.ownerGpu);
            if (destination == nullptr)
            {
                row.rowState = MGPRowState::Invalid;
                row.issueCode = MGPIssueCode::ReplicaMissing;
                firstError = MGPResult::MissingReplica;
                continue;
            }

            const bool ownershipChanged = m_config.resolveDependencies && resource->lastWriteFrame != kInvalidFrameId &&
                                          resource->lastWriteFrame != frameId &&
                                          resource->lastWriteGpu != row.ownerGpu;
            if (ownershipChanged)
            {
                MGPCopyOperation* copy = nullptr;
                if (row.copyOperationId == kInvalidId)
                {
                    const MGPResourceReplica* source = findReplica(*resource, resource->lastWriteGpu);
                    MGPCopyOperation newCopy{};
                    newCopy.copyId = m_nextCopyId++;
                    newCopy.frameId = frameId;
                    newCopy.resourceId = resource->id;
                    newCopy.resourceKind = resource->kind;
                    newCopy.sizeBytes = resource->sizeBytes;
                    newCopy.sourceGpu = resource->lastWriteGpu;
                    newCopy.sourceReplicaId = source != nullptr ? source->replicaId : kInvalidId;
                    newCopy.sourceHandle = source != nullptr ? source->handle : resource->lastWriteFence;
                    newCopy.destinationGpu = row.ownerGpu;
                    newCopy.destinationReplicaId = destination->replicaId;
                    newCopy.destinationHandle = destination->handle;
                    newCopy.dependencyGpu = resource->lastWriteFenceGpu;
                    newCopy.dependencyFence = resource->lastWriteFence;
                    newCopy.state = MGPRowState::Planned;
                    m_copies.push_back(newCopy);
                    copy = &m_copies.back();

                    row.copyOperationId = newCopy.copyId;
                    row.sourceReplicaId = newCopy.sourceReplicaId;
                    row.sourceResourceHandle = newCopy.sourceHandle;
                    row.dependencyCount = 1;
                    row.dependencyGpus[0] = newCopy.dependencyGpu;
                    row.dependencyFrameIds[0] = resource->lastWriteFrame;
                    row.dependencyFences[0] = newCopy.dependencyFence;
                }
                else
                {
                    copy = findCopy(row.copyOperationId);
                }
                if (copy != nullptr && m_config.issueCopiesImmediately && m_backend.submitCopy &&
                    copy->state == MGPRowState::Planned)
                {
                    MGPCopyRequest request = makeCopyRequest(*copy);
                    uint64_t copyFence = kInvalidHandle;
                    uint32_t copyFenceGpu = copy->sourceGpu;
                    MGPResult copyResult =
                        m_backend.submitCopy(m_backend.userData, request, &copyFence, &copyFenceGpu);
                    if (copyResult != MGPResult::Ok)
                    {
                        row.rowState = MGPRowState::Invalid;
                        row.issueCode = MGPIssueCode::CopyFailed;
                        copy->state = MGPRowState::Invalid;
                        firstError = MGPResult::CopyFailed;
                        continue;
                    }
                    copy->copyFence = copyFence;
                    copy->copyFenceGpu = copyFenceGpu;
                    copy->fenceState = pollFence(copyFenceGpu, copyFence);
                    copy->state = MGPRowState::CopyIssued;
                    row.fenceGpu = copyFenceGpu;
                    row.fenceHandle = copyFence;
                    row.fenceState = copy->fenceState;
                    row.rowState = MGPRowState::CopyIssued;
                }

                uint32_t waitGpu = row.fenceHandle != kInvalidHandle ? row.fenceGpu : row.dependencyGpus[0];
                uint64_t waitFenceHandle = row.fenceHandle != kInvalidHandle ? row.fenceHandle : row.dependencyFences[0];
                if (m_config.waitDependencies && waitFenceHandle != kInvalidHandle)
                {
                    uint64_t waitStart = nowNs();
                    MGPResult waitResult = waitFence(waitGpu, waitFenceHandle, timeoutNs);
                    uint64_t waitElapsed = nowNs() - waitStart;
                    m_metrics.waitNsTotal += waitElapsed;
                    m_metrics.waitNsMax = std::max(m_metrics.waitNsMax, waitElapsed);
                    if (waitResult != MGPResult::Ok)
                    {
                        row.rowState = waitResult == MGPResult::FenceTimeout ? MGPRowState::TimedOut : MGPRowState::Invalid;
                        row.fenceState = waitResult == MGPResult::FenceTimeout ? MGPFenceState::Timeout : MGPFenceState::Error;
                        row.issueCode = waitResult == MGPResult::FenceTimeout ? MGPIssueCode::FenceTimeout
                                                                               : MGPIssueCode::FenceError;
                        frame->state = MGPRowState::WaitingFence;
                        firstError = waitResult;
                        continue;
                    }
                    row.fenceState = MGPFenceState::Complete;
                    row.issueCode = MGPIssueCode::NoIssue;
                }
            }

            row.rowState = MGPRowState::ReadyToSubmit;
            addActiveRow(rowIndex);
        }

        uint64_t elapsed = nowNs() - startNs;
        m_metrics.planNsTotal += elapsed;
        m_metrics.planNsMax = std::max(m_metrics.planNsMax, elapsed);
        if (elapsed > kFrameSyncBudgetNs)
        {
            ++m_metrics.budgetViolations;
        }
        frame->state = firstError == MGPResult::Ok ? MGPRowState::ReadyToSubmit : frame->state;
        return firstError == MGPResult::Ok ? succeed() : fail(firstError, mgpResultName(firstError));
    }

    MGPResult validateSubmission(uint64_t frameId, MGPValidationReport* reportOut = nullptr)
    {
        MGPValidationReport report;
        uint64_t startNs = nowNs();
        MGPFrameState* frame = findFrame(frameId);
        if (frame == nullptr)
        {
            report.error(MGPIssueCode::InvalidTable, frameId, kInvalidId, kInvalidId, kInvalidId, "frame was not begun");
            m_lastReport = report;
            if (reportOut != nullptr)
            {
                *reportOut = report;
            }
            return fail(MGPResult::FrameNotFound, "frame was not begun");
        }

        validateFrameRows(*frame, report);
        detectFrameConflicts(*frame, report);
        pollFrameFences(*frame);

        m_lastReport = report;
        if (reportOut != nullptr)
        {
            *reportOut = report;
        }
        uint64_t elapsed = nowNs() - startNs;
        m_metrics.validateNsTotal += elapsed;
        m_metrics.validateNsMax = std::max(m_metrics.validateNsMax, elapsed);
        if (elapsed > kFrameSyncBudgetNs)
        {
            ++m_metrics.budgetViolations;
        }
        if (!report.valid)
        {
            MGPResult result = MGPResult::TableInvalid;
            for (const MGPValidationIssue& issue : report.issues)
            {
                if (issue.code == MGPIssueCode::ConcurrentWrite)
                {
                    result = MGPResult::ConflictConcurrentWrite;
                    break;
                }
                if (issue.code == MGPIssueCode::ReadWriteHazard)
                {
                    result = MGPResult::ConflictReadWrite;
                    break;
                }
                if (issue.code == MGPIssueCode::FenceTimeout)
                {
                    result = MGPResult::FenceTimeout;
                    break;
                }
            }
            return fail(result, report.toString());
        }
        return succeed();
    }

    MGPResult validateTable(MGPValidationReport* reportOut = nullptr)
    {
        MGPValidationReport report;
        for (const MGPFrameState& frame : m_frames)
        {
            validateFrameRows(frame, report);
        }
        for (size_t index = 0; index < m_table.rows.size(); ++index)
        {
            validateRow(index, m_table.rows[index], report);
        }
        for (const MGPFrameState& frame : m_frames)
        {
            detectFrameConflicts(frame, report);
        }
        m_lastReport = report;
        if (reportOut != nullptr)
        {
            *reportOut = report;
        }
        return report.valid ? succeed() : fail(MGPResult::TableInvalid, report.toString());
    }

    MGPResult markSubmitted(uint64_t frameId, uint32_t fenceGpu, uint64_t fenceHandle)
    {
        MGPFrameState* frame = findFrame(frameId);
        if (frame == nullptr)
        {
            return fail(MGPResult::FrameNotFound, "frame was not begun");
        }
        frame->state = MGPRowState::Submitted;
        frame->fenceGpu = fenceGpu;
        frame->frameFence = fenceHandle;
        frame->fenceState = pollFence(fenceGpu, fenceHandle);

        for (uint32_t rowIndex : frame->rowIndices)
        {
            MGPFrameResourceRow& row = m_table.rows[rowIndex];
            row.rowState = MGPRowState::Submitted;
            row.fenceGpu = fenceGpu;
            row.fenceHandle = fenceHandle;
            row.fenceState = frame->fenceState;
            if ((row.accessMask & MGP_ACCESS_WRITE) != 0)
            {
                MGPResource* resource = findResource(row.resourceId);
                if (resource != nullptr)
                {
                    resource->lastWriteFrame = frameId;
                    resource->lastWriteGpu = row.ownerGpu;
                    resource->lastWriteFenceGpu = fenceGpu;
                    resource->lastWriteFence = fenceHandle;
                }
            }
            addActiveRow(rowIndex);
        }
        ++m_metrics.frameCount;
        return succeed();
    }

    MGPResult attachCopyFence(uint32_t copyId, uint32_t fenceGpu, uint64_t fenceHandle)
    {
        MGPCopyOperation* copy = findCopy(copyId);
        if (copy == nullptr)
        {
            return fail(MGPResult::FrameNotFound, "copy operation was not found");
        }
        copy->copyFenceGpu = fenceGpu;
        copy->copyFence = fenceHandle;
        copy->fenceState = pollFence(fenceGpu, fenceHandle);
        copy->state = MGPRowState::CopyIssued;
        for (MGPFrameResourceRow& row : m_table.rows)
        {
            if (row.copyOperationId == copyId)
            {
                row.fenceGpu = fenceGpu;
                row.fenceHandle = fenceHandle;
                row.fenceState = copy->fenceState;
                row.rowState = MGPRowState::CopyIssued;
            }
        }
        return succeed();
    }

    MGPResult pollFences()
    {
        for (MGPFrameState& frame : m_frames)
        {
            if (frame.frameFence == kInvalidHandle || frame.state != MGPRowState::Submitted)
            {
                continue;
            }
            frame.fenceState = pollFence(frame.fenceGpu, frame.frameFence);
            if (frame.fenceState == MGPFenceState::Complete)
            {
                frame.state = MGPRowState::Completed;
                for (uint32_t rowIndex : frame.rowIndices)
                {
                    m_table.rows[rowIndex].rowState = MGPRowState::Completed;
                    m_table.rows[rowIndex].fenceState = MGPFenceState::Complete;
                }
            }
        }
        for (MGPCopyOperation& copy : m_copies)
        {
            if (copy.copyFence == kInvalidHandle || copy.state == MGPRowState::Completed)
            {
                continue;
            }
            copy.fenceState = pollFence(copy.copyFenceGpu, copy.copyFence);
            if (copy.fenceState == MGPFenceState::Complete)
            {
                copy.state = MGPRowState::Completed;
            }
        }
        m_activeRows.erase(std::remove_if(m_activeRows.begin(), m_activeRows.end(),
                                         [this](uint32_t rowIndex)
                                         {
                                             return rowIndex >= m_table.rows.size() ||
                                                    m_table.rows[rowIndex].rowState == MGPRowState::Completed ||
                                                    m_table.rows[rowIndex].rowState == MGPRowState::Retired;
                                         }),
                           m_activeRows.end());
        return MGPResult::Ok;
    }

    MGPResult waitForFrame(uint64_t frameId, uint64_t timeoutNs = kWaitForeverNs)
    {
        MGPFrameState* frame = findFrame(frameId);
        if (frame == nullptr)
        {
            return fail(MGPResult::FrameNotFound, "frame was not begun");
        }
        if (frame->frameFence == kInvalidHandle)
        {
            return succeed();
        }
        uint64_t waitStartNs = nowNs();
        MGPResult result = waitFence(frame->fenceGpu, frame->frameFence, timeoutNs);
        uint64_t waitElapsedNs = nowNs() - waitStartNs;
        m_metrics.waitNsTotal += waitElapsedNs;
        m_metrics.waitNsMax = std::max(m_metrics.waitNsMax, waitElapsedNs);
        if (result == MGPResult::Ok)
        {
            frame->fenceState = MGPFenceState::Complete;
            frame->state = MGPRowState::Completed;
            for (uint32_t rowIndex : frame->rowIndices)
            {
                m_table.rows[rowIndex].rowState = MGPRowState::Completed;
                m_table.rows[rowIndex].fenceState = MGPFenceState::Complete;
            }
            pollFences();
        }
        else
        {
            frame->fenceState = result == MGPResult::FenceTimeout ? MGPFenceState::Timeout : MGPFenceState::Error;
        }
        return result == MGPResult::Ok ? succeed() : fail(result, mgpResultName(result));
    }

    MGPResult drainAll(uint64_t timeoutNs)
    {
        uint64_t deadline = timeoutNs == kWaitForeverNs ? kWaitForeverNs : nowNs() + timeoutNs;
        for (MGPFrameState& frame : m_frames)
        {
            if (frame.frameFence == kInvalidHandle || frame.state == MGPRowState::Completed)
            {
                continue;
            }
            uint64_t remaining = kWaitForeverNs;
            if (deadline != kWaitForeverNs)
            {
                uint64_t current = nowNs();
                if (current >= deadline)
                {
                    return fail(MGPResult::FenceTimeout, "drain deadline reached");
                }
                remaining = deadline - current;
            }
            MGPResult result = waitForFrame(frame.frameId, remaining);
            if (result != MGPResult::Ok)
            {
                return result;
            }
        }
        for (MGPCopyOperation& copy : m_copies)
        {
            if (copy.copyFence == kInvalidHandle || copy.state == MGPRowState::Completed)
            {
                continue;
            }
            uint64_t remaining = kWaitForeverNs;
            if (deadline != kWaitForeverNs)
            {
                uint64_t current = nowNs();
                if (current >= deadline)
                {
                    return fail(MGPResult::FenceTimeout, "copy drain deadline reached");
                }
                remaining = deadline - current;
            }
            MGPResult result = waitFence(copy.copyFenceGpu, copy.copyFence, remaining);
            if (result != MGPResult::Ok)
            {
                return result;
            }
            copy.state = MGPRowState::Completed;
            copy.fenceState = MGPFenceState::Complete;
        }
        pollFences();
        return succeed();
    }

    MGPResult setGpuCount(uint32_t newCount, uint64_t drainTimeoutNs = kWaitForeverNs)
    {
        if (newCount < 1u || newCount > kMaxGpus)
        {
            return fail(MGPResult::GpuCountInvalid, "gpuCount must be in [1,4]");
        }
        if (newCount == m_config.gpuCount)
        {
            m_config.gpuCount = newCount;
            return succeed();
        }
        uint64_t timeout = drainTimeoutNs == kWaitForeverNs ? m_config.drainTimeoutNs : drainTimeoutNs;
        MGPResult drained = drainAll(timeout);
        if (drained != MGPResult::Ok)
        {
            return fail(drained, "GPU count change rejected while fences are busy");
        }

        m_table.clear();
        m_copies.clear();
        m_frames.clear();
        m_activeRows.clear();
        m_lastReport = MGPValidationReport{};
        m_nextCopyId = 1;
        m_nextRowId = 1;
        for (auto& entry : m_resources)
        {
            MGPResource& resource = entry.second;
            resource.lastWriteFrame = kInvalidFrameId;
            resource.lastWriteGpu = kInvalidId;
            resource.lastWriteFenceGpu = 0;
            resource.lastWriteFence = kInvalidHandle;
        }
        ++m_generation;
        m_config.gpuCount = newCount;
        return succeed();
    }

    std::string formatTableCsv() const
    {
        std::string csv =
            "row_id,frame_id,frame_parity,owner_gpu,gpu_count,generation,resource_id,source_replica_id,"
            "destination_replica_id,source_handle,destination_handle,access,copy_id,dependency_count,fence_gpu,"
            "fence_handle,fence_state,row_state,issue\n";
        char buffer[256];
        for (const MGPFrameResourceRow& row : m_table.rows)
        {
            std::snprintf(buffer, sizeof(buffer),
                          "%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,0x%x,%u,%u,%u,%llu,%s,%s,%s\n",
                          static_cast<unsigned long long>(row.rowId),
                          static_cast<unsigned long long>(row.frameId), row.frameParity, row.ownerGpu,
                          row.gpuCountAtFrame, row.gpuGeneration, row.resourceId, row.sourceReplicaId,
                          row.destinationReplicaId, static_cast<unsigned long long>(row.sourceResourceHandle),
                          static_cast<unsigned long long>(row.destinationResourceHandle), row.accessMask,
                          row.copyOperationId, row.dependencyCount, row.fenceGpu,
                          static_cast<unsigned long long>(row.fenceHandle), mgpFenceStateName(row.fenceState),
                          mgpRowStateName(row.rowState), mgpIssueCodeName(row.issueCode));
            csv += buffer;
        }
        return csv;
    }

private:
    MGPResult succeed()
    {
        m_lastResult = MGPResult::Ok;
        m_lastMessage.clear();
        return MGPResult::Ok;
    }

    MGPResult fail(MGPResult result, const std::string& message)
    {
        m_lastResult = result;
        m_lastMessage = message;
        return result;
    }

    uint64_t nowNs() const
    {
        if (m_backend.nowNs != nullptr)
        {
            return m_backend.nowNs(m_backend.userData);
        }
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }

    MGPFenceState pollFence(uint32_t gpuIndex, uint64_t fenceHandle) const
    {
        if (fenceHandle == kInvalidHandle || m_backend.pollFence == nullptr)
        {
            return MGPFenceState::NotSubmitted;
        }
        MGPFenceState state = m_backend.pollFence(m_backend.userData, gpuIndex, fenceHandle);
        if (state == MGPFenceState::Unknown)
        {
            return MGPFenceState::Incomplete;
        }
        return state;
    }

    MGPResult waitFence(uint32_t gpuIndex, uint64_t fenceHandle, uint64_t timeoutNs)
    {
        if (fenceHandle == kInvalidHandle)
        {
            return MGPResult::Ok;
        }
        uint64_t start = nowNs();
        uint64_t deadline = timeoutNs == kWaitForeverNs ? kWaitForeverNs : start + timeoutNs;
        while (true)
        {
            MGPFenceState state = pollFence(gpuIndex, fenceHandle);
            if (state == MGPFenceState::Complete)
            {
                return MGPResult::Ok;
            }
            if (state == MGPFenceState::Error)
            {
                return MGPResult::FenceError;
            }
            if (state == MGPFenceState::Timeout)
            {
                return MGPResult::FenceTimeout;
            }
            uint64_t current = nowNs();
            if (deadline != kWaitForeverNs && current >= deadline)
            {
                return MGPResult::FenceTimeout;
            }
            if (m_backend.waitFence != nullptr)
            {
                uint64_t remaining = deadline == kWaitForeverNs ? kWaitForeverNs : deadline - current;
                MGPResult result = m_backend.waitFence(m_backend.userData, gpuIndex, fenceHandle, remaining);
                if (result == MGPResult::FenceError)
                {
                    return result;
                }
            }
            else
            {
                std::this_thread::sleep_for(std::chrono::microseconds(32));
            }
        }
    }

    MGPResource* findResource(uint32_t resourceId)
    {
        auto it = m_resources.find(resourceId);
        return it == m_resources.end() ? nullptr : &it->second;
    }

    const MGPResource* findResource(uint32_t resourceId) const
    {
        auto it = m_resources.find(resourceId);
        return it == m_resources.end() ? nullptr : &it->second;
    }

    MGPFrameState* findFrame(uint64_t frameId)
    {
        for (MGPFrameState& frame : m_frames)
        {
            if (frame.frameId == frameId)
            {
                return &frame;
            }
        }
        return nullptr;
    }

    const MGPFrameState* findFrame(uint64_t frameId) const
    {
        for (const MGPFrameState& frame : m_frames)
        {
            if (frame.frameId == frameId)
            {
                return &frame;
            }
        }
        return nullptr;
    }

    MGPCopyOperation* findCopy(uint32_t copyId)
    {
        for (MGPCopyOperation& copy : m_copies)
        {
            if (copy.copyId == copyId)
            {
                return &copy;
            }
        }
        return nullptr;
    }

    const MGPCopyOperation* findCopy(uint32_t copyId) const
    {
        for (const MGPCopyOperation& copy : m_copies)
        {
            if (copy.copyId == copyId)
            {
                return &copy;
            }
        }
        return nullptr;
    }

    const MGPResourceReplica* findReplica(const MGPResource& resource, uint32_t gpuIndex) const
    {
        if (gpuIndex >= kMaxGpus || !resource.replicas[gpuIndex].exists)
        {
            return nullptr;
        }
        return &resource.replicas[gpuIndex];
    }

    void addActiveRow(uint32_t rowIndex)
    {
        if (std::find(m_activeRows.begin(), m_activeRows.end(), rowIndex) == m_activeRows.end())
        {
            m_activeRows.push_back(rowIndex);
        }
    }

    static MGPCopyRequest makeCopyRequest(const MGPCopyOperation& copy)
    {
        MGPCopyRequest request{};
        request.copyId = copy.copyId;
        request.frameId = copy.frameId;
        request.resourceId = copy.resourceId;
        request.resourceKind = copy.resourceKind;
        request.sizeBytes = copy.sizeBytes;
        request.sourceGpu = copy.sourceGpu;
        request.sourceReplicaId = copy.sourceReplicaId;
        request.sourceResource = copy.sourceHandle;
        request.destinationGpu = copy.destinationGpu;
        request.destinationReplicaId = copy.destinationReplicaId;
        request.destinationResource = copy.destinationHandle;
        request.dependencyGpu = copy.dependencyGpu;
        request.dependencyFence = copy.dependencyFence;
        return request;
    }

    static bool isActiveRowState(MGPRowState state)
    {
        return state != MGPRowState::Completed && state != MGPRowState::Retired && state != MGPRowState::Invalid;
    }

    static bool rowDependsOnFrame(const MGPFrameResourceRow& row, uint64_t frameId, const MultiGpuFrameSyncScheduler& owner)
    {
        for (uint32_t i = 0; i < row.dependencyCount && i < 2u; ++i)
        {
            if (row.dependencyFrameIds[i] == frameId)
            {
                return true;
            }
        }
        if (row.copyOperationId != kInvalidId)
        {
            const MGPCopyOperation* copy = owner.findCopy(row.copyOperationId);
            if (copy != nullptr && copy->frameId == frameId)
            {
                return true;
            }
        }
        return false;
    }

    bool rowsAreOrdered(const MGPFrameResourceRow& current, const MGPFrameResourceRow& other) const
    {
        return rowDependsOnFrame(current, other.frameId, *this) || rowDependsOnFrame(other, current.frameId, *this);
    }

    void validateRow(uint32_t rowIndex, const MGPFrameResourceRow& row, MGPValidationReport& report) const
    {
        if (row.ownerGpu >= kMaxGpus || row.ownerGpu >= row.gpuCountAtFrame)
        {
            report.error(MGPIssueCode::InvalidGpuAssignment, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "owner GPU is outside the frame GPU count");
        }
        uint32_t expectedOwner =
            mgpAssignGpuForFrame(row.frameId, row.gpuCountAtFrame, m_config.assignmentPolicy);
        if (row.ownerGpu != expectedOwner && row.gpuCountAtFrame == m_config.gpuCount)
        {
            report.error(MGPIssueCode::InvalidGpuAssignment, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "owner GPU does not match frame parity assignment");
        }
        if (row.gpuGeneration != m_generation && row.rowState != MGPRowState::Completed &&
            row.rowState != MGPRowState::Retired)
        {
            report.error(MGPIssueCode::GpuGenerationMismatch, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "row belongs to a previous GPU topology generation");
        }
        const MGPResource* resource = findResource(row.resourceId);
        if (resource == nullptr)
        {
            report.error(MGPIssueCode::ResourceMissing, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "resource id is not registered");
        }
        else if (findReplica(*resource, row.ownerGpu) == nullptr && row.destinationResourceHandle == kInvalidHandle)
        {
            report.error(MGPIssueCode::ReplicaMissing, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "owner GPU has no resource replica");
        }
        if (row.rowState == MGPRowState::Submitted && row.fenceHandle == kInvalidHandle)
        {
            report.error(MGPIssueCode::FenceMissing, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "submitted row has no fence");
        }
        if (row.issueCode == MGPIssueCode::FenceTimeout)
        {
            report.error(MGPIssueCode::FenceTimeout, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "fence wait timed out");
        }
        if (row.issueCode == MGPIssueCode::FenceError)
        {
            report.error(MGPIssueCode::FenceError, row.frameId, rowIndex, row.resourceId, row.ownerGpu,
                         "fence reported an error");
        }
    }

    void validateFrameRows(const MGPFrameState& frame, MGPValidationReport& report)
    {
        std::vector<uint64_t> seenResourceKeys;
        seenResourceKeys.reserve(frame.rowIndices.size());
        for (uint32_t rowIndex : frame.rowIndices)
        {
            if (rowIndex >= m_table.rows.size())
            {
                report.error(MGPIssueCode::InvalidTable, frame.frameId, rowIndex, kInvalidId, frame.ownerGpu,
                             "frame references a missing table row");
                continue;
            }
            MGPFrameResourceRow& row = m_table.rows[rowIndex];
            validateRow(rowIndex, row, report);
            uint64_t key = (static_cast<uint64_t>(row.resourceId) << 32) | row.destinationReplicaId;
            if (std::find(seenResourceKeys.begin(), seenResourceKeys.end(), key) != seenResourceKeys.end())
            {
                report.error(MGPIssueCode::DuplicateRow, frame.frameId, rowIndex, row.resourceId, row.ownerGpu,
                             "duplicate frame/resource/replica row");
            }
            seenResourceKeys.push_back(key);

            if (m_config.pollFences && row.fenceHandle != kInvalidHandle &&
                (row.rowState == MGPRowState::Submitted || row.rowState == MGPRowState::CopyIssued ||
                 row.rowState == MGPRowState::WaitingFence || row.rowState == MGPRowState::ReadyToSubmit))
            {
                MGPFenceState state = pollFence(row.fenceGpu, row.fenceHandle);
                row.fenceState = state;
                if (state == MGPFenceState::Timeout)
                {
                    row.rowState = MGPRowState::TimedOut;
                    row.issueCode = MGPIssueCode::FenceTimeout;
                }
                else if (state == MGPFenceState::Error)
                {
                    row.issueCode = MGPIssueCode::FenceError;
                }
            }
        }
    }

    void detectFrameConflicts(const MGPFrameState& frame, MGPValidationReport& report) const
    {
        if (!m_config.detectConflicts)
        {
            return;
        }
        for (uint32_t currentIndex : frame.rowIndices)
        {
            if (currentIndex >= m_table.rows.size())
            {
                continue;
            }
            const MGPFrameResourceRow& current = m_table.rows[currentIndex];
            if (current.accessMask == MGP_ACCESS_NONE)
            {
                continue;
            }
            for (uint32_t otherIndex : m_activeRows)
            {
                if (otherIndex == currentIndex || otherIndex >= m_table.rows.size())
                {
                    continue;
                }
                const MGPFrameResourceRow& other = m_table.rows[otherIndex];
                if (other.resourceId != current.resourceId || other.frameId == current.frameId)
                {
                    continue;
                }
                if (other.ownerGpu == current.ownerGpu || !isActiveRowState(other.rowState) ||
                    !isActiveRowState(current.rowState))
                {
                    continue;
                }
                if (rowsAreOrdered(current, other))
                {
                    continue;
                }
                bool currentWrites = (current.accessMask & MGP_ACCESS_WRITE) != 0;
                bool otherWrites = (other.accessMask & MGP_ACCESS_WRITE) != 0;
                bool currentReads = (current.accessMask & MGP_ACCESS_READ) != 0;
                bool otherReads = (other.accessMask & MGP_ACCESS_READ) != 0;
                if (currentWrites && otherWrites)
                {
                    report.error(MGPIssueCode::ConcurrentWrite, current.frameId, currentIndex, current.resourceId,
                                 current.ownerGpu,
                                 "two GPUs write the same logical resource without a fence/copy ordering edge");
                }
                else if ((currentWrites && otherReads) || (currentReads && otherWrites))
                {
                    report.error(MGPIssueCode::ReadWriteHazard, current.frameId, currentIndex, current.resourceId,
                                 current.ownerGpu,
                                 "cross-GPU read/write access is not ordered by a fence or copy");
                }
            }
        }
    }

    void pollFrameFences(const MGPFrameState& frame)
    {
        if (frame.frameFence == kInvalidHandle || frame.state != MGPRowState::Submitted)
        {
            return;
        }
        MGPFenceState state = pollFence(frame.fenceGpu, frame.frameFence);
        const_cast<MGPFrameState&>(frame).fenceState = state;
        if (state == MGPFenceState::Complete)
        {
            const_cast<MGPFrameState&>(frame).state = MGPRowState::Completed;
            for (uint32_t rowIndex : frame.rowIndices)
            {
                m_table.rows[rowIndex].rowState = MGPRowState::Completed;
                m_table.rows[rowIndex].fenceState = MGPFenceState::Complete;
            }
            m_activeRows.erase(std::remove_if(m_activeRows.begin(), m_activeRows.end(),
                                             [this](uint32_t rowIndex)
                                             {
                                                 return rowIndex >= m_table.rows.size() ||
                                                        m_table.rows[rowIndex].rowState == MGPRowState::Completed;
                                             }),
                               m_activeRows.end());
        }
    }

    MGPConfig m_config{};
    MGPBackend m_backend{};
    bool m_initialized = false;
    uint32_t m_generation = 0;
    uint32_t m_nextCopyId = 1;
    uint64_t m_nextRowId = 1;
    MGPFrameSyncTable m_table;
    std::vector<MGPCopyOperation> m_copies;
    std::vector<MGPFrameState> m_frames;
    std::unordered_map<uint32_t, MGPResource> m_resources;
    std::vector<uint32_t> m_activeRows;
    MGPValidationReport m_lastReport;
    MGPSyncMetrics m_metrics;
    MGPResult m_lastResult = MGPResult::Ok;
    std::string m_lastMessage;
};

} // namespace MultiGpu
} // namespace TheForge
