#include "PostProcessResourcePlan.h"

#include <algorithm>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace TheForge
{
namespace PostProcess
{

bool PostProcessTargetDescriptor::isValid() const
{
    return width > 0 && height > 0 && depth > 0 && arraySize > 0 && mipLevels > 0 && sampleCount > 0;
}

bool PostProcessTargetDescriptor::hasSameDimensions(const PostProcessTargetDescriptor& other) const
{
    return width == other.width && height == other.height && depth == other.depth && arraySize == other.arraySize;
}

bool PostProcessTargetDescriptor::compatibleWith(const PostProcessTargetDescriptor& other) const
{
    return hasSameDimensions(other) && mipLevels == other.mipLevels && sampleCount == other.sampleCount &&
           format == other.format;
}

bool postProcessTargetDescriptorsCompatible(const PostProcessTargetDescriptor& first,
                                           const PostProcessTargetDescriptor& second)
{
    return first.compatibleWith(second);
}

const char* postProcessPlanStatusName(PostProcessPlanStatus status)
{
    switch (status)
    {
    case PostProcessPlanStatus::Ok:
        return "Ok";
    case PostProcessPlanStatus::EmptyChain:
        return "EmptyChain";
    case PostProcessPlanStatus::InvalidArgument:
        return "InvalidArgument";
    case PostProcessPlanStatus::DuplicateTarget:
        return "DuplicateTarget";
    case PostProcessPlanStatus::DuplicatePass:
        return "DuplicatePass";
    case PostProcessPlanStatus::UnknownTarget:
        return "UnknownTarget";
    case PostProcessPlanStatus::InvalidTargetDescriptor:
        return "InvalidTargetDescriptor";
    case PostProcessPlanStatus::UnresolvedDependency:
        return "UnresolvedDependency";
    case PostProcessPlanStatus::ValidationFailed:
        return "ValidationFailed";
    }
    return "Unknown";
}

const char* postProcessIssueCodeName(PostProcessIssueCode code)
{
    switch (code)
    {
    case PostProcessIssueCode::None:
        return "None";
    case PostProcessIssueCode::EmptyChain:
        return "EmptyChain";
    case PostProcessIssueCode::DisabledPass:
        return "DisabledPass";
    case PostProcessIssueCode::MissingTableRow:
        return "MissingTableRow";
    case PostProcessIssueCode::ExtraTableRow:
        return "ExtraTableRow";
    case PostProcessIssueCode::RowPassMismatch:
        return "RowPassMismatch";
    case PostProcessIssueCode::RowTargetMismatch:
        return "RowTargetMismatch";
    case PostProcessIssueCode::RowGroupMismatch:
        return "RowGroupMismatch";
    case PostProcessIssueCode::UnknownTarget:
        return "UnknownTarget";
    case PostProcessIssueCode::InvalidTargetDescriptor:
        return "InvalidTargetDescriptor";
    case PostProcessIssueCode::DuplicateTarget:
        return "DuplicateTarget";
    case PostProcessIssueCode::DuplicatePass:
        return "DuplicatePass";
    case PostProcessIssueCode::EmptyReuseGroup:
        return "EmptyReuseGroup";
    case PostProcessIssueCode::InvalidGroupId:
        return "InvalidGroupId";
    case PostProcessIssueCode::GroupIdMismatch:
        return "GroupIdMismatch";
    case PostProcessIssueCode::GroupDescriptorMismatch:
        return "GroupDescriptorMismatch";
    case PostProcessIssueCode::DimensionMismatch:
        return "DimensionMismatch";
    case PostProcessIssueCode::FormatMismatch:
        return "FormatMismatch";
    case PostProcessIssueCode::DuplicateGroupMember:
        return "DuplicateGroupMember";
    case PostProcessIssueCode::OverlappingGroupLifetime:
        return "OverlappingGroupLifetime";
    case PostProcessIssueCode::ExternalTargetGroup:
        return "ExternalTargetGroup";
    case PostProcessIssueCode::ReadWriteConflict:
        return "ReadWriteConflict";
    case PostProcessIssueCode::MissingConflictCopy:
        return "MissingConflictCopy";
    case PostProcessIssueCode::CopyGroupAlias:
        return "CopyGroupAlias";
    case PostProcessIssueCode::CopyDescriptorMismatch:
        return "CopyDescriptorMismatch";
    case PostProcessIssueCode::CopyOrder:
        return "CopyOrder";
    case PostProcessIssueCode::UnresolvedProducer:
        return "UnresolvedProducer";
    case PostProcessIssueCode::DependencyOrder:
        return "DependencyOrder";
    case PostProcessIssueCode::MissingExecutionStep:
        return "MissingExecutionStep";
    case PostProcessIssueCode::InvalidExecutionStep:
        return "InvalidExecutionStep";
    }
    return "Unknown";
}

void PostProcessValidationReport::addIssue(PostProcessIssueCode code, PostProcessIssueSeverity severity,
                                           uint32_t passIndex, uint32_t groupId, uint32_t copyId,
                                           const std::string& message)
{
    PostProcessPlanIssue issue;
    issue.code = code;
    issue.severity = severity;
    issue.passIndex = passIndex;
    issue.groupId = groupId;
    issue.copyId = copyId;
    issue.message = message;
    issues.push_back(issue);

    if (severity == PostProcessIssueSeverity::Error)
    {
        ++errorCount;
    }
    else if (severity == PostProcessIssueSeverity::Warning)
    {
        ++warningCount;
    }
    else
    {
        ++infoCount;
    }
}

const PostProcessPlanIssue* PostProcessValidationReport::findIssue(PostProcessIssueCode code) const
{
    for (const PostProcessPlanIssue& issue : issues)
    {
        if (issue.code == code)
        {
            return &issue;
        }
    }
    return nullptr;
}

namespace
{

struct ResourceRecord
{
    uint32_t targetId = kInvalidPostProcessId;
    PostProcessTargetDescriptor descriptor;
    bool external = false;
    bool syntheticCopy = false;
    int32_t firstStep = -1;
    int32_t lastStep = -1;
};

struct InternalStep
{
    bool isCopy = false;
    uint32_t passIndex = kInvalidPostProcessId;
    uint32_t copyId = kInvalidPostProcessId;
    uint32_t sourceRecord = kInvalidPostProcessId;
    uint32_t destinationRecord = kInvalidPostProcessId;
    uint32_t inputRecord = kInvalidPostProcessId;
    uint32_t outputRecord = kInvalidPostProcessId;
};

void touchResource(ResourceRecord& record, uint32_t stepIndex)
{
    if (record.firstStep < 0)
    {
        record.firstStep = static_cast<int32_t>(stepIndex);
    }
    record.lastStep = static_cast<int32_t>(stepIndex);
}

std::string invalidIdToString(uint32_t id)
{
    if (id == kInvalidPostProcessId)
    {
        return "invalid";
    }
    return std::to_string(id);
}

} // namespace

PostProcessChainResourcePlan planPostProcessChain(const PostProcessChainDesc& chain)
{
    PostProcessChainResourcePlan plan;
    plan.table.resize(chain.passes.size());

    std::unordered_map<uint32_t, uint32_t> targetIndexById;
    targetIndexById.reserve(chain.targets.size() * 2u + 1u);
    for (uint32_t targetIndex = 0; targetIndex < chain.targets.size(); ++targetIndex)
    {
        const PostProcessTargetDesc& target = chain.targets[targetIndex];
        targetIndexById.emplace(target.id, targetIndex);
    }

    for (uint32_t passIndex = 0; passIndex < chain.passes.size(); ++passIndex)
    {
        const PostProcessPassDesc& pass = chain.passes[passIndex];
        PostProcessResourceTableRow& row = plan.table[passIndex];
        row.passIndex = passIndex;
        row.passId = pass.id;
        row.inputTarget = pass.inputTarget;
        row.outputTarget = pass.outputTarget;
        row.enabled = pass.enabled;
        row.planned = pass.enabled;

        if (pass.enabled)
        {
            plan.enabledPassIndices.push_back(passIndex);
        }
        else
        {
            plan.disabledPassIndices.push_back(passIndex);
        }
    }

    plan.enabledPassCount = static_cast<uint32_t>(plan.enabledPassIndices.size());
    plan.disabledPassCount = static_cast<uint32_t>(plan.disabledPassIndices.size());

    std::vector<ResourceRecord> records;
    std::unordered_map<uint32_t, uint32_t> recordIndexByTarget;
    recordIndexByTarget.reserve(chain.targets.size() * 2u + 1u);

    auto recordForTarget = [&](uint32_t targetId) -> uint32_t
    {
        const auto existing = recordIndexByTarget.find(targetId);
        if (existing != recordIndexByTarget.end())
        {
            return existing->second;
        }

        const auto targetIt = targetIndexById.find(targetId);
        ResourceRecord record;
        record.targetId = targetId;
        if (targetIt != targetIndexById.end())
        {
            const PostProcessTargetDesc& target = chain.targets[targetIt->second];
            record.descriptor = static_cast<PostProcessTargetDescriptor>(target);
            record.external = target.external;
        }

        const uint32_t recordIndex = static_cast<uint32_t>(records.size());
        records.push_back(record);
        recordIndexByTarget.emplace(targetId, recordIndex);
        return recordIndex;
    };

    uint32_t syntheticCopyCount = 0;
    auto createSyntheticCopyRecord = [&](const PostProcessTargetDescriptor& descriptor) -> uint32_t
    {
        ResourceRecord record;
        record.targetId = kSyntheticCopyTargetFlag | syntheticCopyCount;
        record.descriptor = descriptor;
        record.external = false;
        record.syntheticCopy = true;
        ++syntheticCopyCount;

        const uint32_t recordIndex = static_cast<uint32_t>(records.size());
        records.push_back(record);
        return recordIndex;
    };

    std::vector<InternalStep> steps;
    std::vector<int32_t> passStepIndex(chain.passes.size(), -1);
    std::vector<uint32_t> copyStepIndex;

    for (uint32_t passIndex : plan.enabledPassIndices)
    {
        const PostProcessPassDesc& pass = chain.passes[passIndex];
        PostProcessResourceTableRow& row = plan.table[passIndex];

        const uint32_t inputRecord = recordForTarget(pass.inputTarget);
        const uint32_t outputRecord = recordForTarget(pass.outputTarget);
        uint32_t effectiveInputRecord = inputRecord;

        const bool conflict = chain.options.insertCopiesOnReadWriteConflict && pass.inputTarget != kInvalidPostProcessId &&
                              pass.inputTarget == pass.outputTarget && !pass.inPlaceSafe;

        if (conflict)
        {
            uint32_t sourceDescriptorIndex = kInvalidPostProcessId;
            const auto sourceTargetIt = targetIndexById.find(pass.inputTarget);
            if (sourceTargetIt != targetIndexById.end())
            {
                sourceDescriptorIndex = sourceTargetIt->second;
            }

            PostProcessCopyPlan copy;
            copy.id = static_cast<uint32_t>(plan.copies.size());
            copy.passIndex = passIndex;
            copy.sourceTarget = pass.inputTarget;
            if (sourceDescriptorIndex != kInvalidPostProcessId)
            {
                copy.descriptor = static_cast<PostProcessTargetDescriptor>(chain.targets[sourceDescriptorIndex]);
            }

            const uint32_t destinationRecord = createSyntheticCopyRecord(copy.descriptor);

            InternalStep copyStep;
            copyStep.isCopy = true;
            copyStep.passIndex = passIndex;
            copyStep.copyId = copy.id;
            copyStep.sourceRecord = inputRecord;
            copyStep.destinationRecord = destinationRecord;

            const uint32_t copyStepPosition = static_cast<uint32_t>(steps.size());
            steps.push_back(copyStep);
            touchResource(records[inputRecord], copyStepPosition);
            touchResource(records[destinationRecord], copyStepPosition);

            plan.copies.push_back(copy);
            copyStepIndex.push_back(copyStepPosition);
            row.conflictCopyId = copy.id;
            effectiveInputRecord = destinationRecord;
        }

        InternalStep passStep;
        passStep.isCopy = false;
        passStep.passIndex = passIndex;
        passStep.inputRecord = effectiveInputRecord;
        passStep.outputRecord = outputRecord;

        const uint32_t passStepPosition = static_cast<uint32_t>(steps.size());
        steps.push_back(passStep);
        passStepIndex[passIndex] = static_cast<int32_t>(passStepPosition);
        touchResource(records[effectiveInputRecord], passStepPosition);
        touchResource(records[outputRecord], passStepPosition);
    }

    plan.conflictCopyCount = static_cast<uint32_t>(plan.copies.size());
    plan.logicalTargetCount = static_cast<uint32_t>(recordIndexByTarget.size());

    std::vector<uint32_t> groupByRecord(records.size(), kInvalidPostProcessId);
    std::vector<uint32_t> recordOrder;
    recordOrder.reserve(records.size());
    for (uint32_t recordIndex = 0; recordIndex < records.size(); ++recordIndex)
    {
        if (!records[recordIndex].external)
        {
            recordOrder.push_back(recordIndex);
        }
    }

    std::sort(recordOrder.begin(), recordOrder.end(),
              [&](uint32_t firstIndex, uint32_t secondIndex)
              {
                  const ResourceRecord& first = records[firstIndex];
                  const ResourceRecord& second = records[secondIndex];
                  if (first.firstStep != second.firstStep)
                  {
                      return first.firstStep < second.firstStep;
                  }
                  if (first.targetId != second.targetId)
                  {
                      return first.targetId < second.targetId;
                  }
                  return firstIndex < secondIndex;
              });

    for (uint32_t recordIndex : recordOrder)
    {
        const ResourceRecord& record = records[recordIndex];
        uint32_t chosenGroup = kInvalidPostProcessId;

        for (uint32_t groupIndex = 0; groupIndex < plan.reuseGroups.size(); ++groupIndex)
        {
            const PostProcessReuseGroup& group = plan.reuseGroups[groupIndex];
            if (!group.descriptor.compatibleWith(record.descriptor))
            {
                continue;
            }
            if (static_cast<int32_t>(group.lastStep) < record.firstStep)
            {
                if (chosenGroup == kInvalidPostProcessId ||
                    plan.reuseGroups[chosenGroup].lastStep < group.lastStep)
                {
                    chosenGroup = groupIndex;
                }
            }
        }

        if (chosenGroup == kInvalidPostProcessId)
        {
            PostProcessReuseGroup group;
            group.id = static_cast<uint32_t>(plan.reuseGroups.size());
            group.descriptor = record.descriptor;
            group.firstStep = static_cast<uint32_t>(record.firstStep);
            group.lastStep = static_cast<uint32_t>(record.lastStep);
            plan.reuseGroups.push_back(group);
            chosenGroup = group.id;
        }
        else
        {
            PostProcessReuseGroup& group = plan.reuseGroups[chosenGroup];
            group.firstStep = std::min(group.firstStep, static_cast<uint32_t>(record.firstStep));
            group.lastStep = std::max(group.lastStep, static_cast<uint32_t>(record.lastStep));
        }

        PostProcessReuseGroupMember member;
        member.targetId = record.targetId;
        member.syntheticCopy = record.syntheticCopy;
        member.firstStep = static_cast<uint32_t>(record.firstStep);
        member.lastStep = static_cast<uint32_t>(record.lastStep);
        plan.reuseGroups[chosenGroup].members.push_back(member);
        groupByRecord[recordIndex] = chosenGroup;
    }

    for (uint32_t passIndex : plan.enabledPassIndices)
    {
        const int32_t stepPosition = passStepIndex[passIndex];
        if (stepPosition < 0)
        {
            continue;
        }

        const InternalStep& step = steps[static_cast<uint32_t>(stepPosition)];
        PostProcessResourceTableRow& row = plan.table[passIndex];
        row.inputReuseGroup = step.inputRecord == kInvalidPostProcessId ? kInvalidPostProcessId
                                                                       : groupByRecord[step.inputRecord];
        row.outputReuseGroup = step.outputRecord == kInvalidPostProcessId ? kInvalidPostProcessId
                                                                           : groupByRecord[step.outputRecord];
        row.reuseGroup = row.outputReuseGroup;
    }

    for (uint32_t copyId = 0; copyId < plan.copies.size(); ++copyId)
    {
        PostProcessCopyPlan& copy = plan.copies[copyId];
        const InternalStep& step = steps[copyStepIndex[copyId]];
        copy.stepIndex = copyStepIndex[copyId];
        copy.sourceGroup = step.sourceRecord == kInvalidPostProcessId ? kInvalidPostProcessId
                                                                      : groupByRecord[step.sourceRecord];
        copy.destinationGroup = step.destinationRecord == kInvalidPostProcessId
                                    ? kInvalidPostProcessId
                                    : groupByRecord[step.destinationRecord];
    }

    for (const InternalStep& step : steps)
    {
        PostProcessPlanStep planStep;
        planStep.passIndex = step.passIndex;

        if (step.isCopy)
        {
            const PostProcessCopyPlan& copy = plan.copies[step.copyId];
            planStep.type = PostProcessPlanStepType::Copy;
            planStep.referenceIndex = step.copyId;
            planStep.inputGroup = copy.sourceGroup;
            planStep.outputGroup = copy.destinationGroup;
        }
        else
        {
            const PostProcessResourceTableRow& row = plan.table[step.passIndex];
            planStep.type = PostProcessPlanStepType::Pass;
            planStep.referenceIndex = step.passIndex;
            planStep.inputGroup = row.inputReuseGroup;
            planStep.outputGroup = row.outputReuseGroup;
        }

        plan.executionOrder.push_back(planStep);
    }

    if (chain.options.validateAfterPlanning)
    {
        plan.validation = validatePostProcessChainPlan(chain, plan);
        plan.status = plan.validation.valid() ? PostProcessPlanStatus::Ok : PostProcessPlanStatus::ValidationFailed;
    }
    else
    {
        plan.status = PostProcessPlanStatus::Ok;
    }

    return plan;
}

PostProcessValidationReport validatePostProcessChainPlan(const PostProcessChainDesc& chain,
                                                         const PostProcessChainResourcePlan& plan)
{
    PostProcessValidationReport report;

    auto add = [&](PostProcessIssueCode code, PostProcessIssueSeverity severity, uint32_t passIndex, uint32_t groupId,
                   uint32_t copyId, const std::string& message)
    {
        report.addIssue(code, severity, passIndex, groupId, copyId, message);
    };

    if (chain.passes.empty())
    {
        add(PostProcessIssueCode::EmptyChain, PostProcessIssueSeverity::Info, kInvalidPostProcessId,
            kInvalidPostProcessId, kInvalidPostProcessId, "Post-process chain contains no passes");
    }

    std::unordered_map<uint32_t, const PostProcessTargetDesc*> targetById;
    targetById.reserve(chain.targets.size() * 2u + 1u);
    for (uint32_t targetIndex = 0; targetIndex < chain.targets.size(); ++targetIndex)
    {
        const PostProcessTargetDesc& target = chain.targets[targetIndex];
        if (target.id == kInvalidPostProcessId)
        {
            add(PostProcessIssueCode::InvalidTargetDescriptor, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, kInvalidPostProcessId, kInvalidPostProcessId,
                "Target descriptor has invalid id at index " + std::to_string(targetIndex));
        }
        if (!target.isValid())
        {
            add(PostProcessIssueCode::InvalidTargetDescriptor, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, kInvalidPostProcessId, kInvalidPostProcessId,
                "Target '" + invalidIdToString(target.id) + "' has an invalid size or count");
        }
        if (!targetById.emplace(target.id, &target).second)
        {
            add(PostProcessIssueCode::DuplicateTarget, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, kInvalidPostProcessId, kInvalidPostProcessId,
                "Duplicate target id " + invalidIdToString(target.id));
        }
    }

    std::unordered_set<uint32_t> passIds;
    passIds.reserve(chain.passes.size() * 2u + 1u);
    for (uint32_t passIndex = 0; passIndex < chain.passes.size(); ++passIndex)
    {
        const PostProcessPassDesc& pass = chain.passes[passIndex];
        if (pass.id == kInvalidPostProcessId)
        {
            add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Pass has invalid id");
        }
        if (!passIds.insert(pass.id).second)
        {
            add(PostProcessIssueCode::DuplicatePass, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Duplicate pass id " + invalidIdToString(pass.id));
        }
    }

    if (plan.table.size() != chain.passes.size())
    {
        add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, kInvalidPostProcessId,
            kInvalidPostProcessId, kInvalidPostProcessId,
            "Plan table has " + std::to_string(plan.table.size()) + " rows but chain has " +
                std::to_string(chain.passes.size()) + " passes");
    }

    std::unordered_map<uint32_t, uint32_t> groupMemberById;
    groupMemberById.reserve(plan.reuseGroups.size() * 4u + 1u);

    auto validGroupId = [&](uint32_t groupId) -> bool
    {
        return groupId != kInvalidPostProcessId && groupId < plan.reuseGroups.size() &&
               plan.reuseGroups[groupId].id == groupId;
    };

    for (uint32_t groupIndex = 0; groupIndex < plan.reuseGroups.size(); ++groupIndex)
    {
        const PostProcessReuseGroup& group = plan.reuseGroups[groupIndex];
        if (group.id != groupIndex)
        {
            add(PostProcessIssueCode::GroupIdMismatch, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                "Reuse group id " + invalidIdToString(group.id) + " does not match table index " +
                    std::to_string(groupIndex));
        }
        if (group.isEmpty())
        {
            add(PostProcessIssueCode::EmptyReuseGroup, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                "Reuse group " + std::to_string(groupIndex) + " has no members");
        }
        if (!group.descriptor.isValid())
        {
            add(PostProcessIssueCode::InvalidTargetDescriptor, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                "Reuse group " + std::to_string(groupIndex) + " has an invalid descriptor");
        }

        uint32_t expectedFirst = kInvalidPostProcessId;
        uint32_t expectedLast = 0;
        std::unordered_set<uint32_t> memberIds;
        memberIds.reserve(group.members.size() * 2u + 1u);

        for (uint32_t memberIndex = 0; memberIndex < group.members.size(); ++memberIndex)
        {
            const PostProcessReuseGroupMember& member = group.members[memberIndex];
            if (member.targetId == kInvalidPostProcessId)
            {
                add(PostProcessIssueCode::InvalidGroupId, PostProcessIssueSeverity::Error,
                    kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                    "Reuse group " + std::to_string(groupIndex) + " contains an invalid target");
            }
            if (member.firstStep > member.lastStep || member.firstStep == kInvalidPostProcessId ||
                member.lastStep == kInvalidPostProcessId)
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error,
                    kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                    "Reuse group member has invalid lifetime steps");
            }
            if (!memberIds.insert(member.targetId).second)
            {
                add(PostProcessIssueCode::DuplicateGroupMember, PostProcessIssueSeverity::Error,
                    kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                    "Target " + invalidIdToString(member.targetId) + " appears twice in group " +
                        std::to_string(groupIndex));
            }
            if (!groupMemberById.emplace(member.targetId, groupIndex).second)
            {
                add(PostProcessIssueCode::DuplicateGroupMember, PostProcessIssueSeverity::Error,
                    kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                    "Target " + invalidIdToString(member.targetId) + " belongs to multiple reuse groups");
            }

            expectedFirst = std::min(expectedFirst, member.firstStep);
            expectedLast = std::max(expectedLast, member.lastStep);
        }

        if (!group.members.empty() && (group.firstStep != expectedFirst || group.lastStep != expectedLast))
        {
            add(PostProcessIssueCode::GroupIdMismatch, PostProcessIssueSeverity::Error,
                kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                "Reuse group lifetime bounds do not match its members");
        }

        for (uint32_t firstMember = 0; firstMember < group.members.size(); ++firstMember)
        {
            for (uint32_t secondMember = firstMember + 1; secondMember < group.members.size(); ++secondMember)
            {
                const PostProcessReuseGroupMember& first = group.members[firstMember];
                const PostProcessReuseGroupMember& second = group.members[secondMember];
                const bool overlap = first.firstStep <= second.lastStep && second.firstStep <= first.lastStep;
                if (overlap)
                {
                    add(PostProcessIssueCode::OverlappingGroupLifetime, PostProcessIssueSeverity::Error,
                        kInvalidPostProcessId, groupIndex, kInvalidPostProcessId,
                        "Group members " + invalidIdToString(first.targetId) + " and " +
                            invalidIdToString(second.targetId) + " have overlapping lifetimes");
                }
            }
        }
    }

    std::unordered_map<uint32_t, const PostProcessCopyPlan*> copyById;
    copyById.reserve(plan.copies.size() * 2u + 1u);
    std::unordered_set<uint32_t> copyIds;
    for (const PostProcessCopyPlan& copy : plan.copies)
    {
        if (!copyIds.insert(copy.id).second)
        {
            add(PostProcessIssueCode::DuplicatePass, PostProcessIssueSeverity::Error, copy.passIndex,
                kInvalidPostProcessId, copy.id, "Duplicate copy id");
        }
        copyById.emplace(copy.id, &copy);

        if (copy.passIndex >= chain.passes.size() || !chain.passes[copy.passIndex].enabled)
        {
            add(PostProcessIssueCode::CopyOrder, PostProcessIssueSeverity::Error, copy.passIndex,
                kInvalidPostProcessId, copy.id, "Copy references a missing or disabled pass");
        }
        if (copy.sourceGroup != kInvalidPostProcessId && !validGroupId(copy.sourceGroup))
        {
            add(PostProcessIssueCode::InvalidGroupId, PostProcessIssueSeverity::Error, copy.passIndex,
                copy.sourceGroup, copy.id, "Copy source group id is invalid");
        }
        if (!validGroupId(copy.destinationGroup))
        {
            add(PostProcessIssueCode::InvalidGroupId, PostProcessIssueSeverity::Error, copy.passIndex,
                copy.destinationGroup, copy.id, "Copy destination group id is invalid");
        }
        if (copy.sourceGroup != kInvalidPostProcessId && copy.sourceGroup == copy.destinationGroup)
        {
            add(PostProcessIssueCode::CopyGroupAlias, PostProcessIssueSeverity::Error, copy.passIndex,
                copy.sourceGroup, copy.id, "Copy source and destination reuse the same target");
        }
        if (!copy.descriptor.isValid())
        {
            add(PostProcessIssueCode::CopyDescriptorMismatch, PostProcessIssueSeverity::Error, copy.passIndex,
                kInvalidPostProcessId, copy.id, "Copy descriptor is invalid");
        }
        if (validGroupId(copy.destinationGroup) &&
            !plan.reuseGroups[copy.destinationGroup].descriptor.compatibleWith(copy.descriptor))
        {
            add(PostProcessIssueCode::CopyDescriptorMismatch, PostProcessIssueSeverity::Error, copy.passIndex,
                copy.destinationGroup, copy.id, "Copy descriptor does not match destination group");
        }
    }

    std::unordered_map<uint32_t, std::vector<uint32_t>> producersByTarget;
    for (uint32_t passIndex = 0; passIndex < chain.passes.size(); ++passIndex)
    {
        const PostProcessPassDesc& pass = chain.passes[passIndex];
        if (pass.enabled && pass.outputTarget != kInvalidPostProcessId)
        {
            producersByTarget[pass.outputTarget].push_back(passIndex);
        }
    }

    const uint32_t rowLimit = static_cast<uint32_t>(std::min<size_t>(plan.table.size(), chain.passes.size()));
    for (uint32_t passIndex = 0; passIndex < chain.passes.size(); ++passIndex)
    {
        const PostProcessPassDesc& pass = chain.passes[passIndex];
        if (passIndex >= rowLimit)
        {
            continue;
        }

        const PostProcessResourceTableRow& row = plan.table[passIndex];
        if (row.passIndex != passIndex)
        {
            add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Table row pass index is wrong");
        }
        if (row.passId != pass.id)
        {
            add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Table row pass id is wrong");
        }
        if (row.inputTarget != pass.inputTarget || row.outputTarget != pass.outputTarget)
        {
            add(PostProcessIssueCode::RowTargetMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Table row logical targets do not match pass descriptor");
        }
        if (row.enabled != pass.enabled)
        {
            add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Table row enabled flag does not match pass");
        }

        if (!pass.enabled)
        {
            if (row.planned || row.reuseGroup != kInvalidPostProcessId ||
                row.inputReuseGroup != kInvalidPostProcessId || row.outputReuseGroup != kInvalidPostProcessId ||
                row.conflictCopyId != kInvalidPostProcessId)
            {
                add(PostProcessIssueCode::DisabledPass, PostProcessIssueSeverity::Error, passIndex,
                    kInvalidPostProcessId, row.conflictCopyId, "Disabled pass must not occupy a planned group or copy");
            }
            else
            {
                add(PostProcessIssueCode::DisabledPass, PostProcessIssueSeverity::Info, passIndex,
                    kInvalidPostProcessId, kInvalidPostProcessId, "Disabled pass excluded from recording plan");
            }
            continue;
        }

        if (!row.planned)
        {
            add(PostProcessIssueCode::RowPassMismatch, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Enabled pass is not marked planned");
        }
        if (row.reuseGroup != row.outputReuseGroup)
        {
            add(PostProcessIssueCode::RowGroupMismatch, PostProcessIssueSeverity::Error, passIndex,
                row.outputReuseGroup, row.conflictCopyId, "Core reuse_group column must equal output reuse group");
        }
        if (row.inputReuseGroup != kInvalidPostProcessId && !validGroupId(row.inputReuseGroup))
        {
            add(PostProcessIssueCode::InvalidGroupId, PostProcessIssueSeverity::Error, passIndex,
                row.inputReuseGroup, row.conflictCopyId, "Row input group id is invalid");
        }
        if (row.outputReuseGroup != kInvalidPostProcessId && !validGroupId(row.outputReuseGroup))
        {
            add(PostProcessIssueCode::InvalidGroupId, PostProcessIssueSeverity::Error, passIndex,
                row.outputReuseGroup, row.conflictCopyId, "Row output group id is invalid");
        }

        const auto inputTargetIt = targetById.find(pass.inputTarget);
        const auto outputTargetIt = targetById.find(pass.outputTarget);
        const PostProcessTargetDesc* inputTarget = inputTargetIt == targetById.end() ? nullptr : inputTargetIt->second;
        const PostProcessTargetDesc* outputTarget = outputTargetIt == targetById.end() ? nullptr : outputTargetIt->second;

        if (pass.inputTarget != kInvalidPostProcessId && inputTarget == nullptr)
        {
            add(PostProcessIssueCode::UnknownTarget, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId,
                "Input target " + invalidIdToString(pass.inputTarget) + " is not declared");
        }
        if (pass.outputTarget != kInvalidPostProcessId && outputTarget == nullptr)
        {
            add(PostProcessIssueCode::UnknownTarget, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId,
                "Output target " + invalidIdToString(pass.outputTarget) + " is not declared");
        }

        if (outputTarget != nullptr)
        {
            if (outputTarget->external)
            {
                if (row.outputReuseGroup != kInvalidPostProcessId)
                {
                    add(PostProcessIssueCode::ExternalTargetGroup, PostProcessIssueSeverity::Error, passIndex,
                        row.outputReuseGroup, row.conflictCopyId, "External output target must not own a reuse group");
                }
            }
            else if (validGroupId(row.outputReuseGroup))
            {
                const PostProcessReuseGroup& group = plan.reuseGroups[row.outputReuseGroup];
                if (!group.descriptor.hasSameDimensions(*outputTarget))
                {
                    add(PostProcessIssueCode::DimensionMismatch, PostProcessIssueSeverity::Error, passIndex,
                        row.outputReuseGroup, row.conflictCopyId,
                        "Output target dimensions do not match reuse group " + std::to_string(row.outputReuseGroup));
                }
                if (group.descriptor.format != outputTarget->format)
                {
                    add(PostProcessIssueCode::FormatMismatch, PostProcessIssueSeverity::Error, passIndex,
                        row.outputReuseGroup, row.conflictCopyId,
                        "Output target format does not match reuse group " + std::to_string(row.outputReuseGroup));
                }
                if (!group.descriptor.compatibleWith(*outputTarget))
                {
                    add(PostProcessIssueCode::GroupDescriptorMismatch, PostProcessIssueSeverity::Error, passIndex,
                        row.outputReuseGroup, row.conflictCopyId,
                        "Output target descriptor is incompatible with reuse group");
                }
            }
        }

        const bool sameLogicalTarget = pass.inputTarget != kInvalidPostProcessId &&
                                       pass.inputTarget == pass.outputTarget;
        const PostProcessCopyPlan* conflictCopy = nullptr;
        if (sameLogicalTarget && !pass.inPlaceSafe)
        {
            if (row.conflictCopyId == kInvalidPostProcessId)
            {
                add(PostProcessIssueCode::MissingConflictCopy, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId,
                    "Pass reads and writes the same target without a conflict copy");
            }
            else
            {
                const auto copyIt = copyById.find(row.conflictCopyId);
                if (copyIt == copyById.end())
                {
                    add(PostProcessIssueCode::MissingConflictCopy, PostProcessIssueSeverity::Error, passIndex,
                        kInvalidPostProcessId, row.conflictCopyId, "Conflict copy id is not present in plan");
                }
                else
                {
                    conflictCopy = copyIt->second;
                    if (conflictCopy->passIndex != passIndex || conflictCopy->sourceTarget != pass.inputTarget)
                    {
                        add(PostProcessIssueCode::CopyOrder, PostProcessIssueSeverity::Error, passIndex,
                            kInvalidPostProcessId, conflictCopy->id,
                            "Conflict copy is attached to the wrong pass or source target");
                    }
                    if (row.inputReuseGroup != conflictCopy->destinationGroup)
                    {
                        add(PostProcessIssueCode::RowGroupMismatch, PostProcessIssueSeverity::Error, passIndex,
                            row.inputReuseGroup, conflictCopy->id,
                            "Conflict pass input must bind the copy destination group");
                    }
                    if (inputTarget != nullptr && !inputTarget->external)
                    {
                        const auto membershipIt = groupMemberById.find(pass.inputTarget);
                        if (membershipIt == groupMemberById.end() || membershipIt->second != conflictCopy->sourceGroup)
                        {
                            add(PostProcessIssueCode::RowGroupMismatch, PostProcessIssueSeverity::Error, passIndex,
                                conflictCopy->sourceGroup, conflictCopy->id,
                                "Conflict copy source must bind the original target reuse group");
                        }
                    }
                }
            }
        }
        else if (row.conflictCopyId != kInvalidPostProcessId)
        {
            add(PostProcessIssueCode::MissingConflictCopy, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, row.conflictCopyId,
                "Row has a conflict copy but the pass does not require one");
        }

        if (!sameLogicalTarget || pass.inPlaceSafe)
        {
            if (inputTarget != nullptr && !inputTarget->external && row.conflictCopyId == kInvalidPostProcessId)
            {
                const auto membershipIt = groupMemberById.find(pass.inputTarget);
                if (membershipIt == groupMemberById.end() || membershipIt->second != row.inputReuseGroup)
                {
                    add(PostProcessIssueCode::RowGroupMismatch, PostProcessIssueSeverity::Error, passIndex,
                        row.inputReuseGroup, kInvalidPostProcessId,
                        "Input target group does not match reuse-group membership");
                }
            }
            if (!pass.inPlaceSafe && row.inputReuseGroup != kInvalidPostProcessId &&
                row.outputReuseGroup != kInvalidPostProcessId &&
                row.inputReuseGroup == row.outputReuseGroup)
            {
                add(PostProcessIssueCode::ReadWriteConflict, PostProcessIssueSeverity::Error, passIndex,
                    row.inputReuseGroup, row.conflictCopyId,
                    "Pass binds the same reuse group as input and output without in-place support");
            }
        }

        if (inputTarget != nullptr && !inputTarget->external)
        {
            const auto producerIt = producersByTarget.find(pass.inputTarget);
            bool hasEarlierProducer = false;
            if (producerIt != producersByTarget.end())
            {
                for (uint32_t producerPass : producerIt->second)
                {
                    if (producerPass < passIndex)
                    {
                        hasEarlierProducer = true;
                        break;
                    }
                }
            }
            if (!hasEarlierProducer)
            {
                add(PostProcessIssueCode::UnresolvedProducer, PostProcessIssueSeverity::Error, passIndex,
                    kInvalidPostProcessId, row.conflictCopyId,
                    "Input target has no earlier enabled producer; mark it external or enable/produce its source pass");
            }
        }
    }

    std::vector<int32_t> passStepPosition(chain.passes.size(), -1);
    std::vector<int32_t> copyStepPosition(plan.copies.size(), -1);
    std::vector<uint8_t> passStepSeen(chain.passes.size(), 0);
    std::vector<uint8_t> copyStepSeen(plan.copies.size(), 0);

    for (uint32_t stepIndex = 0; stepIndex < plan.executionOrder.size(); ++stepIndex)
    {
        const PostProcessPlanStep& step = plan.executionOrder[stepIndex];
        if (step.type == PostProcessPlanStepType::Pass)
        {
            if (step.passIndex >= chain.passes.size() || step.referenceIndex != step.passIndex)
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                    kInvalidPostProcessId, kInvalidPostProcessId, "Pass step has an invalid reference");
                continue;
            }
            if (!chain.passes[step.passIndex].enabled)
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                    kInvalidPostProcessId, kInvalidPostProcessId, "Execution order contains a disabled pass");
            }
            if (passStepSeen[step.passIndex]++ != 0)
            {
                add(PostProcessIssueCode::MissingExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                    kInvalidPostProcessId, kInvalidPostProcessId, "Pass appears more than once in execution order");
            }
            passStepPosition[step.passIndex] = static_cast<int32_t>(stepIndex);
            if (step.passIndex < plan.table.size())
            {
                const PostProcessResourceTableRow& row = plan.table[step.passIndex];
                if (step.inputGroup != row.inputReuseGroup || step.outputGroup != row.outputReuseGroup)
                {
                    add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                        kInvalidPostProcessId, row.conflictCopyId, "Execution step groups do not match plan table");
                }
            }
        }
        else
        {
            if (step.referenceIndex >= plan.copies.size())
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                    kInvalidPostProcessId, step.referenceIndex, "Copy step has an invalid copy reference");
                continue;
            }
            const PostProcessCopyPlan& copy = plan.copies[step.referenceIndex];
            if (step.passIndex != copy.passIndex)
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, step.passIndex,
                    kInvalidPostProcessId, copy.id, "Copy step pass reference does not match copy plan");
            }
            if (copyStepSeen[copy.id]++ != 0)
            {
                add(PostProcessIssueCode::MissingExecutionStep, PostProcessIssueSeverity::Error, copy.passIndex,
                    kInvalidPostProcessId, copy.id, "Copy appears more than once in execution order");
            }
            copyStepPosition[copy.id] = static_cast<int32_t>(stepIndex);
            if (step.inputGroup != copy.sourceGroup || step.outputGroup != copy.destinationGroup)
            {
                add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, copy.passIndex,
                    kInvalidPostProcessId, copy.id, "Copy execution groups do not match copy plan");
            }
        }
    }

    for (uint32_t passIndex = 0; passIndex < chain.passes.size(); ++passIndex)
    {
        if (chain.passes[passIndex].enabled && passStepSeen[passIndex] == 0)
        {
            add(PostProcessIssueCode::MissingExecutionStep, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Enabled pass is missing from execution order");
        }
        if (!chain.passes[passIndex].enabled && passStepSeen[passIndex] != 0)
        {
            add(PostProcessIssueCode::InvalidExecutionStep, PostProcessIssueSeverity::Error, passIndex,
                kInvalidPostProcessId, kInvalidPostProcessId, "Disabled pass is present in execution order");
        }
    }

    for (uint32_t copyId = 0; copyId < plan.copies.size(); ++copyId)
    {
        if (copyStepSeen[copyId] == 0)
        {
            add(PostProcessIssueCode::MissingExecutionStep, PostProcessIssueSeverity::Error,
                plan.copies[copyId].passIndex, kInvalidPostProcessId, copyId,
                "Conflict copy is missing from execution order");
        }
        const int32_t copyPosition = copyStepPosition[copyId];
        const int32_t passPosition = passStepPosition[plan.copies[copyId].passIndex];
        if (copyPosition < 0 || passPosition < 0 || passPosition != copyPosition + 1)
        {
            add(PostProcessIssueCode::CopyOrder, PostProcessIssueSeverity::Error,
                plan.copies[copyId].passIndex, kInvalidPostProcessId, copyId,
                "Conflict copy must be recorded immediately before its pass");
        }
    }

    if (plan.table.size() > chain.passes.size())
    {
        add(PostProcessIssueCode::ExtraTableRow, PostProcessIssueSeverity::Error, kInvalidPostProcessId,
            kInvalidPostProcessId, kInvalidPostProcessId, "Plan table contains extra rows");
    }

    return report;
}

std::string formatPostProcessResourceTableCsv(const PostProcessChainResourcePlan& plan)
{
    std::ostringstream stream;
    stream << "pass,pass_id,input_target,output_target,reuse_group,input_reuse_group,output_reuse_group,"
              "conflict_copy_id,enabled,planned\n";

    for (const PostProcessResourceTableRow& row : plan.table)
    {
        stream << row.passIndex << ',' << row.passId << ',' << invalidIdToString(row.inputTarget) << ','
               << invalidIdToString(row.outputTarget) << ',' << invalidIdToString(row.reuseGroup) << ','
               << invalidIdToString(row.inputReuseGroup) << ',' << invalidIdToString(row.outputReuseGroup) << ','
               << invalidIdToString(row.conflictCopyId) << ',' << (row.enabled ? "true" : "false") << ','
               << (row.planned ? "true" : "false") << '\n';
    }

    return stream.str();
}

} // namespace PostProcess
} // namespace TheForge
