#ifndef THE_FORGE_POSTPROCESS_RESOURCE_PLAN_H
#define THE_FORGE_POSTPROCESS_RESOURCE_PLAN_H

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace TheForge
{
namespace PostProcess
{

constexpr uint32_t kInvalidPostProcessId = std::numeric_limits<uint32_t>::max();
constexpr uint32_t kSyntheticCopyTargetFlag = 0x80000000u;

enum class PostProcessPlanStatus : uint8_t
{
    Ok = 0,
    EmptyChain,
    InvalidArgument,
    DuplicateTarget,
    DuplicatePass,
    UnknownTarget,
    InvalidTargetDescriptor,
    UnresolvedDependency,
    ValidationFailed
};

const char* postProcessPlanStatusName(PostProcessPlanStatus status);

enum class PostProcessIssueCode : uint16_t
{
    None = 0,
    EmptyChain,
    DisabledPass,
    MissingTableRow,
    ExtraTableRow,
    RowPassMismatch,
    RowTargetMismatch,
    RowGroupMismatch,
    UnknownTarget,
    InvalidTargetDescriptor,
    DuplicateTarget,
    DuplicatePass,
    EmptyReuseGroup,
    InvalidGroupId,
    GroupIdMismatch,
    GroupDescriptorMismatch,
    DimensionMismatch,
    FormatMismatch,
    DuplicateGroupMember,
    OverlappingGroupLifetime,
    ExternalTargetGroup,
    ReadWriteConflict,
    MissingConflictCopy,
    CopyGroupAlias,
    CopyDescriptorMismatch,
    CopyOrder,
    UnresolvedProducer,
    DependencyOrder,
    MissingExecutionStep,
    InvalidExecutionStep
};

const char* postProcessIssueCodeName(PostProcessIssueCode code);

enum class PostProcessIssueSeverity : uint8_t
{
    Info = 0,
    Warning,
    Error
};

struct PostProcessTargetDescriptor
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 1;
    uint32_t arraySize = 1;
    uint32_t mipLevels = 1;
    uint32_t sampleCount = 1;
    uint32_t format = 0;
    bool external = false;

    bool isValid() const;
    bool compatibleWith(const PostProcessTargetDescriptor& other) const;
    bool hasSameDimensions(const PostProcessTargetDescriptor& other) const;
};

struct PostProcessTargetDesc : PostProcessTargetDescriptor
{
    uint32_t id = kInvalidPostProcessId;
};

struct PostProcessPassDesc
{
    uint32_t id = kInvalidPostProcessId;
    uint32_t inputTarget = kInvalidPostProcessId;
    uint32_t outputTarget = kInvalidPostProcessId;
    bool enabled = true;
    bool inPlaceSafe = false;
};

struct PostProcessPlanOptions
{
    bool insertCopiesOnReadWriteConflict = true;
    bool validateAfterPlanning = true;
};

struct PostProcessChainDesc
{
    std::vector<PostProcessTargetDesc> targets;
    std::vector<PostProcessPassDesc> passes;
    PostProcessPlanOptions options;
};

struct PostProcessReuseGroupMember
{
    uint32_t targetId = kInvalidPostProcessId;
    bool syntheticCopy = false;
    uint32_t firstStep = kInvalidPostProcessId;
    uint32_t lastStep = kInvalidPostProcessId;
};

struct PostProcessReuseGroup
{
    uint32_t id = kInvalidPostProcessId;
    PostProcessTargetDescriptor descriptor;
    std::vector<PostProcessReuseGroupMember> members;
    uint32_t firstStep = kInvalidPostProcessId;
    uint32_t lastStep = kInvalidPostProcessId;

    bool isEmpty() const { return members.empty(); }
};

struct PostProcessCopyPlan
{
    uint32_t id = kInvalidPostProcessId;
    uint32_t passIndex = kInvalidPostProcessId;
    uint32_t stepIndex = kInvalidPostProcessId;
    uint32_t sourceTarget = kInvalidPostProcessId;
    uint32_t sourceGroup = kInvalidPostProcessId;
    uint32_t destinationGroup = kInvalidPostProcessId;
    PostProcessTargetDescriptor descriptor;
};

enum class PostProcessPlanStepType : uint8_t
{
    Copy = 0,
    Pass
};

struct PostProcessPlanStep
{
    PostProcessPlanStepType type = PostProcessPlanStepType::Pass;
    uint32_t referenceIndex = kInvalidPostProcessId;
    uint32_t passIndex = kInvalidPostProcessId;
    uint32_t inputGroup = kInvalidPostProcessId;
    uint32_t outputGroup = kInvalidPostProcessId;
};

struct PostProcessResourceTableRow
{
    uint32_t passIndex = kInvalidPostProcessId;
    uint32_t passId = kInvalidPostProcessId;
    uint32_t inputTarget = kInvalidPostProcessId;
    uint32_t outputTarget = kInvalidPostProcessId;
    uint32_t reuseGroup = kInvalidPostProcessId;
    uint32_t inputReuseGroup = kInvalidPostProcessId;
    uint32_t outputReuseGroup = kInvalidPostProcessId;
    uint32_t conflictCopyId = kInvalidPostProcessId;
    bool enabled = false;
    bool planned = false;
};

struct PostProcessPlanIssue
{
    PostProcessIssueCode code = PostProcessIssueCode::None;
    PostProcessIssueSeverity severity = PostProcessIssueSeverity::Error;
    uint32_t passIndex = kInvalidPostProcessId;
    uint32_t groupId = kInvalidPostProcessId;
    uint32_t copyId = kInvalidPostProcessId;
    std::string message;
};

struct PostProcessValidationReport
{
    std::vector<PostProcessPlanIssue> issues;
    uint32_t errorCount = 0;
    uint32_t warningCount = 0;
    uint32_t infoCount = 0;

    bool valid() const { return errorCount == 0; }
    void addIssue(PostProcessIssueCode code, PostProcessIssueSeverity severity, uint32_t passIndex, uint32_t groupId,
                  uint32_t copyId, const std::string& message);
    const PostProcessPlanIssue* findIssue(PostProcessIssueCode code) const;
};

struct PostProcessChainResourcePlan
{
    PostProcessPlanStatus status = PostProcessPlanStatus::Ok;
    PostProcessValidationReport validation;
    std::vector<PostProcessResourceTableRow> table;
    std::vector<PostProcessReuseGroup> reuseGroups;
    std::vector<PostProcessCopyPlan> copies;
    std::vector<PostProcessPlanStep> executionOrder;
    std::vector<uint32_t> enabledPassIndices;
    std::vector<uint32_t> disabledPassIndices;
    uint32_t enabledPassCount = 0;
    uint32_t disabledPassCount = 0;
    uint32_t conflictCopyCount = 0;
    uint32_t logicalTargetCount = 0;
};

bool postProcessTargetDescriptorsCompatible(const PostProcessTargetDescriptor& first,
                                             const PostProcessTargetDescriptor& second);

PostProcessChainResourcePlan planPostProcessChain(const PostProcessChainDesc& chain);

PostProcessValidationReport validatePostProcessChainPlan(const PostProcessChainDesc& chain,
                                                         const PostProcessChainResourcePlan& plan);

std::string formatPostProcessResourceTableCsv(const PostProcessChainResourcePlan& plan);

} // namespace PostProcess
} // namespace TheForge

#endif
