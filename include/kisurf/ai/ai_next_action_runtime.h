/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_agent_session_runtime.h>
#include <kisurf/ai/ai_edit_session.h>
#include <kisurf/ai/ai_execution_session.h>
#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf/ai/ai_types.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <wx/arrstr.h>

class AI_SESSION_PREVIEW_SERVICE;
class AI_SESSION_SHADOW_BOARD_SEEDER;
class AI_BOARD_VIEW_SERVICE;
class AI_BOARD_VIEW_CONTROL_SERVICE;
class AI_SESSION_VALIDATION_SERVICE;
class AI_PROMPT_TRACE_STORE;
class AI_MEMORY_STORE;
class AI_LOCAL_TEXT_MEMORY_INDEX;
class AI_ARTIFACT_STORE;
class AI_NEXT_ACTION_SESSION_STORE;
class AI_PYTHON_WORKER;

enum class AI_NEXT_ACTION_STEP_STATUS
{
    Observed,
    Reasoning,
    Attempting,
    Reviewing,
    Retrying,
    Published,
    Accepted,
    Rejected,
    Expired,
    Superseded,
    Abandoned,
    Cancelled
};

enum class AI_NEXT_ACTION_DECISION_KIND
{
    Wait,
    Gather,
    Attempt,
    Abandon,
    Retry,
    RollbackRetry,
    Publish
};

struct KICOMMON_API AI_NEXT_ACTION_CONTEXT_VERSION
{
    wxString           m_ProjectId;
    wxString           m_DocumentId;
    wxString           m_BoardBaseHash;
    AI_CONTEXT_VERSION m_ContextVersion;
    uint64_t           m_ToolModeVersion = 0;
    uint64_t           m_UiFocusVersion = 0;
    uint64_t           m_ActivitySequence = 0;
    wxString           m_ViewportFingerprint;
    wxString           m_CursorRegionFingerprint;
    wxString           m_WorkAnchorFingerprint;

    bool     IsValid() const;
    wxString AsJsonText() const;
    wxString DependencyFingerprint() const;
    bool     SameSuggestionContext( const AI_CONTEXT_VERSION& aVersion ) const;
};

KICOMMON_API AI_NEXT_ACTION_CONTEXT_VERSION AiNextActionContextVersionFromSnapshot(
        const AI_CONTEXT_SNAPSHOT& aSnapshot,
        uint64_t aActivitySequence = 0,
        const wxString& aBoardBaseHash = wxString() );

struct KICOMMON_API AI_SEMANTIC_EVENT
{
    uint64_t                       m_Id = 0;
    wxString                       m_SlotId;
    wxString                       m_Kind;
    wxString                       m_Reason;
    AI_EDITOR_KIND                 m_EditorKind = AI_EDITOR_KIND::Unknown;
    AI_NEXT_ACTION_CONTEXT_VERSION m_ContextVersion;
    AI_CONTEXT_SNAPSHOT            m_ContextSnapshot;
    AI_ACTIVITY_RECORD             m_Activity;

    bool IsValid() const;
};

struct KICOMMON_API AI_OBSERVATION_PACKET
{
    uint64_t                       m_Id = 0;
    wxString                       m_Kind;
    AI_NEXT_ACTION_CONTEXT_VERSION m_ContextVersion;
    AI_CONTEXT_SNAPSHOT            m_ContextSnapshot;
    AI_ACTIVITY_RECORD             m_Activity;
    wxString                       m_ObservationJson;
    // Immutable facts from an explicit inspection; never serialized into the event.
    mutable std::shared_ptr<const AI_CONTEXT_SNAPSHOT> m_InspectedCanvas;

    wxString AsJsonText() const;
};

struct KICOMMON_API AI_NEXT_ACTION_LLM_DECISION
{
    AI_NEXT_ACTION_DECISION_KIND m_Kind = AI_NEXT_ACTION_DECISION_KIND::Abandon;
    wxString                     m_OpportunityType;
    wxString                     m_ReasonCode;
    std::optional<size_t>        m_SelectedCandidateIndex;
    wxString                     m_RawJson;
    wxString                     m_ToolResultsJson;

    bool WantsAttempt() const;
};

struct KICOMMON_API AI_NEXT_ACTION_REVIEW_DECISION
{
    AI_NEXT_ACTION_DECISION_KIND m_Kind = AI_NEXT_ACTION_DECISION_KIND::Abandon;
    wxString                     m_ReasonCode;
    uint64_t                     m_AttemptId = 0;
    wxString                     m_RawJson;
    wxString                     m_ToolResultsJson;
    std::vector<AI_TOOL_CALL_RECORD> m_ToolResults;

    bool WantsPublish() const;
};

struct KICOMMON_API AI_PREVIEW_LEASE
{
    uint64_t m_Id = 0;
    wxString m_OwnerNamespace;
    uint64_t m_SuggestionId = 0;
    bool     m_Active = false;

    bool IsValid() const;
    wxString AsJsonText() const;
};

struct KICOMMON_API AI_ACCEPT_OWNERSHIP_TOKEN
{
    uint64_t                       m_PreviewId = 0;
    uint64_t                       m_LeaseId = 0;
    wxString                       m_OwnerNamespace;
    AI_NEXT_ACTION_CONTEXT_VERSION m_ContextVersion;
    wxString                       m_DependencyFingerprint;
    wxString                       m_TouchedObjectSetFingerprint;
    uint64_t                       m_AttemptId = 0;

    bool IsValid() const;
    wxString AsJsonText() const;
};

struct KICOMMON_API AI_NEXT_ACTION_GATE_RESULT
{
    wxString              m_Gate;
    bool                  m_Allowed = false;
    std::vector<wxString> m_Reasons;

    wxString AsJsonText() const;
};

struct KICOMMON_API AI_NEXT_ACTION_PUBLISH_DECISION
{
    std::optional<std::vector<AI_OBJECT_REF>> m_BoardPreviewObjects;
    bool                      m_Publish = false;
    uint64_t                  m_AttemptId = 0;
    wxString                  m_PreviewMode;
    AI_PREVIEW_LEASE          m_PreviewLease;
    AI_ACCEPT_OWNERSHIP_TOKEN m_AcceptToken;
    AI_NEXT_ACTION_GATE_RESULT m_GateResult;
    wxString                  m_RawJson;

    bool IsValid() const;
};

struct KICOMMON_API AI_NEXT_ACTION_BUDGET_COUNTERS
{
    uint64_t m_ToolRoundCount = 0;
    uint64_t m_MutationCount = 0;
    uint64_t m_RenderCount = 0;
    uint64_t m_ValidationCount = 0;
    uint64_t m_WallTimeMs = 0;
    uint64_t m_CreatedObjectCount = 0;
    uint64_t m_TouchedObjectCount = 0;
    wxString m_TouchedObjectSetJson;

    wxString AsJsonText() const;
};

struct KICOMMON_API AI_NEXT_ACTION_ATTEMPT_RECORD
{
    uint64_t                       m_Id = 0;
    uint64_t                       m_RuntimeStepId = 0;
    size_t                         m_CandidateIndex = 0;
    uint64_t                       m_HiddenSessionId = 0;
    uint64_t                       m_HiddenStepId = 0;
    uint64_t                       m_BaseCheckpointId = 0;
    AI_SUGGESTION_RECORD           m_Candidate;
    std::vector<AI_SUGGESTION_RECORD> m_QueriedCandidates;
    wxString                       m_JournalJson;
    wxString                       m_RenderOutputsJson;
    wxString                       m_ValidationFactsJson;
    wxString                       m_RollbackJson;
    bool                           m_CandidateMutationAttempted = false;
    size_t                         m_CandidateSuccessfulMutationCount = 0;
    size_t                         m_CandidateFailedOperationCount = 0;
    wxString                       m_CandidateMutationErrorCode;
    wxString                       m_CandidateMutationMessage;
    AI_NEXT_ACTION_BUDGET_COUNTERS m_BudgetCounters;
    wxString                       m_ProvenanceJson;
};

struct KICOMMON_API AI_NEXT_ACTION_RUNTIME_STEP
{
    uint64_t                       m_Id = 0;
    uint64_t                       m_ConversationId = 0;
    wxString                       m_SuggestionStreamId;
    AI_NEXT_ACTION_STEP_STATUS     m_Status = AI_NEXT_ACTION_STEP_STATUS::Observed;
    AI_NEXT_ACTION_CONTEXT_VERSION m_ContextVersion;
    uint64_t                       m_ObservationPacketId = 0;
    wxString                       m_SemanticEventJson;
    wxString                       m_ObservationPacketJson;
    wxString                       m_LlmDecisionJson;
    wxString                       m_LlmDecisionToolResultsJson;
    std::vector<uint64_t>          m_AttemptIds;
    uint64_t                       m_PublishedSuggestionId = 0;
    wxString                       m_ReviewDecisionJson;
    wxString                       m_ReviewToolResultsJson;
};

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_TRACE_RECORD
{
    uint64_t m_Sequence = 0;
    uint64_t m_RuntimeStepId = 0;
    wxString m_Status;
    wxString m_ReplayJson;
};

inline constexpr unsigned AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION = 1;

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_TRACE_VALIDATION_RESULT
{
    bool     m_Valid = false;
    wxString m_ErrorCode;
    wxString m_Message;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_TRACE_VALIDATION_RESULT
AiValidateNextActionReplayTraceJson( const wxString& aReplayTraceJson );

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_TRACE_MIGRATION_RESULT
{
    bool     m_Valid = false;
    bool     m_Migrated = false;
    wxString m_ErrorCode;
    wxString m_Message;
    unsigned m_SourceSchemaVersion = 0;
    unsigned m_TargetSchemaVersion = 0;
    wxString m_ReplayJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_TRACE_MIGRATION_RESULT
AiMigrateNextActionReplayTraceJson( const wxString& aReplayTraceJson,
                                    unsigned aTargetSchemaVersion =
                                            AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT
{
    bool     m_Valid = false;
    wxString m_ErrorCode;
    wxString m_Message;
    unsigned m_SchemaVersion = 0;
    uint64_t m_RuntimeStepId = 0;
    wxString m_TerminalState;
    bool     m_Published = false;
    bool     m_Accepted = false;
    bool     m_Rejected = false;
    bool     m_Expired = false;
    bool     m_Superseded = false;
    bool     m_Abandoned = false;
    size_t   m_AttemptCount = 0;
    size_t   m_RollbackAttemptCount = 0;
    size_t   m_RolledBackAttemptCount = 0;
    size_t   m_HiddenOperationCount = 0;
    size_t   m_RenderResultCount = 0;
    size_t   m_ValidationResultCount = 0;
    size_t   m_BudgetToolRoundCount = 0;
    size_t   m_BudgetMutationCount = 0;
    size_t   m_BudgetRenderCount = 0;
    size_t   m_BudgetValidationCount = 0;
    size_t   m_BudgetCreatedObjectCount = 0;
    size_t   m_BudgetTouchedObjectCount = 0;
    size_t   m_ToolResultCount = 0;
    size_t   m_DecisionToolResultCount = 0;
    size_t   m_ReviewToolResultCount = 0;
    size_t   m_PreviewGateFeedbackCount = 0;
    wxString m_PreviewGateFeedbackReasonCountsJson;
    size_t   m_AcceptGateResultCount = 0;
    wxString m_AcceptGateReasonCountsJson;
    size_t   m_ValidationIssueCount = 0;
    wxString m_ValidationIssueKindCountsJson;
    wxString m_ValidationIssueSeverityCountsJson;
    bool     m_PreviewGateAllowed = false;
    bool     m_WorkStateInteractionSemanticsPresent = false;
    bool     m_HasBlockingValidationIssue = false;
    wxString m_QualityMetricJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT
AiEvaluateNextActionReplayTraceJson( const wxString& aReplayTraceJson );

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT
{
    bool     m_Valid = true;
    wxString m_FirstErrorCode;
    wxString m_FirstErrorMessage;
    size_t   m_TotalTraceCount = 0;
    size_t   m_ValidTraceCount = 0;
    size_t   m_InvalidTraceCount = 0;
    size_t   m_PublishedCount = 0;
    size_t   m_AcceptedCount = 0;
    size_t   m_RejectedCount = 0;
    size_t   m_ExpiredCount = 0;
    size_t   m_SupersededCount = 0;
    size_t   m_AbandonedCount = 0;
    size_t   m_AttemptCount = 0;
    size_t   m_RollbackAttemptCount = 0;
    size_t   m_RolledBackAttemptCount = 0;
    size_t   m_HiddenOperationCount = 0;
    size_t   m_RenderResultCount = 0;
    size_t   m_ValidationResultCount = 0;
    size_t   m_BudgetToolRoundCount = 0;
    size_t   m_BudgetMutationCount = 0;
    size_t   m_BudgetRenderCount = 0;
    size_t   m_BudgetValidationCount = 0;
    size_t   m_BudgetCreatedObjectCount = 0;
    size_t   m_BudgetTouchedObjectCount = 0;
    size_t   m_ToolResultCount = 0;
    size_t   m_DecisionToolResultCount = 0;
    size_t   m_ReviewToolResultCount = 0;
    size_t   m_PreviewGateFeedbackCount = 0;
    wxString m_PreviewGateFeedbackReasonCountsJson;
    size_t   m_AcceptGateResultCount = 0;
    wxString m_AcceptGateReasonCountsJson;
    size_t   m_ValidationIssueCount = 0;
    wxString m_ValidationIssueKindCountsJson;
    wxString m_ValidationIssueSeverityCountsJson;
    size_t   m_PreviewGateAllowedCount = 0;
    size_t   m_WorkStateInteractionSemanticsPresentCount = 0;
    size_t   m_BlockingValidationCount = 0;
    wxString m_SummaryJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT
AiEvaluateNextActionReplayTraceBatch( const wxArrayString& aReplayTraceJsons );

inline constexpr unsigned AI_NEXT_ACTION_REPLAY_BATCH_SCHEMA_VERSION = 1;

KICOMMON_API AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT
AiEvaluateNextActionReplayTraceBatchJson( const wxString& aReplayBatchJson );

inline constexpr unsigned AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION = 1;

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT
{
    bool     m_Valid = false;
    bool     m_Passed = false;
    wxString m_ErrorCode;
    wxString m_Message;
    wxString m_RecordId;
    wxString m_WorkState;
    wxString m_SummaryJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT
AiEvaluateNextActionReplayGoldenRecordJson( const wxString& aGoldenRecordJson );

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT
{
    bool     m_Valid = true;
    bool     m_Passed = true;
    wxString m_FirstErrorCode;
    wxString m_FirstErrorMessage;
    wxString m_FirstFailedRecordId;
    size_t   m_TotalRecordCount = 0;
    size_t   m_ValidRecordCount = 0;
    size_t   m_InvalidRecordCount = 0;
    size_t   m_PassedRecordCount = 0;
    size_t   m_FailedRecordCount = 0;
    size_t   m_TraceRollbackAttemptCount = 0;
    size_t   m_TraceRolledBackAttemptCount = 0;
    size_t   m_TraceBudgetToolRoundCount = 0;
    size_t   m_TraceBudgetMutationCount = 0;
    size_t   m_TraceBudgetRenderCount = 0;
    size_t   m_TraceBudgetValidationCount = 0;
    size_t   m_TraceBudgetCreatedObjectCount = 0;
    size_t   m_TraceBudgetTouchedObjectCount = 0;
    size_t   m_TracePreviewGateFeedbackCount = 0;
    wxString m_TracePreviewGateFeedbackReasonCountsJson;
    size_t   m_TraceAcceptGateResultCount = 0;
    wxString m_TraceAcceptGateReasonCountsJson;
    size_t   m_TraceValidationIssueCount = 0;
    wxString m_TraceValidationIssueKindCountsJson;
    wxString m_TraceValidationIssueSeverityCountsJson;
    wxString m_WorkStateCountsJson;
    wxString m_ErrorCodeCountsJson;
    wxString m_SummaryJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT
AiEvaluateNextActionReplayGoldenDataset( const wxArrayString& aGoldenRecordJsons );

inline constexpr unsigned AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_SCHEMA_VERSION = 1;

KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT
AiEvaluateNextActionReplayGoldenDatasetJson( const wxString& aGoldenDatasetJson );

KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT
AiEvaluateNextActionReplayGoldenDatasetFile( const wxString& aGoldenDatasetPath );

struct KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_BATCH_EVALUATION_RESULT
{
    bool     m_Valid = true;
    bool     m_Passed = true;
    wxString m_FirstErrorCode;
    wxString m_FirstErrorMessage;
    wxString m_FirstFailedDatasetPath;
    size_t   m_TotalDatasetCount = 0;
    size_t   m_ValidDatasetCount = 0;
    size_t   m_InvalidDatasetCount = 0;
    size_t   m_PassedDatasetCount = 0;
    size_t   m_FailedDatasetCount = 0;
    size_t   m_TotalRecordCount = 0;
    size_t   m_ValidRecordCount = 0;
    size_t   m_InvalidRecordCount = 0;
    size_t   m_PassedRecordCount = 0;
    size_t   m_FailedRecordCount = 0;
    size_t   m_TraceRollbackAttemptCount = 0;
    size_t   m_TraceRolledBackAttemptCount = 0;
    size_t   m_TraceBudgetToolRoundCount = 0;
    size_t   m_TraceBudgetMutationCount = 0;
    size_t   m_TraceBudgetRenderCount = 0;
    size_t   m_TraceBudgetValidationCount = 0;
    size_t   m_TraceBudgetCreatedObjectCount = 0;
    size_t   m_TraceBudgetTouchedObjectCount = 0;
    size_t   m_TracePreviewGateFeedbackCount = 0;
    wxString m_TracePreviewGateFeedbackReasonCountsJson;
    size_t   m_TraceAcceptGateResultCount = 0;
    wxString m_TraceAcceptGateReasonCountsJson;
    size_t   m_TraceValidationIssueCount = 0;
    wxString m_TraceValidationIssueKindCountsJson;
    wxString m_TraceValidationIssueSeverityCountsJson;
    double   m_DatasetPassRate = 0.0;
    double   m_RecordPassRate = 0.0;
    wxString m_WorkStateCountsJson;
    wxString m_ErrorCodeCountsJson;
    wxString m_SummaryJson;
};

KICOMMON_API AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_BATCH_EVALUATION_RESULT
AiEvaluateNextActionReplayGoldenDatasetFiles( const wxArrayString& aGoldenDatasetPaths );

class KICOMMON_API AI_NEXT_ACTION_SCHEDULER
{
public:
    std::optional<AI_SEMANTIC_EVENT> BuildSemanticEvent(
            const AI_SUGGESTION_TRIGGER& aTrigger );

private:
    uint64_t m_NextEventId = 1;
    wxString m_LastProjectId;
    wxString m_LastDocumentId;
    uint64_t m_LastActivitySequence = 0;
};

using AI_NEXT_ACTION_INSPECTION_READER = std::function<std::shared_ptr<const AI_CONTEXT_SNAPSHOT>(
        const AI_NEXT_ACTION_CONTEXT_VERSION& )>;

class KICOMMON_API AI_NEXT_ACTION_TOOL_REGISTRY
{
public:
    AI_NEXT_ACTION_TOOL_REGISTRY() = default;
    explicit AI_NEXT_ACTION_TOOL_REGISTRY(
            AI_SESSION_VALIDATION_SERVICE* aValidationService,
            AI_SESSION_PREVIEW_SERVICE* aPreviewService = nullptr );
    void SetServices( AI_SESSION_VALIDATION_SERVICE* aValidationService,
                      AI_SESSION_PREVIEW_SERVICE* aPreviewService );
    void SetPythonWorker( AI_PYTHON_WORKER* aPythonWorker );
    void SetInspectionReader( AI_NEXT_ACTION_INSPECTION_READER aReader ) { m_InspectionReader = std::move( aReader ); }

    bool HasHiddenAttemptServices() const;
    std::optional<std::vector<AI_OBJECT_REF>> BoardPreviewObjects( const AI_EXECUTION_SESSION& aSession ) const;
    AI_BOARD_VIEW_SERVICE*    BoardViewService() const;
    AI_BOARD_VIEW_CONTROL_SERVICE* BoardViewControlService() const;
    wxString BuildHiddenMutationResult( const AI_SUGGESTION_RECORD& aCandidate ) const;
    wxString RenderAttempt( const AI_EXECUTION_SESSION& aSession,
                            const AI_SUGGESTION_RECORD& aCandidate,
                            const wxString& aRequestedRenderArgsJson =
                                    wxEmptyString ) const;
    wxString ValidateAttempt( const AI_EXECUTION_SESSION& aSession,
                              const AI_SUGGESTION_RECORD& aCandidate,
                              const wxString& aRequestedValidationArgsJson =
                                      wxEmptyString,
                              const AI_CONTEXT_SNAPSHOT* aSnapshot = nullptr ) const;
    wxString RollbackAttempt( uint64_t aCheckpointId ) const;
    AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall,
            const AI_OBSERVATION_PACKET& aObservation,
            AI_NEXT_ACTION_ATTEMPT_RECORD* aAttempt = nullptr,
            AI_EXECUTION_SESSION* aAttemptSession = nullptr ) const;

private:
    AI_NEXT_ACTION_INSPECTION_READER m_InspectionReader;
    AI_SESSION_VALIDATION_SERVICE* m_ValidationService = nullptr;
    AI_SESSION_PREVIEW_SERVICE*    m_PreviewService = nullptr;
    AI_PYTHON_WORKER*              m_PythonWorker = nullptr;
};

struct KICOMMON_API AI_NEXT_ACTION_TOOL_EXECUTION_BINDING
{
    const AI_NEXT_ACTION_TOOL_REGISTRY* m_Tools = nullptr;
    const AI_OBSERVATION_PACKET*        m_Observation = nullptr;
    AI_NEXT_ACTION_ATTEMPT_RECORD*      m_Attempt = nullptr;
    AI_EXECUTION_SESSION*               m_AttemptSession = nullptr;
};

class KICOMMON_API AI_NEXT_ACTION_RUNTIME_TOOL : public AI_TOOL_BASE
{
public:
    AI_NEXT_ACTION_RUNTIME_TOOL(
            wxString aName,
            wxString aDescription,
            wxString aParametersSchemaJson,
            AI_TOOL_EFFECT_CLASS aEffectClass,
            const AI_NEXT_ACTION_TOOL_REGISTRY& aTools,
            bool aAcceptsRawArguments = false,
            bool aVisibleToModel = true );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    nlohmann::json ResultPayloadSchema() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    wxString CapabilityFlagsJson() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;
    bool VisibleToModel( AI_AGENT_PROFILE_KIND aProfile ) const override;
    bool AcceptsRawArguments() const override;

    AI_TOOL_EXECUTION_OUTPUT Execute(
            const AI_TOOL_EXECUTION_CONTEXT& aContext,
            const nlohmann::json& aArguments ) override;

private:
    wxString                            m_Name;
    wxString                            m_Description;
    wxString                            m_ParametersSchemaJson;
    AI_TOOL_EFFECT_CLASS                m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    const AI_NEXT_ACTION_TOOL_REGISTRY& m_Tools;
    bool                                m_AcceptsRawArguments = false;
    bool                                m_VisibleToModel = true;
};

enum class AI_NEXT_ACTION_TOOL_PHASE { Decision, HiddenAttempt };

KICOMMON_API void RegisterNextActionRuntimeTools(
        AI_TOOL_REGISTRY& aRegistry,
        const AI_NEXT_ACTION_TOOL_REGISTRY& aTools, AI_NEXT_ACTION_TOOL_PHASE aPhase );

class KICOMMON_API AI_NEXT_ACTION_RUNTIME
{
public:
    explicit AI_NEXT_ACTION_RUNTIME(
            std::unique_ptr<AI_PROVIDER> aProvider,
            AI_SESSION_VALIDATION_SERVICE* aValidationService = nullptr,
            AI_SESSION_PREVIEW_SERVICE* aPreviewService = nullptr );
    void SetShadowBoardSeeder( AI_SESSION_SHADOW_BOARD_SEEDER* aSeeder )
    {
        m_ShadowBoardSeeder = aSeeder;
    }
    void SetServices( AI_SESSION_VALIDATION_SERVICE* aValidationService,
                      AI_SESSION_PREVIEW_SERVICE* aPreviewService );
    void SetPythonWorker( AI_PYTHON_WORKER* aPythonWorker );
    void SetInspectionReader( AI_NEXT_ACTION_INSPECTION_READER aReader ) { m_Tools.SetInspectionReader( std::move( aReader ) ); }
    void SetCurrentContextSampler(
            std::function<AI_NEXT_ACTION_CONTEXT_VERSION()> aSampler );
    void SetPromptTraceStore( AI_PROMPT_TRACE_STORE* aStore );
    void SetMemoryStore( AI_MEMORY_STORE* aStore );
    void SetLocalTextMemoryIndex( AI_LOCAL_TEXT_MEMORY_INDEX* aIndex );
    void SetArtifactStore( AI_ARTIFACT_STORE* aStore );
    void SetSessionStore( AI_NEXT_ACTION_SESSION_STORE* aStore );
    void SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW aWindow );
    void SetProvider( std::unique_ptr<AI_PROVIDER> aProvider, AI_MODEL_CONTEXT_WINDOW aWindow );

    std::optional<AI_SUGGESTION_RECORD> Update(
            const AI_SUGGESTION_TRIGGER& aTrigger,
            std::function<bool()> aCancelCheck = {} );
    std::optional<AI_SUGGESTION_RECORD> AddPublishedSuggestion(
            AI_SUGGESTION_RECORD aSuggestion );
    std::vector<AI_SUGGESTION_RECORD> Suggestions() const;
    std::optional<AI_SUGGESTION_RECORD> FindSuggestion( uint64_t aSuggestionId ) const;
    std::optional<uint64_t> LatestActiveSuggestionId() const;
    bool CanPreview( uint64_t aSuggestionId ) const;
    bool CanAccept( uint64_t aSuggestionId ) const;
    bool BeginPreview( uint64_t aSuggestionId, AI_PREVIEW_MANAGER& aPreviewManager );
    bool Accept( uint64_t aSuggestionId, AI_EDIT_SESSION& aEditSession,
                 const AI_CONTEXT_VERSION& aCurrentContextVersion );
    bool Accept( uint64_t aSuggestionId, AI_EDIT_SESSION& aEditSession,
                 const AI_NEXT_ACTION_CONTEXT_VERSION& aCurrentContextVersion );
    bool RecordSuggestionGateResult( uint64_t aSuggestionId, const wxString& aKey,
                                     const AI_NEXT_ACTION_GATE_RESULT& aGate );
    bool MarkAccepted( uint64_t aSuggestionId );
    bool Reject( uint64_t aSuggestionId );
    bool Expire( uint64_t aSuggestionId );
    size_t ExpireActive();
    size_t ExpireStale( const AI_CONTEXT_VERSION& aCurrentVersion );
    size_t ExpireStale( const AI_NEXT_ACTION_CONTEXT_VERSION& aCurrentVersion );

    const std::vector<AI_NEXT_ACTION_RUNTIME_STEP>& Steps() const { return m_Steps; }
    const std::vector<AI_NEXT_ACTION_ATTEMPT_RECORD>& Attempts() const
    {
        return m_Attempts;
    }
    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> ReplayTraceRecords() const;

private:
    AI_OBSERVATION_PACKET buildObservationPacket( const AI_SEMANTIC_EVENT& aEvent );
    AI_NEXT_ACTION_LLM_DECISION runDecisionTurn(
            AI_PROVIDER& aProvider,
            const AI_NEXT_ACTION_RUNTIME_STEP& aStep,
            const AI_OBSERVATION_PACKET& aObservation,
            const wxString& aEventReason,
            const std::function<bool()>& aCancelCheck );
    AI_NEXT_ACTION_REVIEW_DECISION runReviewTurn(
            AI_PROVIDER& aProvider,
            const AI_NEXT_ACTION_RUNTIME_STEP& aStep,
            const AI_OBSERVATION_PACKET& aObservation,
            AI_NEXT_ACTION_ATTEMPT_RECORD& aAttempt,
            AI_EXECUTION_SESSION& aFrame,
            const std::vector<AI_TOOL_CALL_RECORD>& aInitialToolResults = {},
            const std::vector<AI_PROVIDER_INPUT_BLOCK>& aRuntimeFeedbackBlocks = {},
            const std::function<bool()>& aCancelCheck = {} );
    AI_PROVIDER_RESPONSE generateWithToolLoop(
            AI_PROVIDER& aProvider,
            AI_PROVIDER_REQUEST aRequest,
            const AI_OBSERVATION_PACKET& aObservation,
            AI_NEXT_ACTION_ATTEMPT_RECORD* aAttempt,
            AI_EXECUTION_SESSION* aFrame,
            const std::function<bool()>& aCancelCheck );
    std::vector<AI_MODEL_TOOL_DEFINITION> callableModelTools( AI_NEXT_ACTION_TOOL_PHASE aPhase ) const;
    using ATTEMPT_FRAME = std::pair<AI_NEXT_ACTION_ATTEMPT_RECORD, std::unique_ptr<AI_EXECUTION_SESSION>>;
    ATTEMPT_FRAME buildAttempt(
            const AI_NEXT_ACTION_RUNTIME_STEP& aStep,
            const AI_OBSERVATION_PACKET& aObservation,
            size_t aCandidateIndex,
            const AI_SUGGESTION_RECORD* aSeed );
    AI_NEXT_ACTION_PUBLISH_DECISION buildPublishDecision(
            const AI_NEXT_ACTION_RUNTIME_STEP& aStep,
            const AI_NEXT_ACTION_ATTEMPT_RECORD& aAttempt,
            const AI_EXECUTION_SESSION& aFrame,
            const AI_NEXT_ACTION_REVIEW_DECISION& aReview );
    AI_SUGGESTION_RECORD publishAttempt(
            const AI_NEXT_ACTION_RUNTIME_STEP& aStep,
            const AI_OBSERVATION_PACKET& aObservation,
            const AI_NEXT_ACTION_ATTEMPT_RECORD& aAttempt,
            const AI_NEXT_ACTION_PUBLISH_DECISION& aPublish );
    std::optional<AI_SUGGESTION_RECORD> storeSuggestion(
            AI_SUGGESTION_RECORD aSuggestion );
    AI_SUGGESTION_RECORD* findMutable( uint64_t aSuggestionId );
    void recordAcceptedSuggestionMemory( const AI_SUGGESTION_RECORD& aSuggestion ) const;
    uint64_t conversationIdForEvent( const AI_SEMANTIC_EVENT& aEvent );
    AI_AGENT_SESSION_RUNTIME& sessionRuntimeForConversation(
            uint64_t aConversationId );
    void prepareProviderMessageContext( AI_PROVIDER_REQUEST& aRequest );
    void recordProviderExchange( const AI_PROVIDER_REQUEST& aRequest,
                                 const AI_PROVIDER_RESPONSE& aResponse );
    void persistSession( uint64_t aConversationId ) const;

    std::mutex                                m_ProfileMutex;
    std::shared_ptr<AI_PROVIDER>              m_Provider;
    AI_PROMPT_TRACE_STORE*                    m_PromptTraceStore = nullptr;
    AI_MEMORY_STORE*                          m_MemoryStore = nullptr;
    AI_LOCAL_TEXT_MEMORY_INDEX*               m_LocalTextMemoryIndex = nullptr;
    AI_ARTIFACT_STORE*                        m_ArtifactStore = nullptr;
    AI_NEXT_ACTION_SESSION_STORE*             m_SessionStore = nullptr;
    AI_NEXT_ACTION_SCHEDULER                  m_Scheduler;
    AI_NEXT_ACTION_TOOL_REGISTRY              m_Tools;
    AI_SESSION_SHADOW_BOARD_SEEDER*           m_ShadowBoardSeeder = nullptr;
    AI_ACTIVITY_LOG                           m_ToolActivityLog{ 4096 };
    std::function<AI_NEXT_ACTION_CONTEXT_VERSION()> m_CurrentContextSampler;
    uint64_t                                  m_NextStepId = 1;
    uint64_t                                  m_NextObservationId = 1;
    uint64_t                                  m_NextAttemptId = 1;
    uint64_t                                  m_NextSuggestionId = 1;
    uint64_t                                  m_NextLeaseId = 1;
    uint64_t                                  m_NextConversationId = 1;
    uint64_t                                  m_ActiveConversationId = 0;
    bool                                      m_ActiveHistoryFileOwned = false;
    wxString                                  m_ActiveConversationKey;
    AI_MODEL_CONTEXT_WINDOW                   m_ModelContextWindow;
    std::map<uint64_t, AI_AGENT_SESSION_RUNTIME> m_ConversationSessions;
    std::map<uint64_t, wxString>              m_ConversationKeys;
    std::vector<AI_NEXT_ACTION_RUNTIME_STEP>  m_Steps;
    std::vector<AI_NEXT_ACTION_ATTEMPT_RECORD> m_Attempts;
    std::vector<AI_SUGGESTION_RECORD>         m_Suggestions;
};
