#include <boost/test/unit_test.hpp>

#include <json_common.h>
#include <kisurf/ai/ai_activity_log.h>
#include <kisurf/ai/ai_artifact_store.h>
#include <kisurf/ai/ai_local_text_memory.h>
#include <kisurf/ai/ai_memory_store.h>
#include <kisurf/ai/ai_next_action_runtime.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_script_operation_runtime.h>
#include <kisurf/ai/ai_script_execution_service.h>
#include <kisurf/ai/ai_script_tool_contract.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf/ai/ai_tool_result_materializer.h>

#include <algorithm>
#include <vector>
#include <wx/arrstr.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/string.h>

namespace
{
std::string toolTestUtf8( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() )
                         : std::string();
}


wxString uniqueToolExecutionPath( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "kstool" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetName( path.GetName() + wxS( "-" ) + aSuffix );
    path.SetExt( wxS( "jsonl" ) );

    if( wxFileExists( path.GetFullPath() ) )
        wxRemoveFile( path.GetFullPath() );

    return path.GetFullPath();
}


wxString delegatedEnvelopeJson( const wxString& aToolName,
                                const wxString& aPayloadJson,
                                AI_TOOL_EFFECT_CLASS aEffectClass =
                                        AI_TOOL_EFFECT_CLASS::ReadOnly,
                                bool aStateChanged = false )
{
    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aToolName;
    envelope.m_Ok = true;
    envelope.m_Status = wxS( "success" );
    envelope.m_EffectClass = aEffectClass;
    envelope.m_Message = wxS( "delegated session tool completed" );
    envelope.m_PayloadJson = aPayloadJson;
    envelope.m_StateChanged = aStateChanged;
    envelope.m_BoardChanged =
            aEffectClass == AI_TOOL_EFFECT_CLASS::LiveMutation
            && aStateChanged;
    return envelope.ToJsonString();
}


class CAPTURING_SCRIPT_PYTHON_WORKER : public AI_PYTHON_WORKER
{
public:
    explicit CAPTURING_SCRIPT_PYTHON_WORKER( AI_PYTHON_SCRIPT_RESULT aResult ) :
            m_Result( std::move( aResult ) )
    {
    }

    bool IsConnected() const override
    {
        return true;
    }

    AI_PYTHON_SCRIPT_RESULT RunScript( const AI_EXECUTION_SESSION&,
                                   const AI_PYTHON_SCRIPT_REQUEST& aRequest ) override
    {
        ++m_RunCount;
        m_LastRequest = aRequest;
        return m_Result;
    }

    int                    m_RunCount = 0;
    AI_PYTHON_SCRIPT_REQUEST m_LastRequest;
    AI_PYTHON_SCRIPT_RESULT  m_Result;
};
}

class FAKE_REGISTERED_TOOL : public AI_TOOL_BASE
{
public:
    FAKE_REGISTERED_TOOL( wxString aName, wxString aDescription,
                          AI_TOOL_EFFECT_CLASS aEffectClass,
                          wxString aResultPayloadJson ) :
            m_Name( std::move( aName ) ),
            m_Description( std::move( aDescription ) ),
            m_EffectClass( aEffectClass ),
            m_ResultPayloadJson( std::move( aResultPayloadJson ) )
    {
    }

    wxString Name() const override
    {
        return m_Name;
    }

    wxString Description() const override
    {
        return m_Description;
    }

    wxString ParametersSchemaJson() const override
    {
        return wxS( "{\"type\":\"object\",\"properties\":{\"value\":{\"type\":\"string\"}}}" );
    }

    AI_TOOL_EFFECT_CLASS EffectClass() const override
    {
        return m_EffectClass;
    }

    wxString ResultSchemaJson() const override
    {
        return m_ResultSchemaJson;
    }

    wxString UseConstraints() const override
    {
        return m_UseConstraints;
    }

    wxString CapabilityFlagsJson() const override
    {
        return m_CapabilityFlagsJson;
    }

    wxString TargetRequirementsJson() const override
    {
        return m_TargetRequirementsJson;
    }

    wxString PolicyRequirementsJson() const override
    {
        return m_PolicyRequirementsJson;
    }

    wxString ObservabilityMetadataJson() const override
    {
        return m_ObservabilityMetadataJson;
    }

    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override
    {
        return aProfile == AI_AGENT_PROFILE_KIND::Chat;
    }

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override
    {
        m_Executed = true;
        m_LastExecutionId = aContext.m_ExecutionId;
        m_LastProfileContext = aContext.m_ProfileContext;
        m_LastArguments = aArguments;

        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Succeeded = m_ShouldSucceed;
        output.m_Status = m_ShouldSucceed ? wxString( wxS( "success" ) )
                                          : wxString( wxS( "failed" ) );
        output.m_Message = m_ShouldSucceed ? wxString( wxS( "registered tool executed" ) )
                                           : wxString( wxS( "registered tool failed" ) );
        output.m_ErrorCode = m_ShouldSucceed ? wxString() : wxString( wxS( "invalid_arguments" ) );
        output.m_PayloadJson = m_ResultPayloadJson;
        output.m_ModelVisibleResultJson = m_ModelVisibleResultJson;
        output.m_StateChanged = m_StateChanged;
        return output;
    }

    wxString             m_Name;
    wxString             m_Description;
    AI_TOOL_EFFECT_CLASS m_EffectClass;
    wxString             m_ResultPayloadJson;
    wxString             m_ResultSchemaJson;
    wxString             m_UseConstraints;
    wxString             m_CapabilityFlagsJson;
    wxString             m_TargetRequirementsJson;
    wxString             m_PolicyRequirementsJson;
    wxString             m_ObservabilityMetadataJson;
    wxString             m_ModelVisibleResultJson;
    bool                 m_ShouldSucceed = true;
    bool                 m_StateChanged = false;
    bool                 m_Executed = false;
    uint64_t             m_LastExecutionId = 0;
    const void*          m_LastProfileContext = nullptr;
    nlohmann::json       m_LastArguments;
};


class HIDDEN_REGISTERED_TOOL : public FAKE_REGISTERED_TOOL
{
public:
    using FAKE_REGISTERED_TOOL::FAKE_REGISTERED_TOOL;

    bool VisibleToModel( AI_AGENT_PROFILE_KIND aProfile ) const override
    {
        (void) aProfile;
        return false;
    }
};


class FAKE_HANDLER_TOOL_TARGET : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;
        m_LastToolCall = aToolCall;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = m_Allow;
        result.m_Executed = m_Execute;
        result.m_ErrorCode = m_ErrorCode;
        result.m_Message = m_Message;
        result.m_ResultJson = m_ResultJson;
        return result;
    }

    int                       m_CallCount = 0;
    bool                      m_Allow = true;
    bool                      m_Execute = true;
    wxString                  m_ErrorCode;
    wxString                  m_Message = wxS( "handler completed" );
    wxString                  m_ResultJson = wxS( "{\"legacy\":\"payload\"}" );
    AI_PROVIDER_REQUEST       m_LastRequest;
    AI_TOOL_CALL_RECORD       m_LastToolCall;
};


class FAKE_EXECUTION_BOUNDARY : public AI_TOOL_EXECUTION_BOUNDARY
{
public:
    bool BeginRequest( const AI_PROVIDER_REQUEST& aRequest,
                       wxString& aError ) override
    {
        m_Events.push_back( wxString::Format( wxS( "begin:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastBeginRequestId = aRequest.m_RequestId;

        if( !m_BeginSucceeds )
        {
            aError = wxS( "editor busy" );
            return false;
        }

        return true;
    }

    void RecordMutationExecution( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                  const AI_TOOL_BASE& aTool ) override
    {
        m_Events.push_back( wxS( "mutation:" ) + aTool.Name() );
        m_MutationExecutionIds.push_back( aContext.m_ExecutionId );
    }

    bool CommitRequest( const AI_PROVIDER_REQUEST& aRequest,
                        wxString& aError ) override
    {
        m_Events.push_back( wxString::Format( wxS( "commit:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastCommitRequestId = aRequest.m_RequestId;

        if( !m_CommitSucceeds )
        {
            aError = wxS( "commit failed" );
            return false;
        }

        return true;
    }

    void RollbackRequest( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        m_Events.push_back( wxString::Format( wxS( "rollback:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastRollbackRequestId = aRequest.m_RequestId;
    }

    bool                  m_BeginSucceeds = true;
    bool                  m_CommitSucceeds = true;
    uint64_t              m_LastBeginRequestId = 0;
    uint64_t              m_LastCommitRequestId = 0;
    uint64_t              m_LastRollbackRequestId = 0;
    std::vector<uint64_t> m_MutationExecutionIds;
    std::vector<wxString> m_Events;
};


class FAKE_EXECUTION_REVERT_SERVICE : public AI_EXECUTION_REVERT_SERVICE
{
public:
    AI_EXECUTION_REVERT_RESULT RevertExecution( uint64_t aExecutionId ) override
    {
        ++m_CallCount;
        m_LastExecutionId = aExecutionId;

        AI_EXECUTION_REVERT_RESULT result;
        result.m_Ok = m_ShouldSucceed;
        result.m_Status = m_ShouldSucceed ? wxString( wxS( "reverted" ) )
                                          : wxString( wxS( "failed" ) );
        result.m_ErrorCode = m_ShouldSucceed ? wxString()
                                             : wxString( wxS( "execution_not_revertible" ) );
        result.m_Message = m_ShouldSucceed
                                   ? wxString( wxS( "execution reverted" ) )
                                   : wxString( wxS( "execution is not the latest AI undo step" ) );
        result.m_StateChanged = m_ShouldSucceed;
        result.m_PayloadJson = wxString::Format(
                wxS( "{\"service_execution_id\":%llu}" ),
                static_cast<unsigned long long>( aExecutionId ) );
        return result;
    }

    int      m_CallCount = 0;
    uint64_t m_LastExecutionId = 0;
    bool     m_ShouldSucceed = true;
};


BOOST_AUTO_TEST_SUITE( AiToolExecution )


BOOST_AUTO_TEST_CASE( AtomicOperationsAreAvailableOnlyThroughScriptTool )
{
    FAKE_HANDLER_TOOL_TARGET         chatTarget;
    AI_NEXT_ACTION_TOOL_REGISTRY     nextActionTarget;
    AI_TOOL_REGISTRY                 chatRegistry;
    AI_TOOL_REGISTRY                 nextActionRegistry;

    RegisterChatSessionRuntimeTools( chatRegistry, chatTarget );
    RegisterNextActionRuntimeTools( nextActionRegistry, nextActionTarget );

    BOOST_CHECK( chatRegistry.Find( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( nextActionRegistry.Find( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( !chatRegistry.Find( wxS( "kisurf_run_atomic_operation" ) ) );
    BOOST_CHECK( !nextActionRegistry.Find( wxS( "kisurf_run_atomic_operation" ) ) );
}


BOOST_AUTO_TEST_CASE( SharedScriptToolContractDeclaresAtomicOperationEntries )
{
    const nlohmann::json entries =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::AtomicOperationEntriesJson();

    BOOST_CHECK( std::find( entries.begin(), entries.end(), "pcb.create_via" )
                 != entries.end() );
    BOOST_CHECK( std::find( entries.begin(), entries.end(),
                            "pcb.create_track_segment" )
                 != entries.end() );
    BOOST_CHECK( std::find( entries.begin(), entries.end(),
                            "surface.apply_patch" )
                 != entries.end() );

    const nlohmann::json contract =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::RuntimeContractJson(
                    "current_board", true );

    BOOST_CHECK_EQUAL( contract.value( "backend", std::string() ),
                       "current_board_operation_loop" );
    BOOST_CHECK_EQUAL( contract.value( "execution_target", std::string() ),
                       "current_board" );
    BOOST_CHECK( !contract.value( "raw_board_access", true ) );
    BOOST_CHECK( contract.value( "script_lowers_to_atomic_ops", false ) );
    BOOST_CHECK_EQUAL( contract["atomic_operation_entries"].dump(),
                       entries.dump() );
}


BOOST_AUTO_TEST_CASE( SharedScriptToolContractDeclaresOperationContracts )
{
    const nlohmann::json contracts =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::OperationContractsJson();

    BOOST_REQUIRE( contracts.contains( "pcb.create_via" ) );
    BOOST_REQUIRE( contracts.contains( "pcb.delete_items" ) );
    BOOST_REQUIRE( contracts.contains( "pcb.move_items" ) );
    BOOST_REQUIRE( contracts.contains( "surface.apply_patch" ) );

    BOOST_CHECK( contracts["pcb.create_via"]["required"].dump().find(
                         "position" ) != std::string::npos );
    BOOST_CHECK( contracts["pcb.delete_items"]["properties"].contains(
            "filter" ) );
    BOOST_CHECK( contracts["pcb.move_items"]["properties"].contains(
            "target_positions" ) );
    BOOST_CHECK( contracts["surface.apply_patch"]["required"].dump().find(
                         "surface_id" ) != std::string::npos );
    BOOST_CHECK( contracts["surface.apply_patch"]["properties"].contains(
            "patch" ) );
    BOOST_CHECK_EQUAL( contracts.dump().find( "shortcut" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( ScriptOperationRuntimeDefaultsToCanonicalRunScriptToolName )
{
    AI_SCRIPT_OPERATION_BATCH_OPTIONS options;

    BOOST_CHECK_EQUAL( options.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK_NE( options.m_ToolName,
                    wxString( wxS( "script_run_bounded_plan" ) ) );
    BOOST_CHECK_EQUAL( options.m_StepLabel,
                       wxString( wxS( "script operation batch" ) ) );
    BOOST_CHECK_EQUAL( options.m_StepLabel.Find( wxS( "bounded plan" ) ),
                       wxNOT_FOUND );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceProvidesProfileRunScriptPolicies )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY chatPolicy =
            AI_SCRIPT_EXECUTION_SERVICE::ChatRunScriptArgumentPolicy();
    BOOST_CHECK( chatPolicy.m_AllowQueries );
    BOOST_CHECK_EQUAL( chatPolicy.m_DefaultMaxOperationCount, 256 );
    BOOST_CHECK_EQUAL( chatPolicy.m_MaxOperationCountCap, 256 );
    BOOST_CHECK_EQUAL( chatPolicy.m_OperationLimitExceededErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );

    AI_SCRIPT_RUN_ARGUMENT_POLICY nextActionPolicy =
            AI_SCRIPT_EXECUTION_SERVICE::NextActionRunScriptArgumentPolicy();
    BOOST_CHECK( !nextActionPolicy.m_AllowQueries );
    BOOST_CHECK_EQUAL( nextActionPolicy.m_DefaultMaxOperationCount, 32 );
    BOOST_CHECK_EQUAL( nextActionPolicy.m_MaxOperationCountCap, 32 );
    BOOST_CHECK_EQUAL( nextActionPolicy.m_OperationLimitExceededErrorCode,
                       wxString( wxS( "script_budget_exceeded" ) ) );
    BOOST_CHECK( nextActionPolicy.m_OperationLimitExceededMessage.Contains(
            wxS( "hidden attempt" ) ) );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceValidatesCanonicalRunScriptArguments )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy;
    policy.m_AllowQueries = true;
    policy.m_DefaultMaxOperationCount = 256;
    policy.m_MaxOperationCountCap = 256;

    nlohmann::json args = {
        { "script", "session.query_board_summary()" },
        { "language", "python" },
        { "metadata", { { "script_id", "script-shared-args" } } },
        { "queries", nlohmann::json::array() },
        { "max_operation_count", 12 }
    };

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT result =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    args, policy );

    BOOST_REQUIRE_MESSAGE( result.m_Ok, result.m_Message.ToStdString() );
    BOOST_CHECK_EQUAL( result.m_Arguments.m_Script,
                       wxString( wxS( "session.query_board_summary()" ) ) );
    BOOST_CHECK_EQUAL( result.m_Arguments.m_ScriptId,
                       wxString( wxS( "script-shared-args" ) ) );
    BOOST_CHECK_EQUAL( result.m_Arguments.m_MaxOperationCount, 12 );
    BOOST_CHECK( result.m_AcceptedParameters.dump().find( "prefetched_facts" )
                 == std::string::npos );
    BOOST_CHECK( result.m_Arguments.m_PrefetchedFacts.empty()
                 || result.m_Arguments.m_PrefetchedFacts.is_object() );
    BOOST_CHECK( !result.m_Arguments.m_PrefetchedFacts.contains( "queries" ) );
    BOOST_CHECK( result.m_Arguments.m_Queries.is_array() );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceRejectsMetadataIdLegacyAlias )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy;
    policy.m_AllowQueries = true;
    policy.m_DefaultMaxOperationCount = 256;
    policy.m_MaxOperationCountCap = 256;

    nlohmann::json args = {
        { "script", "session.query_board_summary()" },
        { "metadata", { { "id", "legacy-script-id" } } }
    };

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT result =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    args, policy );

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK_EQUAL( result.m_UnsupportedArgument,
                       wxString( wxS( "metadata.id" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "metadata.id" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "metadata.script_id" ) ) );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceRejectsManualPrefetchedFactsArgument )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy;
    policy.m_AllowQueries = true;
    policy.m_DefaultMaxOperationCount = 256;
    policy.m_MaxOperationCountCap = 256;

    nlohmann::json args = {
        { "script", "session.query_board_summary()" },
        { "prefetched_facts", { { "queries", nlohmann::json::array() } } }
    };

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT result =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    args, policy );

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK_EQUAL( result.m_UnsupportedArgument,
                       wxString( wxS( "prefetched_facts" ) ) );
    BOOST_CHECK( result.m_AcceptedParameters.dump().find( "prefetched_facts" )
                 == std::string::npos );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceRejectsProfileSpecificRunScriptArguments )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY nextActionPolicy;
    nextActionPolicy.m_AllowQueries = false;
    nextActionPolicy.m_DefaultMaxOperationCount = 32;
    nextActionPolicy.m_MaxOperationCountCap = 32;
    nextActionPolicy.m_OperationLimitExceededErrorCode =
            wxS( "script_budget_exceeded" );

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT queriesResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "queries", nlohmann::json::array() } },
                    nextActionPolicy );

    BOOST_CHECK( !queriesResult.m_Ok );
    BOOST_CHECK_EQUAL( queriesResult.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK_EQUAL( queriesResult.m_UnsupportedArgument,
                       wxString( wxS( "queries" ) ) );

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT limitResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "max_operation_count", 33 } },
                    nextActionPolicy );

    BOOST_CHECK( !limitResult.m_Ok );
    BOOST_CHECK_EQUAL( limitResult.m_ErrorCode,
                       wxString( wxS( "script_budget_exceeded" ) ) );
    BOOST_CHECK_EQUAL( limitResult.m_MaxOperationCount, 33 );
    BOOST_CHECK_EQUAL( limitResult.m_RuntimeCap, 32 );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceValidatesQueryPrefetchSchema )
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy =
            AI_SCRIPT_EXECUTION_SERVICE::ChatRunScriptArgumentPolicy();

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT invalidKind =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "queries",
                        nlohmann::json::array(
                                { { { "kind", "query.everything" } } } ) } },
                    policy );

    BOOST_CHECK( !invalidKind.m_Ok );
    BOOST_CHECK_EQUAL( invalidKind.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( invalidKind.m_Message.Contains(
            wxS( "Unsupported kisurf_run_script query kind" ) ) );

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT invalidFilter =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "queries",
                        nlohmann::json::array(
                                { { { "kind", "query.items" },
                                    { "filter",
                                      { { "type", "footprint" },
                                        { "legacy_type", "module" } } } } } ) } },
                    policy );

    BOOST_CHECK( !invalidFilter.m_Ok );
    BOOST_CHECK_EQUAL( invalidFilter.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( invalidFilter.m_Message.Contains(
            wxS( "filter does not accept 'legacy_type'" ) ) );
    BOOST_CHECK( invalidFilter.m_Message.Contains( wxS( "queries[0]" ) ) );

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT aliasType =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "queries",
                        nlohmann::json::array(
                                { { { "kind", "query.items" },
                                    { "filter", { { "type", "tracks" } } } } } ) } },
                    policy );

    BOOST_CHECK( !aliasType.m_Ok );
    BOOST_CHECK_EQUAL( aliasType.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( aliasType.m_Message.Contains(
            wxS( "filter type does not accept 'tracks'" ) ) );
    BOOST_CHECK( aliasType.m_Message.Contains( wxS( "queries[0]" ) ) );
    BOOST_CHECK( !aliasType.m_Message.Lower().Contains( wxS( "retry" ) ) );

    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT unplacedFootprints =
            AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
                    { { "script", "pass" },
                      { "queries",
                        nlohmann::json::array(
                                { { { "kind",
                                      "query.unplaced_footprints" } } } ) } },
                    policy );

    BOOST_CHECK_MESSAGE( unplacedFootprints.m_Ok,
                         unplacedFootprints.m_Message.ToStdString() );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceBuildsSharedRunScriptResultPayloads )
{
    AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS chatPayloadOptions;
    chatPayloadOptions.m_Status = wxS( "script_executed" );
    chatPayloadOptions.m_Mode = wxS( "chat_direct" );
    chatPayloadOptions.m_ExecutionTarget = wxS( "current_board" );
    chatPayloadOptions.m_ScriptId = wxS( "script-shared-result" );
    chatPayloadOptions.m_PythonWorker = wxS( "connected" );
    chatPayloadOptions.m_ScriptRuntimeBackend =
            wxS( "current_board_operation_loop" );
    chatPayloadOptions.m_OperationCount = 2;
    chatPayloadOptions.m_MaxOperationCount = 256;
    chatPayloadOptions.m_AppliedOperationCount = 2;
    chatPayloadOptions.m_JournaledOperationCount = 0;
    chatPayloadOptions.m_BoardMutated = true;
    chatPayloadOptions.m_OperationResults =
            nlohmann::json::array( { { { "status", "success" } } } );
    chatPayloadOptions.m_CurrentBoardApply =
            { { "status", "applied" }, { "applied_operation_count", 2 } };

    nlohmann::json chatPayload =
            AI_SCRIPT_EXECUTION_SERVICE::RunScriptResultPayload(
                    chatPayloadOptions );

    BOOST_CHECK_EQUAL( chatPayload["tool"].get<std::string>(),
                       "kisurf_run_script" );
    BOOST_CHECK_EQUAL( chatPayload["status"].get<std::string>(),
                       "script_executed" );
    BOOST_CHECK_EQUAL( chatPayload["mode"].get<std::string>(),
                       "chat_direct" );
    BOOST_CHECK_EQUAL( chatPayload["execution_target"].get<std::string>(),
                       "current_board" );
    BOOST_CHECK_EQUAL( chatPayload["operation_count"].get<size_t>(), 2 );
    BOOST_CHECK_EQUAL( chatPayload["max_operation_count"].get<size_t>(), 256 );
    BOOST_CHECK( chatPayload["board_mutated"].get<bool>() );
    BOOST_CHECK( !chatPayload.contains( "retryable" ) );
    BOOST_CHECK( !chatPayload.contains( "retry_hint" ) );

    AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS hiddenPayloadOptions;
    hiddenPayloadOptions.m_Status = wxS( "python_worker_unavailable" );
    hiddenPayloadOptions.m_ExecutionTarget = wxS( "hidden_attempt" );
    hiddenPayloadOptions.m_ScriptArgumentRecognized = true;
    hiddenPayloadOptions.m_RawBoardAccess = false;
    hiddenPayloadOptions.m_DirectPublish = false;
    hiddenPayloadOptions.m_MutationApplied = false;
    hiddenPayloadOptions.m_CheckpointFirst = false;
    hiddenPayloadOptions.m_JournalFirst = false;

    nlohmann::json hiddenPayload =
            AI_SCRIPT_EXECUTION_SERVICE::RunScriptResultPayload(
                    hiddenPayloadOptions );

    BOOST_CHECK_EQUAL( hiddenPayload["tool"].get<std::string>(),
                       "kisurf_run_script" );
    BOOST_CHECK_EQUAL( hiddenPayload["status"].get<std::string>(),
                       "python_worker_unavailable" );
    BOOST_CHECK_EQUAL( hiddenPayload["execution_target"].get<std::string>(),
                       "hidden_attempt" );
    BOOST_CHECK( hiddenPayload["script_argument_recognized"].get<bool>() );
    BOOST_CHECK( !hiddenPayload["raw_board_access"].get<bool>() );
    BOOST_CHECK( !hiddenPayload["direct_publish"].get<bool>() );
    BOOST_CHECK( !hiddenPayload["mutation_applied"].get<bool>() );
    BOOST_CHECK( !hiddenPayload.contains( "retryable" ) );
    BOOST_CHECK( !hiddenPayload.contains( "retry_hint" ) );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceChecksSharedOperationBudgets )
{
    AI_SCRIPT_OPERATION_BUDGET_OPTIONS chatBudget;
    chatBudget.m_ErrorCode = wxS( "script_operation_budget_exceeded" );
    chatBudget.m_Message = wxS( "Python script produced 3 operations, exceeding "
                                "the max_operation_count limit of 2." );
    chatBudget.m_OperationCount = 3;
    chatBudget.m_MaxOperationCount = 2;
    chatBudget.m_BoardMutated = false;

    AI_SCRIPT_OPERATION_BUDGET_RESULT chatResult =
            AI_SCRIPT_EXECUTION_SERVICE::CheckOperationBudget( chatBudget );

    BOOST_CHECK( !chatResult.m_Ok );
    BOOST_CHECK_EQUAL( chatResult.m_ErrorCode,
                       wxString( wxS( "script_operation_budget_exceeded" ) ) );
    BOOST_CHECK( chatResult.m_Message.Contains( wxS( "3 operations" ) ) );
    BOOST_CHECK_EQUAL( chatResult.m_Payload["status"].get<std::string>(),
                       "script_operation_budget_exceeded" );
    BOOST_CHECK_EQUAL( chatResult.m_Payload["operation_count"].get<size_t>(),
                       3 );
    BOOST_CHECK_EQUAL( chatResult.m_Payload["max_operation_count"].get<size_t>(),
                       2 );
    BOOST_CHECK( !chatResult.m_Payload["board_mutated"].get<bool>() );
    BOOST_CHECK( !chatResult.m_Payload.contains( "retryable" ) );
    BOOST_CHECK( !chatResult.m_Payload.contains( "retry_hint" ) );

    AI_SCRIPT_OPERATION_BUDGET_OPTIONS nextActionBudget;
    nextActionBudget.m_ErrorCode = wxS( "script_budget_exceeded" );
    nextActionBudget.m_Message = wxS( "Python script produced more operations "
                                      "than the requested Next Action limit." );
    nextActionBudget.m_ExecutionTarget = wxS( "hidden_attempt" );
    nextActionBudget.m_OperationCount = 4;
    nextActionBudget.m_MaxOperationCount = 1;
    nextActionBudget.m_MutationApplied = false;

    AI_SCRIPT_OPERATION_BUDGET_RESULT nextActionResult =
            AI_SCRIPT_EXECUTION_SERVICE::CheckOperationBudget(
                    nextActionBudget );

    BOOST_CHECK( !nextActionResult.m_Ok );
    BOOST_CHECK_EQUAL( nextActionResult.m_ErrorCode,
                       wxString( wxS( "script_budget_exceeded" ) ) );
    BOOST_CHECK_EQUAL(
            nextActionResult.m_Payload["execution_target"].get<std::string>(),
            "hidden_attempt" );
    BOOST_CHECK( !nextActionResult.m_Payload["mutation_applied"].get<bool>() );
    BOOST_CHECK( !nextActionResult.m_Payload.contains( "retryable" ) );
    BOOST_CHECK( !nextActionResult.m_Payload.contains( "retry_hint" ) );

    nextActionBudget.m_OperationCount = 1;
    AI_SCRIPT_OPERATION_BUDGET_RESULT withinBudget =
            AI_SCRIPT_EXECUTION_SERVICE::CheckOperationBudget(
                    nextActionBudget );

    BOOST_CHECK( withinBudget.m_Ok );
    BOOST_CHECK( withinBudget.m_ErrorCode.IsEmpty() );
    BOOST_CHECK( withinBudget.m_Payload.is_object() );
    BOOST_CHECK( withinBudget.m_Payload.empty() );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceBuildsPythonScriptRequestFromSessionTarget )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 77;
    options.m_BoardId = wxS( "script-target-board" );
    options.m_BaseHash = wxS( "script-target-base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_SCRIPT_RUN_ARGUMENTS arguments;
    arguments.m_Script = wxS( "session.query_board_summary()" );
    arguments.m_ScriptId = wxS( "script-target-binding" );
    arguments.m_PrefetchedFacts =
            { { "queries",
                nlohmann::json::array(
                        { { { "kind", "query.board_summary" },
                            { "result", { { "status", "success" } } } } } ) } };

    AI_PYTHON_SCRIPT_REQUEST request =
            AI_SCRIPT_EXECUTION_SERVICE::BuildRunScriptRequest(
                    session, arguments );

    BOOST_CHECK_EQUAL( request.m_SessionId, session.SessionId() );
    BOOST_CHECK_EQUAL( request.m_BoardId, session.BoardId() );
    BOOST_CHECK_EQUAL( request.m_BaseHash, session.BaseHash() );
    BOOST_CHECK_EQUAL( request.m_Epoch, session.Epoch() );
    BOOST_CHECK_EQUAL( request.m_ScriptText,
                       wxString( wxS( "session.query_board_summary()" ) ) );
    BOOST_CHECK_EQUAL( request.m_ScriptId,
                       wxString( wxS( "script-target-binding" ) ) );
    BOOST_CHECK( request.m_PrefetchedFactsJson.Contains(
            wxS( "query.board_summary" ) ) );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceInvokesPythonWorkerWithBoundScriptRequest )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 88;
    options.m_BoardId = wxS( "script-worker-board" );
    options.m_BaseHash = wxS( "script-worker-base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_SCRIPT_RUN_ARGUMENTS arguments;
    arguments.m_Script = wxS( "session.query_nets()" );
    arguments.m_ScriptId = wxS( "script-worker-invocation" );
    arguments.m_PrefetchedFacts = { { "source", "unit-test" } };

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_Stdout = wxS( "worker stdout" );
    workerResult.m_HasSessionContext = true;
    workerResult.m_SessionId = session.SessionId();
    workerResult.m_BoardId = session.BoardId();
    workerResult.m_BaseHash = session.BaseHash();
    workerResult.m_Epoch = session.Epoch();

    CAPTURING_SCRIPT_PYTHON_WORKER worker( workerResult );

    AI_SCRIPT_RUN_INVOCATION_RESULT invocation =
            AI_SCRIPT_EXECUTION_SERVICE::RunPythonScript(
                    worker, session, arguments );

    BOOST_CHECK_EQUAL( worker.m_RunCount, 1 );
    BOOST_CHECK_EQUAL( worker.m_LastRequest.m_ScriptId,
                       wxString( wxS( "script-worker-invocation" ) ) );
    BOOST_CHECK_EQUAL( invocation.m_Request.m_SessionId, session.SessionId() );
    BOOST_CHECK_EQUAL( invocation.m_Request.m_ScriptText,
                       wxString( wxS( "session.query_nets()" ) ) );
    BOOST_CHECK_EQUAL( invocation.m_Result.m_Stdout,
                       wxString( wxS( "worker stdout" ) ) );
    BOOST_CHECK( invocation.m_Result.m_HasSessionContext );
}


BOOST_AUTO_TEST_CASE( ScriptExecutionServiceValidatesPythonScriptResultTarget )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 99;
    options.m_BoardId = wxS( "script-validation-board" );
    options.m_BaseHash = wxS( "script-validation-base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_SCRIPT_RUN_ARGUMENTS arguments;
    arguments.m_Script = wxS( "session.query_items()" );
    AI_PYTHON_SCRIPT_REQUEST request =
            AI_SCRIPT_EXECUTION_SERVICE::BuildRunScriptRequest(
                    session, arguments );

    AI_PYTHON_SCRIPT_RESULT matching;
    matching.m_Ok = true;
    matching.m_HasSessionContext = true;
    matching.m_SessionId = request.m_SessionId;
    matching.m_BoardId = request.m_BoardId;
    matching.m_BaseHash = request.m_BaseHash;
    matching.m_Epoch = request.m_Epoch;

    AI_SCRIPT_TARGET_VALIDATION_RESULT matchingResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidatePythonScriptResultTarget(
                    request, matching );

    BOOST_CHECK( matchingResult.m_Ok );
    BOOST_CHECK( matchingResult.m_ErrorCode.IsEmpty() );

    AI_PYTHON_SCRIPT_RESULT failedWithoutContext;
    failedWithoutContext.m_Ok = false;
    failedWithoutContext.m_ErrorCode = wxS( "python_worker_failed" );

    AI_SCRIPT_TARGET_VALIDATION_RESULT failedWithoutContextResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidatePythonScriptResultTarget(
                    request, failedWithoutContext );

    BOOST_CHECK( failedWithoutContextResult.m_Ok );

    AI_PYTHON_SCRIPT_RESULT stale = matching;
    stale.m_SessionId = request.m_SessionId + 1;

    AI_SCRIPT_TARGET_VALIDATION_RESULT staleResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidatePythonScriptResultTarget(
                    request, stale );

    BOOST_CHECK( !staleResult.m_Ok );
    BOOST_CHECK_EQUAL( staleResult.m_ErrorCode,
                       wxString( wxS( "stale_python_script_result" ) ) );
    BOOST_CHECK( staleResult.m_Message.Contains( wxS( "active session" ) ) );

    AI_PYTHON_SCRIPT_RESULT missingContext;
    missingContext.m_Ok = true;

    AI_SCRIPT_TARGET_VALIDATION_RESULT missingContextResult =
            AI_SCRIPT_EXECUTION_SERVICE::ValidatePythonScriptResultTarget(
                    request, missingContext );

    BOOST_CHECK( !missingContextResult.m_Ok );
    BOOST_CHECK_EQUAL( missingContextResult.m_ErrorCode,
                       wxString( wxS( "missing_python_session_context" ) ) );
}


BOOST_AUTO_TEST_CASE( ScriptOperationRuntimeExecutesOperationBatchIntoSessionJournal )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 101;
    options.m_BoardId = wxS( "pcb-main" );
    options.m_BaseHash = wxS( "base-script-runtime" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    nlohmann::json operations = nlohmann::json::array(
            { { { "kind", "pcb.create_via" },
                { "arguments",
                  { { "alias", "script-via-0" },
                    { "net", "GND" },
                    { "position", { { "x", 1000000 }, { "y", 2000000 } } },
                    { "diameter", 600000 },
                    { "drill", 300000 },
                    { "layer_pair", nlohmann::json::array( { "F.Cu", "B.Cu" } ) } } } } } );

    AI_SCRIPT_OPERATION_BATCH_OPTIONS planOptions;
    planOptions.m_ToolName = wxS( "kisurf_run_script" );
    planOptions.m_CheckpointName = wxS( "before_shared_script_batch" );
    planOptions.m_StepLabel = wxS( "shared script batch" );

    AI_SCRIPT_OPERATION_BATCH_RESULT result =
            AI_SCRIPT_OPERATION_RUNTIME::ExecuteOperationBatch(
                    session, operations, planOptions );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString() );
    BOOST_CHECK_NE( result.m_CheckpointId, 0 );
    BOOST_CHECK_NE( result.m_StepId, 0 );
    BOOST_CHECK_EQUAL( result.m_MergedOperationCount, 1 );
    BOOST_REQUIRE_EQUAL( result.m_LoweredOperations.size(), 1 );
    BOOST_CHECK_EQUAL(
            result.m_LoweredOperations[0].value( "status", std::string() ),
            "operation_executed" );
    BOOST_CHECK_EQUAL(
            result.m_LoweredOperations[0].value( "kind", std::string() ),
            "pcb.create_via" );
    BOOST_CHECK( !result.m_RolledBackFailedPlan );
    BOOST_CHECK( result.m_SessionJournal.contains( "operations" ) );
    BOOST_REQUIRE_EQUAL( session.Journal().Operations().size(), 1 );
    BOOST_CHECK( session.ResolveAlias( wxS( "script-via-0" ) ).has_value() );
}


BOOST_AUTO_TEST_CASE( ScriptOperationRuntimeRollsBackFailedOperationBatch )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 102;
    options.m_BoardId = wxS( "pcb-main" );
    options.m_BaseHash = wxS( "base-script-runtime" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    nlohmann::json operations = nlohmann::json::array(
            { { { "kind", "pcb.create_via" },
                { "arguments",
                  { { "alias", "rollback-via" },
                    { "position", { { "x", 1000000 }, { "y", 2000000 } } },
                    { "diameter", 600000 },
                    { "drill", 300000 } } } },
              { { "kind", "pcb.not_real" },
                { "arguments", nlohmann::json::object() } } } );

    AI_SCRIPT_OPERATION_BATCH_OPTIONS planOptions;
    planOptions.m_ToolName = wxS( "kisurf_run_script" );
    planOptions.m_CheckpointName = wxS( "before_shared_script_batch" );
    planOptions.m_StepLabel = wxS( "shared script batch" );

    AI_SCRIPT_OPERATION_BATCH_RESULT result =
            AI_SCRIPT_OPERATION_RUNTIME::ExecuteOperationBatch(
                    session, operations, planOptions );

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "unsupported_script_operation" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "unsupported operation" ) ) );
    BOOST_CHECK( result.m_RolledBackFailedPlan );
    BOOST_REQUIRE_EQUAL( result.m_LoweredOperations.size(), 2 );
    BOOST_CHECK_EQUAL(
            result.m_LoweredOperations[1].value( "status", std::string() ),
            "unsupported_script_operation" );
    BOOST_CHECK_EQUAL( session.Journal().Operations().size(), 0 );
    BOOST_CHECK( !session.ResolveAlias( wxS( "rollback-via" ) ).has_value() );
}


BOOST_AUTO_TEST_CASE( RegistryProjectsOnlyModelFacingToolFields )
{
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"echoed\":true}" ) ) );

    std::vector<AI_MODEL_TOOL_PROJECTION> chatTools =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::Chat );
    std::vector<AI_MODEL_TOOL_PROJECTION> nextActionTools =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::NextAction );

    BOOST_REQUIRE_EQUAL( chatTools.size(), 1 );
    BOOST_CHECK_EQUAL( chatTools.front().m_Name, wxString( wxS( "test.echo" ) ) );
    BOOST_CHECK_EQUAL( chatTools.front().m_Description,
                       wxString( wxS( "Echo a value." ) ) );
    BOOST_CHECK( chatTools.front().m_ParametersSchemaJson.Contains( wxS( "value" ) ) );
    BOOST_CHECK( chatTools.front().m_CapabilityFlagsJson.IsEmpty() );
    BOOST_CHECK( chatTools.front().m_TargetRequirementsJson.IsEmpty() );
    BOOST_CHECK( chatTools.front().m_PolicyRequirementsJson.IsEmpty() );
    BOOST_CHECK( chatTools.front().m_ObservabilityMetadataJson.IsEmpty() );
    BOOST_CHECK( chatTools.front().m_RuntimeHandlerOpaqueId.IsEmpty() );

    BOOST_CHECK( nextActionTools.empty() );
}


BOOST_AUTO_TEST_CASE( RegistryBuildsProviderToolCatalogFromProjection )
{
    AI_TOOL_REGISTRY registry;
    auto tool = std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"echoed\":true}" ) );
    tool->m_ResultSchemaJson =
            wxS( "{\"type\":\"object\",\"required\":[\"status\"]}" );
    tool->m_UseConstraints =
            wxS( "Return factual results only; do not publish previews." );
    tool->m_CapabilityFlagsJson =
            wxS( "{\"raw_board_access\":false,\"direct_publish\":false}" );
    tool->m_TargetRequirementsJson =
            wxS( "{\"execution_target\":\"current_board\"}" );
    tool->m_PolicyRequirementsJson =
            wxS( "{\"profile\":\"chat\",\"requires_undo_boundary\":true}" );
    tool->m_ObservabilityMetadataJson =
            wxS( "{\"trace_kind\":\"tool_execution\",\"records_execution_id\":true}" );
    registry.Register( std::move( tool ) );

    std::vector<AI_MODEL_TOOL_PROJECTION> projections =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::Chat );

    BOOST_REQUIRE_EQUAL( projections.size(), 1 );
    BOOST_CHECK( projections.front().m_CapabilityFlagsJson.Contains(
            wxS( "raw_board_access" ) ) );
    BOOST_CHECK( projections.front().m_TargetRequirementsJson.Contains(
            wxS( "current_board" ) ) );
    BOOST_CHECK( projections.front().m_PolicyRequirementsJson.Contains(
            wxS( "requires_undo_boundary" ) ) );
    BOOST_CHECK( projections.front().m_ObservabilityMetadataJson.Contains(
            wxS( "records_execution_id" ) ) );

    wxString catalogJson =
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat );
    nlohmann::json catalog = nlohmann::json::parse( catalogJson.ToStdString() );

    BOOST_REQUIRE( catalog.is_array() );
    BOOST_REQUIRE_EQUAL( catalog.size(), 1 );
    BOOST_CHECK_EQUAL( catalog[0]["type"].get<std::string>(), "function" );
    BOOST_CHECK_EQUAL( catalog[0]["function"]["name"].get<std::string>(),
                       "test.echo" );
    const std::string description =
            catalog[0]["function"]["description"].get<std::string>();
    BOOST_CHECK( description.find( "Echo a value." ) != std::string::npos );
    BOOST_CHECK( description.find( "Effect class" ) != std::string::npos );
    BOOST_CHECK( description.find( "live_mutation" ) != std::string::npos );
    BOOST_CHECK( description.find( "Result schema" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"status\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "Use constraints" ) != std::string::npos );
    BOOST_CHECK( description.find( "do not publish previews" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "Capability flags" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "raw_board_access" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "direct_publish" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "Target requirements" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "current_board" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "Policy requirements" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "requires_undo_boundary" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "Observability metadata" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "records_execution_id" ),
                       std::string::npos );
    BOOST_CHECK( catalog[0]["function"]["parameters"].contains( "properties" ) );
    BOOST_CHECK( !catalog[0]["function"].contains( "runtime_handler" ) );
    BOOST_CHECK( !catalog[0]["function"].contains( "permission_implementation" ) );
}


BOOST_AUTO_TEST_CASE( ToolResultEnvelopeSerializesModelVisibleFacts )
{
    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = wxS( "pcb.create_via" );
    envelope.m_Ok = true;
    envelope.m_Status = wxS( "success" );
    envelope.m_EffectClass = AI_TOOL_EFFECT_CLASS::LiveMutation;
    envelope.m_ExecutionId = 99;
    envelope.m_Message = wxS( "created via" );
    envelope.m_StateChanged = true;
    envelope.m_BoardChanged = true;
    envelope.m_PayloadJson = wxS( "{\"created_items\":[\"via-1\"]}" );

    nlohmann::json payload = envelope.ToJson();

    BOOST_CHECK_EQUAL( payload["tool"].get<std::string>(), "pcb.create_via" );
    BOOST_CHECK( payload["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( payload["effect"].get<std::string>(), "live_mutation" );
    BOOST_CHECK_EQUAL( payload["execution_id"].get<uint64_t>(), 99 );
    BOOST_CHECK( payload["attempt_id"].is_null() );
    BOOST_CHECK_EQUAL( payload["blocking_state"].get<std::string>(), "none" );
    BOOST_CHECK( payload["state_changed"].get<bool>() );
    BOOST_CHECK( payload["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["payload"]["created_items"][0].get<std::string>(),
                       "via-1" );
    BOOST_CHECK( !envelope.ToJsonString().IsEmpty() );
}


BOOST_AUTO_TEST_CASE( ToolResultEnvelopeKeepsHiddenAndLiveBoardChangesExplicit )
{
    AI_TOOL_RESULT_ENVELOPE hidden;
    hidden.m_ToolName = wxS( "shadow_apply_candidate" );
    hidden.m_Ok = true;
    hidden.m_Status = wxS( "success" );
    hidden.m_EffectClass = AI_TOOL_EFFECT_CLASS::HiddenMutation;
    hidden.m_ExecutionId = 100;
    hidden.m_StateChanged = true;

    const nlohmann::json hiddenJson = hidden.ToJson();
    BOOST_CHECK( hiddenJson["state_changed"].get<bool>() );
    BOOST_CHECK( !hiddenJson["board_changed"].get<bool>() );

    AI_TOOL_RESULT_ENVELOPE live;
    live.m_ToolName = wxS( "pcb.create_via" );
    live.m_Ok = true;
    live.m_Status = wxS( "success" );
    live.m_EffectClass = AI_TOOL_EFFECT_CLASS::LiveMutation;
    live.m_ExecutionId = 101;
    live.m_StateChanged = true;
    live.m_BoardChanged = true;

    const nlohmann::json liveJson = live.ToJson();
    BOOST_CHECK( liveJson["state_changed"].get<bool>() );
    BOOST_CHECK( liveJson["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorReturnsModelVisibleEnvelope )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"echoed\":\"yes\"}" ) );
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 42;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_echo" );
    call.m_ToolName = wxS( "test.echo" );
    call.m_ArgumentsJson = wxS( "{\"value\":\"hello\"}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK( tool->m_Executed );
    BOOST_CHECK_EQUAL( tool->m_LastArguments["value"].get<std::string>(), "hello" );
    BOOST_CHECK_EQUAL( tool->m_LastExecutionId, 1 );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ErrorCode.IsEmpty() );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "test.echo" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["echoed"].get<std::string>(), "yes" );

    std::vector<AI_ACTIVITY_RECORD> records = log.Records();
    BOOST_REQUIRE_EQUAL( records.size(), 2 );
    BOOST_CHECK( records.at( 0 ).m_Kind == AI_ACTIVITY_KIND::ModelToolRequest );
    BOOST_CHECK( records.at( 1 ).m_Kind == AI_ACTIVITY_KIND::ToolResult );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorUsesStructuredToolPayloadOnly )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "test.structured_payload" ), wxS( "Return a structured payload." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"ignored_payload\":\"yes\"}" ) );
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4241;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_structured_payload" );
    call.m_ToolName = wxS( "test.structured_payload" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "test.structured_payload" );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["ignored_payload"].get<std::string>(),
                       "yes" );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorContinuesExecutionIdsAfterReconfigure )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"echoed\":\"yes\"}" ) ) );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 42411;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD firstCall;
    firstCall.m_RequestId = request.m_RequestId;
    firstCall.m_ToolCallId = wxS( "call_echo_first" );
    firstCall.m_ToolName = wxS( "test.echo" );
    firstCall.m_ArgumentsJson = wxS( "{\"value\":\"first\"}" );

    {
        AI_TOOL_EXECUTOR firstExecutor( registry, AI_AGENT_PROFILE_KIND::Chat,
                                        log );
        AI_TOOL_INVOCATION_RESULT firstResult =
                firstExecutor.HandleToolCall( request, firstCall );
        nlohmann::json firstEnvelope = nlohmann::json::parse(
                firstResult.m_ResultJson.ToStdString() );
        BOOST_REQUIRE_EQUAL( firstEnvelope["execution_id"].get<uint64_t>(),
                             1 );
    }

    AI_TOOL_CALL_RECORD secondCall;
    secondCall.m_RequestId = request.m_RequestId;
    secondCall.m_ToolCallId = wxS( "call_echo_second" );
    secondCall.m_ToolName = wxS( "test.echo" );
    secondCall.m_ArgumentsJson = wxS( "{\"value\":\"second\"}" );

    AI_TOOL_EXECUTOR secondExecutor( registry, AI_AGENT_PROFILE_KIND::Chat,
                                     log );
    AI_TOOL_INVOCATION_RESULT secondResult =
            secondExecutor.HandleToolCall( request, secondCall );
    nlohmann::json secondEnvelope = nlohmann::json::parse(
            secondResult.m_ResultJson.ToStdString() );

    BOOST_CHECK_EQUAL( secondEnvelope["execution_id"].get<uint64_t>(), 2 );
}


BOOST_AUTO_TEST_CASE( ExecutionInspectToolReturnsRecordedExecutionFacts )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"echoed\":\"yes\"}" ) ) );
    registry.Register( std::make_unique<AI_EXECUTION_INSPECT_TOOL>( log ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4242;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD echoCall;
    echoCall.m_RequestId = request.m_RequestId;
    echoCall.m_ToolCallId = wxS( "call_echo" );
    echoCall.m_ToolName = wxS( "test.echo" );
    echoCall.m_ArgumentsJson = wxS( "{\"value\":\"hello\"}" );
    AI_TOOL_INVOCATION_RESULT echoResult =
            executor.HandleToolCall( request, echoCall );
    nlohmann::json echoEnvelope =
            nlohmann::json::parse( echoResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( echoEnvelope["execution_id"].get<uint64_t>(), 1 );

    AI_TOOL_CALL_RECORD inspectCall;
    inspectCall.m_RequestId = request.m_RequestId;
    inspectCall.m_ToolCallId = wxS( "call_inspect" );
    inspectCall.m_ToolName = wxS( "kisurf_inspect_execution" );
    inspectCall.m_ArgumentsJson = wxS( "{\"execution_id\":1}" );

    AI_TOOL_INVOCATION_RESULT inspectResult =
            executor.HandleToolCall( request, inspectCall );
    nlohmann::json envelope =
            nlohmann::json::parse( inspectResult.m_ResultJson.ToStdString() );

    BOOST_CHECK( inspectResult.m_Allowed );
    BOOST_CHECK( inspectResult.m_Executed );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_inspect_execution" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 2 );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_REQUIRE( envelope["payload"].contains( "inspected_execution" ) );

    const nlohmann::json& inspected =
            envelope["payload"]["inspected_execution"];
    BOOST_CHECK_EQUAL( inspected["execution_id"].get<uint64_t>(), 1 );
    BOOST_CHECK_EQUAL( inspected["tool"].get<std::string>(), "test.echo" );
    BOOST_CHECK_EQUAL( inspected["tool_call_id"].get<std::string>(), "call_echo" );
    BOOST_CHECK_EQUAL( inspected["request_id"].get<uint64_t>(), 4242 );
    BOOST_CHECK_EQUAL( inspected["arguments"]["value"].get<std::string>(), "hello" );
    BOOST_CHECK( inspected["result"]["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( inspected["result"]["payload"]["echoed"].get<std::string>(),
                       "yes" );
}


BOOST_AUTO_TEST_CASE( ExecutionInspectToolReportsUnknownExecutionWithoutStateChange )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<AI_EXECUTION_INSPECT_TOOL>( log ) );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4243;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_missing_execution" );
    call.m_ToolName = wxS( "kisurf_inspect_execution" );
    call.m_ArgumentsJson = wxS( "{\"execution_id\":99}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "execution_not_found" ) ) );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "execution_not_found" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( ExecutionRevertToolCallsServiceForStateChangingExecution )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    auto mutationTool = std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "pcb.create_via" ), wxS( "Create a via." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"created\":[\"via-1\"]}" ) );
    mutationTool->m_StateChanged = true;
    registry.Register( std::move( mutationTool ) );

    FAKE_EXECUTION_REVERT_SERVICE revertService;
    registry.Register( std::make_unique<AI_EXECUTION_REVERT_TOOL>(
            log, revertService ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4244;

    AI_TOOL_CALL_RECORD createCall;
    createCall.m_RequestId = request.m_RequestId;
    createCall.m_ToolCallId = wxS( "call_create" );
    createCall.m_ToolName = wxS( "pcb.create_via" );
    createCall.m_ArgumentsJson = wxS( "{}" );
    AI_TOOL_INVOCATION_RESULT createResult =
            executor.HandleToolCall( request, createCall );
    nlohmann::json createEnvelope =
            nlohmann::json::parse( createResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( createEnvelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_REQUIRE( createEnvelope["state_changed"].get<bool>() );

    AI_TOOL_CALL_RECORD revertCall;
    revertCall.m_RequestId = request.m_RequestId;
    revertCall.m_ToolCallId = wxS( "call_revert" );
    revertCall.m_ToolName = wxS( "kisurf_revert_execution" );
    revertCall.m_ArgumentsJson = wxS( "{\"execution_id\":1}" );

    AI_TOOL_INVOCATION_RESULT revertResult =
            executor.HandleToolCall( request, revertCall );
    nlohmann::json envelope =
            nlohmann::json::parse( revertResult.m_ResultJson.ToStdString() );

    BOOST_CHECK( revertResult.m_Allowed );
    BOOST_CHECK( revertResult.m_Executed );
    BOOST_CHECK_EQUAL( revertService.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( revertService.m_LastExecutionId, 1 );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_revert_execution" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "runtime_only_promotion" );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["reverted_execution_id"].get<uint64_t>(),
                       1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["service_result"]
                               ["service_execution_id"].get<uint64_t>(),
                       1 );
}


BOOST_AUTO_TEST_CASE( ExecutionRevertToolDoesNotCallServiceForReadOnlyExecution )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.echo" ), wxS( "Echo a value." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"echoed\":\"yes\"}" ) ) );

    FAKE_EXECUTION_REVERT_SERVICE revertService;
    registry.Register( std::make_unique<AI_EXECUTION_REVERT_TOOL>(
            log, revertService ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4245;

    AI_TOOL_CALL_RECORD echoCall;
    echoCall.m_RequestId = request.m_RequestId;
    echoCall.m_ToolCallId = wxS( "call_echo" );
    echoCall.m_ToolName = wxS( "test.echo" );
    echoCall.m_ArgumentsJson = wxS( "{\"value\":\"hello\"}" );
    AI_TOOL_INVOCATION_RESULT echoResult =
            executor.HandleToolCall( request, echoCall );
    nlohmann::json echoEnvelope =
            nlohmann::json::parse( echoResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( echoEnvelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_REQUIRE( !echoEnvelope["state_changed"].get<bool>() );

    AI_TOOL_CALL_RECORD revertCall;
    revertCall.m_RequestId = request.m_RequestId;
    revertCall.m_ToolCallId = wxS( "call_revert_readonly" );
    revertCall.m_ToolName = wxS( "kisurf_revert_execution" );
    revertCall.m_ArgumentsJson = wxS( "{\"execution_id\":1}" );

    AI_TOOL_INVOCATION_RESULT revertResult =
            executor.HandleToolCall( request, revertCall );
    nlohmann::json envelope =
            nlohmann::json::parse( revertResult.m_ResultJson.ToStdString() );

    BOOST_CHECK( !revertResult.m_Allowed );
    BOOST_CHECK( !revertResult.m_Executed );
    BOOST_CHECK_EQUAL( revertService.m_CallCount, 0 );
    BOOST_CHECK_EQUAL( revertResult.m_ErrorCode,
                       wxString( wxS( "execution_not_revertible" ) ) );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorPassesProfileContextToRegisteredTool )
{
    AI_TOOL_REGISTRY registry;
    auto tool = std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "next_action_tool" ), wxS( "Next Action tool." ),
            AI_TOOL_EFFECT_CLASS::HiddenMutation, wxS( "{\"handled\":true}" ) );
    FAKE_REGISTERED_TOOL* toolPtr = tool.get();
    BOOST_REQUIRE( registry.Register( std::move( tool ) ) );

    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 994;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_context" );
    call.m_ToolName = wxS( "next_action_tool" );
    call.m_ArgumentsJson = wxS( "{\"value\":\"unit\"}" );

    const int profileContext = 42;
    AI_TOOL_INVOCATION_RESULT result =
            executor.HandleToolCall( request, call, &profileContext );

    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK_EQUAL( toolPtr->m_LastProfileContext,
                       static_cast<const void*>( &profileContext ) );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorRejectsToolOutsideModelProjection )
{
    AI_TOOL_REGISTRY registry;
    auto tool = std::make_unique<HIDDEN_REGISTERED_TOOL>(
            wxS( "internal.hidden_tool" ), wxS( "Internal runtime helper." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly, wxS( "{\"handled\":true}" ) );
    HIDDEN_REGISTERED_TOOL* toolPtr = tool.get();
    BOOST_REQUIRE( registry.Register( std::move( tool ) ) );

    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 996;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_hidden_tool" );
    call.m_ToolName = wxS( "internal.hidden_tool" );
    call.m_ArgumentsJson = wxS( "{\"value\":\"unit\"}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK( !toolPtr->m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "tool_not_projected_for_profile" ) ) );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "no_state_change" );
    BOOST_CHECK( envelope["payload"]["valid_tools"].dump().find(
                         "internal.hidden_tool" ) == std::string::npos );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorWrapsModelVisiblePayloadOverrideInEnvelope )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "test.model_payload" ), wxS( "Return model-visible payload." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly,
            wxS( "{\"internal_payload\":\"not_projected\"}" ) );
    tool->m_ModelVisibleResultJson =
            wxS( "{\"model_visible\":{\"count\":2},\"status\":\"payload_ready\"}" );
    BOOST_REQUIRE( registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 995;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_model_payload" );
    call.m_ToolName = wxS( "test.model_payload" );
    call.m_ArgumentsJson = wxS( "{\"value\":\"unit\"}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( envelope.is_object() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "test.model_payload" );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_CHECK( !envelope.contains( "model_visible" ) );
    BOOST_CHECK( !envelope["payload"].contains( "internal_payload" ) );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "payload_ready" );
    BOOST_CHECK_EQUAL(
            envelope["payload"]["model_visible"]["count"].get<int>(), 2 );
}


BOOST_AUTO_TEST_CASE( ArtifactReadToolReadsScopedUtf8Pages )
{
    const wxString manifestPath = uniqueToolExecutionPath( wxS( "artifact_pages" ) );
    AI_ARTIFACT_STORE store( manifestPath );
    AI_ARTIFACT_RECORD artifact;
    artifact.m_Kind = wxS( "tool_result" );
    artifact.m_ProjectId = wxS( "project-a" );
    artifact.m_DocumentId = wxS( "board-1" );
    artifact.m_AgentKind = wxS( "chat" );
    artifact.m_Source = wxS( "test.large_tool" );
    artifact.m_MimeType = wxS( "application/json" );
    artifact.m_RetentionClass = wxS( "conversation" );
    artifact.m_MetadataJson = wxS( "{\"conversation_id\":77}" );

    wxString fullPayload = wxS( "alpha" );
    fullPayload.Append( wxUniChar( 0x4E2D ) );
    fullPayload << wxS( "omega" );
    wxString error;
    BOOST_REQUIRE( store.StorePayload( artifact, fullPayload, error ) );

    AI_TOOL_REGISTRY registry;
    RegisterArtifactReadTool( registry, [&store]() { return &store; } );
    BOOST_REQUIRE( registry.Find( wxS( "kisurf_read_artifact" ) ) );

    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 1;
    request.m_ConversationId = 77;
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    AI_TOOL_CALL_RECORD firstCall;
    firstCall.m_RequestId = request.m_RequestId;
    firstCall.m_ToolCallId = wxS( "artifact-page-1" );
    firstCall.m_ToolName = wxS( "kisurf_read_artifact" );
    firstCall.m_ArgumentsJson = wxString::FromUTF8(
            nlohmann::json{
                { "uri", toolTestUtf8( artifact.m_Uri ) },
                { "offset_bytes", 0 },
                { "max_bytes", 6 }
            }.dump().c_str() );

    AI_TOOL_INVOCATION_RESULT firstResult =
            executor.HandleToolCall( request, firstCall );
    BOOST_REQUIRE_MESSAGE( firstResult.m_Executed,
                           firstResult.m_ResultJson.ToStdString() );
    nlohmann::json firstEnvelope = nlohmann::json::parse(
            toolTestUtf8( firstResult.m_ResultJson ) );
    BOOST_CHECK_EQUAL(
            firstEnvelope["payload"]["range"]["returned_bytes"].get<size_t>(),
            5 );
    BOOST_CHECK_EQUAL(
            firstEnvelope["payload"]["range"]["next_offset_bytes"].get<size_t>(),
            5 );
    BOOST_CHECK( firstEnvelope["payload"]["range"]["has_more"].get<bool>() );

    AI_TOOL_CALL_RECORD secondCall = firstCall;
    secondCall.m_ToolCallId = wxS( "artifact-page-2" );
    secondCall.m_ArgumentsJson = wxString::FromUTF8(
            nlohmann::json{
                { "uri", toolTestUtf8( artifact.m_Uri ) },
                { "offset_bytes", 5 },
                { "max_bytes", AI_ARTIFACT_READ_MAX_BYTES }
            }.dump().c_str() );
    AI_TOOL_INVOCATION_RESULT secondResult =
            executor.HandleToolCall( request, secondCall );
    BOOST_REQUIRE_MESSAGE( secondResult.m_Executed,
                           secondResult.m_ResultJson.ToStdString() );
    nlohmann::json secondEnvelope = nlohmann::json::parse(
            toolTestUtf8( secondResult.m_ResultJson ) );
    BOOST_CHECK( !secondEnvelope["payload"]["range"]["has_more"].get<bool>() );

    const std::string reconstructed =
            firstEnvelope["payload"]["content"].get<std::string>()
            + secondEnvelope["payload"]["content"].get<std::string>();
    BOOST_CHECK_EQUAL( reconstructed, toolTestUtf8( fullPayload ) );

    AI_PROVIDER_REQUEST wrongConversation = request;
    wrongConversation.m_ConversationId = 78;
    AI_TOOL_INVOCATION_RESULT scopedResult =
            executor.HandleToolCall( wrongConversation, firstCall );
    BOOST_CHECK( !scopedResult.m_Executed );
    BOOST_CHECK_EQUAL( scopedResult.m_ErrorCode,
                       wxString( wxS( "artifact_scope_mismatch" ) ) );

    wxRemoveFile( manifestPath );
    wxRemoveFile( artifact.m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorFailureIsFactualAndDoesNotPrescribeRetry )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "test.available" ), wxS( "Available test tool." ),
            AI_TOOL_EFFECT_CLASS::ReadOnly, wxS( "{\"ok\":true}" ) ) );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 43;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_missing" );
    call.m_ToolName = wxS( "missing.tool" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "unknown_tool" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Lower().Contains( wxS( "retry" ) ) );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "unknown_tool" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( envelope["blocking_state"].get<std::string>(),
                       "unknown_tool" );
    BOOST_CHECK( envelope.contains( "attempt_id" ) );
    BOOST_CHECK( envelope["attempt_id"].is_null() );
    BOOST_REQUIRE( envelope.contains( "diagnostics" ) );
    BOOST_REQUIRE( envelope["diagnostics"].is_array() );
    BOOST_REQUIRE_EQUAL( envelope["diagnostics"].size(), 1 );
    BOOST_CHECK_EQUAL( envelope["diagnostics"][0]["code"].get<std::string>(),
                       "unknown_tool" );
    BOOST_CHECK_EQUAL( envelope["diagnostics"][0]["message"].get<std::string>(),
                       "Tool is not registered." );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_REQUIRE( envelope["payload"]["valid_tools"].is_array() );
    BOOST_CHECK( std::find( envelope["payload"]["valid_tools"].begin(),
                            envelope["payload"]["valid_tools"].end(),
                            "test.available" )
                 != envelope["payload"]["valid_tools"].end() );
    BOOST_CHECK_EQUAL( envelope["payload"]["requested_tool"].get<std::string>(),
                       "missing.tool" );
    BOOST_CHECK( !envelope["payload"].contains( "retryable" ) );
    BOOST_CHECK( !envelope["payload"].contains( "retry_hint" ) );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorFailureReportsNoStateChangeFacts )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "test.fail" ), wxS( "Fail with facts." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"field\":\"value\"}" ) );
    tool->m_ShouldSucceed = false;
    tool->m_StateChanged = false;
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 45;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_fail" );
    call.m_ToolName = wxS( "test.fail" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "invalid_arguments" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorWrapsChatLiveMutationInExecutionBoundary )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "pcb.create_via" ), wxS( "Create a via." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"created\":[\"via-1\"]}" ) );
    tool->m_StateChanged = true;
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 46;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_create" );
    call.m_ToolName = wxS( "pcb.create_via" );
    call.m_ArgumentsJson = wxS( "{}" );

    executor.BeginRequest( request );
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    wxString finishError;
    BOOST_REQUIRE_MESSAGE( executor.FinishRequest( request, finishError ),
                           finishError.ToStdString() );

    BOOST_CHECK( result.m_Executed );
    BOOST_REQUIRE_EQUAL( boundary.m_Events.size(), 3 );
    BOOST_CHECK_EQUAL( boundary.m_Events[0], wxString( wxS( "begin:46" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[1],
                       wxString( wxS( "mutation:pcb.create_via" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[2], wxString( wxS( "commit:46" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_LastBeginRequestId, request.m_RequestId );
    BOOST_CHECK_EQUAL( boundary.m_LastCommitRequestId, request.m_RequestId );
    BOOST_REQUIRE_EQUAL( boundary.m_MutationExecutionIds.size(), 1 );
    BOOST_CHECK_EQUAL( boundary.m_MutationExecutionIds.front(),
                       tool->m_LastExecutionId );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "live_mutation" );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), tool->m_LastExecutionId );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorCommitsMultipleMutationsAsOneUserRequest )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    auto first = std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "pcb.create_via" ), wxS( "Create a via." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"created\":[\"via-1\"]}" ) );
    auto second = std::make_unique<FAKE_REGISTERED_TOOL>(
            wxS( "pcb.move_items" ), wxS( "Move items." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"moved\":[\"via-1\"]}" ) );
    first->m_StateChanged = true;
    second->m_StateChanged = true;
    registry.Register( std::move( first ) );
    registry.Register( std::move( second ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 461;
    executor.BeginRequest( request );

    AI_TOOL_CALL_RECORD create;
    create.m_ToolCallId = wxS( "call_create" );
    create.m_ToolName = wxS( "pcb.create_via" );
    create.m_ArgumentsJson = wxS( "{}" );
    BOOST_CHECK( executor.HandleToolCall( request, create ).m_Executed );

    AI_TOOL_CALL_RECORD move;
    move.m_ToolCallId = wxS( "call_move" );
    move.m_ToolName = wxS( "pcb.move_items" );
    move.m_ArgumentsJson = wxS( "{}" );
    BOOST_CHECK( executor.HandleToolCall( request, move ).m_Executed );

    wxString finishError;
    BOOST_REQUIRE_MESSAGE( executor.FinishRequest( request, finishError ),
                           finishError.ToStdString() );

    BOOST_REQUIRE_EQUAL( boundary.m_Events.size(), 4 );
    BOOST_CHECK_EQUAL( boundary.m_Events[0], wxString( wxS( "begin:461" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[1],
                       wxString( wxS( "mutation:pcb.create_via" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[2],
                       wxString( wxS( "mutation:pcb.move_items" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[3], wxString( wxS( "commit:461" ) ) );
    BOOST_REQUIRE_EQUAL( boundary.m_MutationExecutionIds.size(), 2 );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorBoundaryBlockedReportsStructuredFacts )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "pcb.create_via" ), wxS( "Create a via." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"created\":[\"via-1\"]}" ) );
    tool->m_StateChanged = true;
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    boundary.m_BeginSucceeds = false;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 4601;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_create_blocked" );
    call.m_ToolName = wxS( "pcb.create_via" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );

    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "blocked" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "execution_boundary_blocked" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "execution_boundary_blocked" );
    BOOST_CHECK_EQUAL( envelope["payload"]["requested_tool"].get<std::string>(),
                       "pcb.create_via" );
    BOOST_CHECK_EQUAL( envelope["payload"]["blocked_reason"].get<std::string>(),
                       "editor busy" );
    BOOST_REQUIRE( envelope["payload"]["valid_tools"].is_array() );
    BOOST_CHECK_EQUAL( envelope["payload"]["valid_tools"].at( 0 ).get<std::string>(),
                       "pcb.create_via" );
    BOOST_REQUIRE( envelope["details"].is_object() );
    BOOST_CHECK_EQUAL( envelope["details"]["blocked_reason"].get<std::string>(),
                       "editor busy" );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorReportsSuccessfulLiveMutationNoChangeAsNoStateChange )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "pcb.delete_items" ), wxS( "Delete items." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"removed\":[],\"matched_count\":0}" ) );
    tool->m_StateChanged = false;
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 481;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_delete_empty" );
    call.m_ToolName = wxS( "pcb.delete_items" );
    call.m_ArgumentsJson = wxS( "{}" );

    executor.BeginRequest( request );
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    wxString finishError;
    BOOST_REQUIRE_MESSAGE( executor.FinishRequest( request, finishError ),
                           finishError.ToStdString() );

    BOOST_CHECK( result.m_Executed );
    BOOST_REQUIRE_EQUAL( boundary.m_Events.size(), 2 );
    BOOST_CHECK_EQUAL( boundary.m_Events[0],
                       wxString( wxS( "begin:481" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[1],
                       wxString( wxS( "rollback:481" ) ) );
    BOOST_CHECK( boundary.m_MutationExecutionIds.empty() );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "no_change" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["matched_count"].get<int>(), 0 );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorWrapsChatRunScriptInSingleExecutionBoundary )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET sessionTarget;
    sessionTarget.m_ResultJson =
            delegatedEnvelopeJson(
                    wxS( "kisurf_run_script" ),
                    wxS( "{\"status\":\"script_executed\","
                         "\"applied_operation_count\":3,"
                         "\"current_board_apply\":{\"status\":\"applied\","
                         "\"applied_operation_count\":3}}" ),
                    AI_TOOL_EFFECT_CLASS::LiveMutation, true );
    RegisterChatSessionRuntimeTools( registry, sessionTarget );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 48;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_script" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson =
            wxS( "{\"script\":\"session.create_via(...);"
                 " session.create_via(...); session.create_via(...)\"}" );

    executor.BeginRequest( request );
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    wxString finishError;
    BOOST_REQUIRE_MESSAGE( executor.FinishRequest( request, finishError ),
                           finishError.ToStdString() );

    BOOST_CHECK( result.m_Executed );
    BOOST_REQUIRE_EQUAL( sessionTarget.m_CallCount, 1 );
    BOOST_REQUIRE_EQUAL( boundary.m_Events.size(), 3 );
    BOOST_CHECK_EQUAL( boundary.m_Events[0],
                       wxString( wxS( "begin:48" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[1],
                       wxString( wxS( "mutation:kisurf_run_script" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[2],
                       wxString( wxS( "commit:48" ) ) );
    BOOST_REQUIRE_EQUAL( boundary.m_MutationExecutionIds.size(), 1 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "live_mutation" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(),
                       boundary.m_MutationExecutionIds.front() );
    BOOST_CHECK_EQUAL( envelope["payload"]["applied_operation_count"].get<int>(),
                       3 );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorRollsBackChatLiveMutationBoundaryOnFailure )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_REGISTERED_TOOL* tool = new FAKE_REGISTERED_TOOL(
            wxS( "pcb.move_items" ), wxS( "Move items." ),
            AI_TOOL_EFFECT_CLASS::LiveMutation,
            wxS( "{\"invalid_field\":\"handles\"}" ) );
    tool->m_ShouldSucceed = false;
    tool->m_StateChanged = false;
    registry.Register( std::unique_ptr<AI_TOOL_BASE>( tool ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    FAKE_EXECUTION_BOUNDARY boundary;
    executor.SetExecutionBoundary( &boundary );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 47;

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_move" );
    call.m_ToolName = wxS( "pcb.move_items" );
    call.m_ArgumentsJson = wxS( "{}" );

    executor.BeginRequest( request );
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );
    wxString finishError;
    BOOST_REQUIRE_MESSAGE( executor.FinishRequest( request, finishError ),
                           finishError.ToStdString() );

    BOOST_CHECK( !result.m_Executed );
    BOOST_REQUIRE_EQUAL( boundary.m_Events.size(), 2 );
    BOOST_CHECK_EQUAL( boundary.m_Events[0], wxString( wxS( "begin:47" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_Events[1], wxString( wxS( "rollback:47" ) ) );
    BOOST_CHECK_EQUAL( boundary.m_LastRollbackRequestId, request.m_RequestId );
    BOOST_CHECK( boundary.m_MutationExecutionIds.empty() );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "invalid_arguments" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_REQUIRE( envelope.contains( "details" ) );
    BOOST_REQUIRE( envelope["details"].is_object() );
    BOOST_CHECK_EQUAL( envelope["details"]["invalid_field"].get<std::string>(),
                       "handles" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( SessionRuntimeToolsProjectAndDispatchThroughRegistryExecutor )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    handler.m_Message = wxS( "session tool completed" );
    handler.m_ResultJson =
            delegatedEnvelopeJson(
                    wxS( "kisurf_query_board_summary" ),
                    wxS( "{\"status\":\"board_summary_ready\",\"item_count\":3}" ) );

    RegisterChatSessionRuntimeTools( registry, handler );

    auto hasProjectedTool =
            []( const std::vector<AI_MODEL_TOOL_PROJECTION>& aTools,
                const wxString& aName )
            {
                return std::any_of(
                        aTools.begin(), aTools.end(),
                        [&]( const AI_MODEL_TOOL_PROJECTION& aTool )
                        {
                            return aTool.m_Name == aName
                                   && aTool.m_RuntimeHandlerOpaqueId.IsEmpty();
                        } );
            };

    std::vector<AI_MODEL_TOOL_PROJECTION> chatTools =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::Chat );
    BOOST_CHECK( hasProjectedTool( chatTools, wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( !hasProjectedTool( chatTools, wxS( "kisurf_run_cell" ) ) );
    BOOST_CHECK( hasProjectedTool( chatTools,
                                   wxS( "kisurf_query_board_summary" ) ) );
    BOOST_CHECK( registry.ProjectTools( AI_AGENT_PROFILE_KIND::NextAction )
                         .empty() );

    const AI_TOOL_BASE* scriptTool = registry.Find( wxS( "kisurf_run_script" ) );
    BOOST_REQUIRE( scriptTool );
    BOOST_CHECK( !registry.Find( wxS( "kisurf_run_cell" ) ) );
    nlohmann::json scriptSchema =
            nlohmann::json::parse( scriptTool->ParametersSchemaJson().ToStdString() );
    BOOST_CHECK( std::find( scriptSchema["required"].begin(),
                            scriptSchema["required"].end(), "script" )
                 != scriptSchema["required"].end() );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 48;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_session_summary" );
    call.m_ToolName = wxS( "kisurf_query_board_summary" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( handler.m_LastToolCall.m_ToolName,
                       wxString( wxS( "kisurf_query_board_summary" ) ) );
    BOOST_CHECK_EQUAL( handler.m_LastToolCall.m_ArgumentsJson,
                       wxString( wxS( "{}" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ErrorCode.IsEmpty() );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_query_board_summary" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "board_summary_ready" );
    BOOST_CHECK_EQUAL( envelope["payload"]["item_count"].get<int>(), 3 );
}


BOOST_AUTO_TEST_CASE( SessionRuntimeToolUnwrapsDelegatedEnvelopePayload )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;

    AI_TOOL_RESULT_ENVELOPE delegatedEnvelope;
    delegatedEnvelope.m_ToolName = wxS( "kisurf_query_board_summary" );
    delegatedEnvelope.m_Ok = true;
    delegatedEnvelope.m_Status = wxS( "success" );
    delegatedEnvelope.m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    delegatedEnvelope.m_ExecutionId = 77;
    delegatedEnvelope.m_Message = wxS( "delegated session tool completed" );
    delegatedEnvelope.m_PayloadJson =
            wxS( "{\"status\":\"board_summary_ready\",\"item_count\":4}" );
    handler.m_ResultJson = delegatedEnvelope.ToJsonString();
    handler.m_Message = wxS( "delegated session tool completed" );

    RegisterChatSessionRuntimeTools( registry, handler );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 481;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_session_summary_envelope" );
    call.m_ToolName = wxS( "kisurf_query_board_summary" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_REQUIRE( result.m_Allowed );
    BOOST_REQUIRE( result.m_Executed );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_query_board_summary" );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "board_summary_ready" );
    BOOST_CHECK_EQUAL( envelope["payload"]["item_count"].get<int>(), 4 );
    BOOST_CHECK( !envelope["payload"].contains( "payload" ) );
    BOOST_CHECK( !envelope["payload"].contains( "effect" ) );
    BOOST_CHECK( !envelope["payload"].contains( "diagnostics" ) );
}


BOOST_AUTO_TEST_CASE( SessionRuntimeToolRejectsNonEnvelopeDelegatedResult )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    handler.m_ResultJson = wxS( "{\"status\":\"legacy_payload\"}" );

    RegisterChatSessionRuntimeTools( registry, handler );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 482;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_session_summary_legacy_payload" );
    call.m_ToolName = wxS( "kisurf_query_board_summary" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_REQUIRE_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_delegated_tool_result" ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "invalid_delegated_tool_result" );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_CHECK_EQUAL( envelope["payload"]["expected_contract"].get<std::string>(),
                       "AI_TOOL_RESULT_ENVELOPE" );
    BOOST_CHECK_EQUAL( envelope["payload"]["received_contract"].get<std::string>(),
                       "non_envelope" );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolProjectionIncludesEnvelopeDetailsContract )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    const nlohmann::json* queryTool = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() )
            == "kisurf_query_board_summary" )
        {
            queryTool = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( queryTool );

    const std::string description =
            queryTool->value( "description", std::string() );
    BOOST_CHECK( description.find( "Result schema:" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"details\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"diagnostics\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"execution_id\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"enum\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"success\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"blocked\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"invalid\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"conflict\"" ) != std::string::npos );
    BOOST_CHECK( description.find( "\"no_state_change\"" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( BuiltInToolProjectionUsesEnvelopeResultSchema )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_EXECUTION_REVERT_SERVICE revertService;

    registry.Register( std::make_unique<AI_EXECUTION_INSPECT_TOOL>( log ) );
    registry.Register( std::make_unique<AI_EXECUTION_REVERT_TOOL>( log, revertService ) );
    RegisterMemorySearchTool( registry, nullptr, nullptr );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    auto descriptionFor =
            [&]( const std::string& aName ) -> std::string
            {
                for( const nlohmann::json& tool : catalog )
                {
                    if( tool["function"].value( "name", std::string() ) == aName )
                        return tool["function"].value( "description", std::string() );
                }

                return std::string();
            };

    for( const std::string& toolName : { "kisurf_inspect_execution",
                                         "kisurf_revert_execution",
                                         "kisurf_search_memory" } )
    {
        const std::string description = descriptionFor( toolName );
        BOOST_TEST_CONTEXT( toolName )
        {
            BOOST_CHECK( description.find( "Result schema:" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"details\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"diagnostics\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"execution_id\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"enum\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"success\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"blocked\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"invalid\"" ) != std::string::npos );
            BOOST_CHECK( description.find( "\"conflict\"" ) != std::string::npos );
        }
    }
}


BOOST_AUTO_TEST_CASE( RegistryExecutorValidatesRequiredArgumentsBeforeDispatch )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 49;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_missing_script" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 0 );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "script" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Lower().Contains( wxS( "retry" ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "kisurf_run_script" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "invalid_arguments" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( envelope["execution_id"].get<uint64_t>(), 1 );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK( !envelope["board_changed"].get<bool>() );
    BOOST_REQUIRE( envelope["details"].is_object() );
    BOOST_CHECK_EQUAL( envelope["details"]["missing_field"].get<std::string>(),
                       "script" );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_CHECK_EQUAL( envelope["payload"]["missing_field"].get<std::string>(),
                       "script" );
    BOOST_REQUIRE( envelope["payload"]["expected_arguments"].is_object() );
    BOOST_CHECK_EQUAL( envelope["payload"]["expected_arguments"]["type"].get<std::string>(),
                       "object" );
    BOOST_CHECK( envelope["payload"]["expected_arguments"]["required"].is_array() );
    BOOST_CHECK( std::find( envelope["payload"]["expected_arguments"]["required"].begin(),
                            envelope["payload"]["expected_arguments"]["required"].end(),
                            "script" )
                 != envelope["payload"]["expected_arguments"]["required"].end() );
    BOOST_CHECK( !envelope["payload"].contains( "retryable" ) );
    BOOST_CHECK( !envelope["payload"].contains( "retry_hint" ) );
    BOOST_REQUIRE( envelope["diagnostics"].is_array() );
    BOOST_REQUIRE_EQUAL( envelope["diagnostics"].size(), 1 );
    BOOST_CHECK_EQUAL( envelope["diagnostics"][0]["code"].get<std::string>(),
                       "invalid_arguments" );
    BOOST_CHECK( envelope["diagnostics"][0]["message"].get<std::string>().find(
                         "script" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( RegistryExecutorQueryItemsInvalidTypeReportsCanonicalEnum )
{
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 50;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_query_tracks" );
    call.m_ToolName = wxS( "kisurf_query_items" );
    call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"tracks\"}}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 0 );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Lower().Contains( wxS( "retry" ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "kisurf_query_items" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "invalid_arguments" );
    BOOST_REQUIRE( envelope["payload"].is_object() );
    BOOST_REQUIRE( envelope["payload"]["expected_arguments"].is_object() );

    const nlohmann::json& typeContract =
            envelope["payload"]["expected_arguments"]["properties"]["filter"]
                    ["properties"]["type"];
    const nlohmann::json& scalarEnum = typeContract["oneOf"][0]["enum"];

    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "routing" )
                 != scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "track_segment" )
                 != scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "tracks" )
                 == scalarEnum.end() );
    BOOST_CHECK( !envelope["payload"].contains( "retryable" ) );
    BOOST_CHECK( !envelope["payload"].contains( "retry_hint" ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolProjectionIncludesPythonSdkContract )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );
    BOOST_CHECK_LT( catalog.dump().size(), 65536 );

    const nlohmann::json* runScript = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() ) == "kisurf_run_script" )
        {
            runScript = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( runScript );

    const std::string description =
            runScript->value( "description", std::string() );
    BOOST_CHECK( description.find( "entry object is session" ) != std::string::npos );
    BOOST_CHECK( description.find( "session.create_via" ) != std::string::npos );
    BOOST_CHECK( description.find( "session.query_board_summary" )
                 != std::string::npos );
    BOOST_CHECK( description.find( "session.query_unplaced_footprints" )
                 != std::string::npos );
    BOOST_CHECK( description.find( "current board" ) != std::string::npos );
    BOOST_CHECK( description.find( "multi-item" ) != std::string::npos );
    BOOST_CHECK( description.find( "via array" ) != std::string::npos );
    BOOST_CHECK( description.find( "sort footprints by size" )
                 != std::string::npos );
    BOOST_CHECK( description.find( "queries[]" ) != std::string::npos );
    BOOST_CHECK( description.find( "query.items" ) != std::string::npos );
    BOOST_CHECK( description.find( "prefetch current-board facts" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "manual KiCad" ), std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "shadow board" ), std::string::npos );

    const nlohmann::json& scriptText =
            ( *runScript )["parameters"]["properties"]["script"];
    const std::string scriptTextDescription =
            scriptText.value( "description", std::string() );
    BOOST_CHECK( scriptTextDescription.find( "Python code" ) != std::string::npos );
    BOOST_CHECK( scriptTextDescription.find( "session" ) != std::string::npos );
    BOOST_CHECK( scriptTextDescription.find( "payload['items']" )
                 != std::string::npos );
    BOOST_CHECK( scriptTextDescription.find( "exactly match" )
                 != std::string::npos );
    BOOST_CHECK( scriptTextDescription.find( "after Python finishes" )
                 != std::string::npos );
    BOOST_CHECK( !( *runScript )["parameters"]["properties"].contains(
            "prefetched_facts" ) );
    BOOST_REQUIRE( ( *runScript )["parameters"]["properties"].contains(
            "metadata" ) );
    const nlohmann::json& metadataSchema =
            ( *runScript )["parameters"]["properties"]["metadata"];
    BOOST_CHECK_EQUAL( metadataSchema.value( "additionalProperties", true ),
                       false );
    BOOST_REQUIRE( metadataSchema.contains( "properties" ) );
    BOOST_CHECK( metadataSchema["properties"].contains( "script_id" ) );
    BOOST_CHECK( !metadataSchema["properties"].contains( "id" ) );

    BOOST_REQUIRE( ( *runScript )["parameters"].contains( "$defs" ) );
    BOOST_REQUIRE( ( *runScript )["parameters"]["$defs"].contains(
            "script_runtime_contract" ) );
    BOOST_REQUIRE( ( *runScript )["parameters"]["$defs"].contains(
            "python_sdk_contract" ) );

    const nlohmann::json& scriptContract =
            ( *runScript )["parameters"]["$defs"]["script_runtime_contract"];
    BOOST_CHECK_EQUAL( scriptContract.value( "backend", std::string() ),
                       "current_board_operation_loop" );
    BOOST_CHECK_EQUAL( scriptContract.value( "execution_target", std::string() ),
                       "current_board" );
    BOOST_CHECK( !scriptContract.value( "raw_board_access", true ) );
    BOOST_CHECK( scriptContract.value( "script_lowers_to_atomic_ops", false ) );
    BOOST_REQUIRE( scriptContract.contains( "query_result_contract" ) );
    BOOST_CHECK( scriptContract["query_result_contract"].value(
            "synchronous_prefetched_facts", false ) );
    BOOST_CHECK( !scriptContract["query_result_contract"].value(
            "live_cxx_query_rpc", true ) );
    BOOST_CHECK( !scriptContract["query_result_contract"].contains(
            "model_workflow" ) );
    const std::string queryContractText =
            scriptContract["query_result_contract"].dump();
    BOOST_CHECK_EQUAL( queryContractText.find( "prefer" ), std::string::npos );
    BOOST_CHECK_EQUAL( queryContractText.find( "fallback" ), std::string::npos );
    BOOST_CHECK_EQUAL( queryContractText.find( "retry" ), std::string::npos );
    BOOST_REQUIRE( scriptContract["query_result_contract"].contains(
            "accepted_prefetched_fact_shapes" ) );
    BOOST_REQUIRE( scriptContract.contains( "atomic_operation_entries" ) );
    BOOST_CHECK( std::find(
                         scriptContract["atomic_operation_entries"].begin(),
                         scriptContract["atomic_operation_entries"].end(),
                         "pcb.create_via" )
                  != scriptContract["atomic_operation_entries"].end() );
    BOOST_CHECK( std::find(
                          scriptContract["atomic_operation_entries"].begin(),
                          scriptContract["atomic_operation_entries"].end(),
                          "surface.apply_patch" )
                  != scriptContract["atomic_operation_entries"].end() );

    const nlohmann::json& sdkContract =
            ( *runScript )["parameters"]["$defs"]["python_sdk_contract"];
    BOOST_CHECK_EQUAL( sdkContract.value( "entry_object", std::string() ),
                       "session" );
    BOOST_CHECK_EQUAL( sdkContract.value( "execution_target", std::string() ),
                       "current_board" );
    BOOST_REQUIRE( sdkContract.contains( "method_details" ) );
    BOOST_REQUIRE( sdkContract.contains( "atomic_method_contracts" ) );
    BOOST_REQUIRE( sdkContract["atomic_method_contracts"].contains(
            "create_track_segment" ) );
    const nlohmann::json& createTrackContract =
            sdkContract["atomic_method_contracts"]["create_track_segment"];
    BOOST_CHECK_EQUAL( createTrackContract.value( "emits", std::string() ),
                       "pcb.create_track_segment" );
    BOOST_CHECK( createTrackContract.value( "signature", std::string() ).find(
                         "start=None" ) != std::string::npos );
    BOOST_CHECK( createTrackContract.value( "signature", std::string() ).find(
                         "end=None" ) != std::string::npos );
    const nlohmann::json& createViaContract =
            sdkContract["atomic_method_contracts"]["create_via"];
    BOOST_CHECK( createViaContract.value( "signature", std::string() ).find(
                         "diameter=None" ) != std::string::npos );
    BOOST_REQUIRE( sdkContract.contains( "value_conventions" ) );
    BOOST_CHECK( sdkContract["value_conventions"].value(
                         "length", std::string() ).find( "millimeters" )
                 != std::string::npos );
    BOOST_REQUIRE( sdkContract.contains( "query_result_shapes" ) );
    BOOST_CHECK_EQUAL(
            sdkContract["query_result_shapes"]["query_items"].value(
                    "items_path", std::string() ),
            "payload['items']" );
    const nlohmann::json& trackGeometry =
            sdkContract["query_result_shapes"]["item_geometry_by_type"]
                       ["track_segment"];
    BOOST_CHECK( trackGeometry.contains( "start" ) );
    BOOST_CHECK( trackGeometry.contains( "end" ) );
    BOOST_CHECK( trackGeometry.contains( "width" ) );
    BOOST_REQUIRE( sdkContract["method_details"].contains( "delete_items" ) );
    BOOST_CHECK( sdkContract["method_details"]["delete_items"].value(
            "supports_filter", false ) );
    BOOST_CHECK( sdkContract["method_details"]["delete_items"]
                         .value( "example", std::string() )
                         .find( "filter={'type':'routing'}" )
                 != std::string::npos );
    BOOST_REQUIRE( sdkContract["method_details"].contains( "move_items" ) );
    BOOST_CHECK( sdkContract["method_details"]["move_items"].value(
            "supports_target_positions", false ) );
    BOOST_CHECK( !sdkContract["method_details"]["move_items"].contains(
            "legacy_shortcuts_supported" ) );
    BOOST_REQUIRE( sdkContract["method_details"].contains(
            "query_unplaced_footprints" ) );
    BOOST_CHECK_EQUAL(
            sdkContract["method_details"]["query_unplaced_footprints"].value(
                    "prefetch_kind", std::string() ),
            "query.unplaced_footprints" );

    const nlohmann::json& queryKinds =
            ( *runScript )["parameters"]["properties"]["queries"]["items"]
                    ["properties"]["kind"]["enum"];
    BOOST_CHECK( std::find( queryKinds.begin(), queryKinds.end(),
                            "query.unplaced_footprints" )
                 != queryKinds.end() );
    BOOST_REQUIRE( ( *runScript )["parameters"].contains( "examples" ) );
    BOOST_REQUIRE_GE( ( *runScript )["parameters"]["examples"].size(), 3 );

    const std::string examplesText =
            ( *runScript )["parameters"]["examples"].dump();
    BOOST_CHECK( examplesText.find( "query.items" ) != std::string::npos );
    BOOST_CHECK( examplesText.find( "payload['items']" ) != std::string::npos );
    BOOST_CHECK( examplesText.find( "session.delete_items" )
                 != std::string::npos );
    BOOST_CHECK( examplesText.find( "session.create_track_segment" )
                 != std::string::npos );
    BOOST_CHECK_LT( runScript->dump().size(), 45000 );
}


BOOST_AUTO_TEST_CASE( ChatRunScriptProjectionUsesSharedParameterContract )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    const nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    const nlohmann::json* runScript = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() ) == "kisurf_run_script" )
        {
            runScript = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( runScript );
    BOOST_REQUIRE( runScript->contains( "parameters" ) );

    const nlohmann::json& parameters = ( *runScript )["parameters"];
    BOOST_REQUIRE( parameters["properties"].contains( "queries" ) );
    BOOST_REQUIRE( parameters["$defs"].contains( "python_sdk_contract" ) );

    const nlohmann::json& queryContract =
            parameters["$defs"]["python_sdk_contract"]["query_result_contract"];
    BOOST_CHECK( queryContract.value( "same_tool_query_prefetch", false ) );
    BOOST_CHECK( queryContract.contains( "run_script_queries_argument" ) );
    BOOST_CHECK( queryContract.value( "synchronous_prefetched_facts", false ) );

    const nlohmann::json expected =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::RunScriptParametersJson(
                    "current_board", true, 256 );

    BOOST_CHECK_EQUAL( parameters.dump(), expected.dump() );
}


BOOST_AUTO_TEST_CASE( ChatQueryItemsProjectionIncludesTypeFilterContract )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    const nlohmann::json* queryItems = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() ) == "kisurf_query_items" )
        {
            queryItems = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( queryItems );

    const std::string description =
            ( *queryItems ).value( "description", std::string() );
    BOOST_CHECK( description.find( "canonical filter" ) != std::string::npos );
    BOOST_CHECK( description.find( "{\"filter\":{\"type\":\"routing\"}}" )
                 != std::string::npos );
    BOOST_CHECK( description.find( "{\"filter\":{\"type\":\"track_segment\"}}" )
                 != std::string::npos );
    BOOST_CHECK( description.find( "{\"filter\":{\"type\":\"footprint\"}}" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "tracks" ), std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "footprints" ), std::string::npos );
    BOOST_CHECK_EQUAL( description.find( "retry" ), std::string::npos );

    const nlohmann::json& parameters = ( *queryItems )["parameters"];
    BOOST_CHECK_EQUAL( parameters.value( "type", std::string() ), "object" );
    BOOST_REQUIRE( parameters["properties"].contains( "filter" ) );
    BOOST_CHECK( !parameters["properties"].contains( "type" ) );
    BOOST_CHECK( !parameters["properties"].contains( "net" ) );
    BOOST_CHECK( !parameters["properties"].contains( "layer" ) );
    BOOST_CHECK( !parameters["properties"].contains( "max_items" ) );

    const nlohmann::json& filter =
            parameters["properties"]["filter"];
    BOOST_CHECK_EQUAL(
            filter.dump(),
            KISURF_AI_SCRIPT_TOOL_CONTRACT::CurrentBoardQueryFilterSchemaJson().dump() );
    BOOST_REQUIRE( filter["properties"].contains( "type" ) );
    BOOST_CHECK_EQUAL(
            filter["properties"]["max_items"].value( "maximum", 0 ),
            1000 );

    const nlohmann::json& itemType =
            filter["properties"]["type"];
    BOOST_REQUIRE( itemType.contains( "oneOf" ) );

    const nlohmann::json& scalarEnum = itemType["oneOf"][0]["enum"];
    const nlohmann::json canonicalTypes = nlohmann::json::array(
            { "routing", "track_segment", "via", "zone", "footprint",
              "pad", "shape", "drawing", "item" } );
    BOOST_CHECK_EQUAL( scalarEnum.dump(), canonicalTypes.dump() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "tracks" )
                 == scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "routes" )
                 == scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "vias" )
                 == scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "footprints" )
                 == scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "components" )
                 == scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "布线" )
                 == scalarEnum.end() );

    const nlohmann::json& arrayEnum =
            itemType["oneOf"][1]["items"]["enum"];
    BOOST_CHECK_EQUAL( arrayEnum.dump(), canonicalTypes.dump() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRegistryProjectionUsesCapabilityKindMetadata )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    std::vector<AI_MODEL_TOOL_PROJECTION> projections =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::Chat );

    auto projectionFor =
            [&]( const wxString& aName ) -> const AI_MODEL_TOOL_PROJECTION*
            {
                for( const AI_MODEL_TOOL_PROJECTION& projection : projections )
                {
                    if( projection.m_Name == aName )
                        return &projection;
                }

                return nullptr;
            };

    auto capabilityFlagsFor =
            [&]( const wxString& aName )
            {
                const AI_MODEL_TOOL_PROJECTION* projection =
                        projectionFor( aName );
                BOOST_REQUIRE( projection );
                BOOST_REQUIRE( !projection->m_CapabilityFlagsJson.IsEmpty() );

                nlohmann::json flags = nlohmann::json::parse(
                        projection->m_CapabilityFlagsJson.ToStdString(),
                        nullptr, false );
                BOOST_REQUIRE( flags.is_object() );
                BOOST_CHECK( !flags.contains( "kind" ) );
                BOOST_CHECK( !flags.contains( "subtype" ) );
                return flags;
            };

    nlohmann::json scriptFlags =
            capabilityFlagsFor( wxS( "kisurf_run_script" ) );
    BOOST_CHECK_EQUAL( scriptFlags.value( "capability_kind",
                                          std::string() ),
                       "wrapper" );
    BOOST_CHECK_EQUAL( scriptFlags.value( "wrapper_subtype",
                                          std::string() ),
                       "script" );

    nlohmann::json queryFlags =
            capabilityFlagsFor( wxS( "kisurf_query_items" ) );
    BOOST_CHECK_EQUAL( queryFlags.value( "capability_kind",
                                         std::string() ),
                       "atomic" );
    BOOST_CHECK_EQUAL( queryFlags.value( "role", std::string() ),
                       "observation" );
}


BOOST_AUTO_TEST_CASE( AtomicOperationContractsDoNotExposeMoveDeleteLegacyAliases )
{
    nlohmann::json contracts =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::OperationContractsJson();

    const nlohmann::json& move =
            contracts["pcb.move_items"]["properties"];
    BOOST_CHECK( move.contains( "handles" ) );
    BOOST_CHECK( move.contains( "delta" ) );
    BOOST_CHECK( move.contains( "target_positions" ) );
    BOOST_CHECK( !move.contains( "handle" ) );
    BOOST_CHECK( !move.contains( "items" ) );
    BOOST_CHECK( !move.contains( "item" ) );
    BOOST_CHECK( !move.contains( "alias" ) );
    BOOST_CHECK( !move.contains( "position" ) );
    BOOST_CHECK( !move.contains( "target" ) );
    BOOST_CHECK( !move.contains( "target_position" ) );
    BOOST_CHECK( !move.contains( "destination" ) );
    BOOST_CHECK( !move.contains( "to" ) );
    BOOST_CHECK( !move.contains( "move_to" ) );

    const nlohmann::json& remove =
            contracts["pcb.delete_items"]["properties"];
    BOOST_CHECK( remove.contains( "handles" ) );
    BOOST_CHECK( remove.contains( "filter" ) );
    BOOST_CHECK( !remove.contains( "handle" ) );
    BOOST_CHECK( !remove.contains( "items" ) );
    BOOST_CHECK( !remove.contains( "item" ) );
    BOOST_CHECK( !remove.contains( "alias" ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolProjectionHidesJournalInternals )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    for( const nlohmann::json& tool : catalog )
    {
        const std::string name =
                tool["function"].value( "name", std::string() );
        const std::string modelProjection = tool["function"].dump();

        BOOST_TEST_CONTEXT( name )
        {
            BOOST_CHECK_EQUAL( modelProjection.find( "requires_journal" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "session_journal" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "attempt_session_journal" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "journal_policy" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "current-board operation log" ),
                               std::string::npos );
        }
    }
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolProjectionHidesPreviewAcceptAndShadowInternals )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    for( const nlohmann::json& tool : catalog )
    {
        const std::string name =
                tool["function"].value( "name", std::string() );
        const std::string modelProjection = tool["function"].dump();

        BOOST_TEST_CONTEXT( name )
        {
            BOOST_CHECK_EQUAL( modelProjection.find( "shadow" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "kisurf_accept_session" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "kisurf_render_preview" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "preview_policy" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "accept_replay" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "preview approval" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "Accept button" ),
                               std::string::npos );
        }
    }
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolProjectionHidesRuntimeManagedSessionInternals )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    for( const nlohmann::json& tool : catalog )
    {
        const std::string name =
                tool["function"].value( "name", std::string() );
        const std::string modelProjection = tool["function"].dump();

        BOOST_TEST_CONTEXT( name )
        {
            BOOST_CHECK_EQUAL( modelProjection.find( "session_lifecycle" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "runtime_managed" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "Target requirements" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find(
                                       "requires_current_board_apply_adapter" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "Policy requirements" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find(
                                       "one_undo_commit_per_user_request" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "Observability metadata" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( modelProjection.find( "records_execution_id" ),
                               std::string::npos );
        }
    }
}


BOOST_AUTO_TEST_CASE( ChatScriptProjectionIncludesAtomicSdkContract )
{
    AI_TOOL_REGISTRY registry;
    FAKE_HANDLER_TOOL_TARGET handler;
    RegisterChatSessionRuntimeTools( registry, handler );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );

    const nlohmann::json* scriptTool = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() )
            == "kisurf_run_script" )
        {
            scriptTool = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( scriptTool );
    BOOST_REQUIRE( ( *scriptTool )["parameters"].contains( "$defs" ) );
    BOOST_REQUIRE( ( *scriptTool )["parameters"]["$defs"].contains(
            "script_runtime_contract" ) );

    const nlohmann::json& runtimeContract =
            ( *scriptTool )["parameters"]["$defs"]["script_runtime_contract"];
    BOOST_REQUIRE( runtimeContract.contains( "atomic_operation_entries" ) );
    BOOST_CHECK( std::find( runtimeContract["atomic_operation_entries"].begin(),
                            runtimeContract["atomic_operation_entries"].end(),
                            "pcb.create_via" )
                 != runtimeContract["atomic_operation_entries"].end() );
    BOOST_CHECK( std::find( runtimeContract["atomic_operation_entries"].begin(),
                            runtimeContract["atomic_operation_entries"].end(),
                            "surface.apply_patch" )
                 != runtimeContract["atomic_operation_entries"].end() );
}


BOOST_AUTO_TEST_CASE( MemorySearchToolReturnsDurableAndLocalTextResults )
{
    wxString path = uniqueToolExecutionPath( wxS( "memory-search-tool" ) );

    AI_MEMORY_STORE memoryStore( path );
    wxString        error;

    AI_MEMORY_RECORD durable;
    durable.m_Id = wxS( "durable-usb-rule" );
    durable.m_ProjectId = wxS( "project-a" );
    durable.m_DocumentId = wxS( "board-1" );
    durable.m_AgentKind = wxS( "shared" );
    durable.m_Type = wxS( "rule_memory" );
    durable.m_Text = wxS( "USB_ESCAPE_RULE_NEEDLE keep DP and DM parallel near P1" );
    durable.m_Source = wxS( "accepted_chat" );
    durable.m_ProvenanceJson = wxS( "{\"kind\":\"accepted_edit\"}" );
    durable.m_AcceptanceState = wxS( "accepted" );
    durable.m_TrustLevel = 90;
    durable.m_Sequence = 10;
    BOOST_REQUIRE( memoryStore.Append( durable, error ) );

    AI_MEMORY_RECORD wrongDocument = durable;
    wrongDocument.m_Id = wxS( "wrong-document-rule" );
    wrongDocument.m_DocumentId = wxS( "board-2" );
    wrongDocument.m_Text = wxS( "WRONG_DOCUMENT_MEMORY_NEEDLE USB" );
    wrongDocument.m_Sequence = 11;
    BOOST_REQUIRE( memoryStore.Append( wrongDocument, error ) );

    AI_MEMORY_RECORD lowTrust = durable;
    lowTrust.m_Id = wxS( "low-trust-rule" );
    lowTrust.m_Text = wxS( "LOW_TRUST_MEMORY_NEEDLE USB" );
    lowTrust.m_TrustLevel = 20;
    lowTrust.m_Sequence = 12;
    BOOST_REQUIRE( memoryStore.Append( lowTrust, error ) );

    AI_LOCAL_TEXT_MEMORY_INDEX index;
    AI_LOCAL_TEXT_MEMORY_RECORD local;
    local.m_Id = wxS( "local-usb-note" );
    local.m_ProjectId = wxS( "project-a" );
    local.m_DocumentId = wxS( "board-1" );
    local.m_AgentKind = wxS( "shared" );
    local.m_Type = wxS( "project_research" );
    local.m_Text = wxS( "LOCAL_USB_NOTE_NEEDLE route USB with 45 degree escape" );
    local.m_Source = wxS( "local_file" );
    local.m_ProvenanceJson = wxS( "{\"kind\":\"local_text_file\"}" );
    local.m_AcceptanceState = wxS( "accepted" );
    local.m_TrustLevel = 80;
    local.m_Sequence = 20;
    index.AddRecord( local );

    AI_LOCAL_TEXT_MEMORY_RECORD localLowTrust = local;
    localLowTrust.m_Id = wxS( "local-low-trust" );
    localLowTrust.m_Text = wxS( "LOCAL_LOW_TRUST_NEEDLE USB" );
    localLowTrust.m_TrustLevel = 10;
    localLowTrust.m_Sequence = 21;
    index.AddRecord( localLowTrust );

    AI_TOOL_REGISTRY registry;
    RegisterMemorySearchTool( registry, &memoryStore, &index );

    nlohmann::json catalog = nlohmann::json::parse(
            registry.ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND::Chat ).ToStdString() );
    BOOST_REQUIRE_EQUAL( catalog.size(), 1 );
    BOOST_CHECK_EQUAL( catalog.front()["function"].value( "name", std::string() ),
                       "kisurf_search_memory" );

    AI_ACTIVITY_LOG  log( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 77;
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_memory_search" );
    call.m_ToolName = wxS( "kisurf_search_memory" );
    call.m_ArgumentsJson =
            wxS( "{\"query\":\"USB escape\",\"min_trust_level\":70,\"limit\":5}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ErrorCode.IsEmpty() );
    BOOST_CHECK( !result.m_ResultJson.Lower().Contains( wxS( "retry" ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_search_memory" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "read_only" );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "success" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );

    const nlohmann::json& payload = envelope["payload"];
    BOOST_REQUIRE( payload["durable_records"].is_array() );
    BOOST_REQUIRE( payload["local_text_records"].is_array() );
    BOOST_REQUIRE_EQUAL( payload["durable_records"].size(), 1 );
    BOOST_REQUIRE_EQUAL( payload["local_text_records"].size(), 1 );
    BOOST_CHECK_EQUAL( payload["durable_records"][0]["id"].get<std::string>(),
                       "durable-usb-rule" );
    BOOST_CHECK_EQUAL( payload["local_text_records"][0]["id"].get<std::string>(),
                       "local-usb-note" );
    BOOST_CHECK( payload.dump().find( "WRONG_DOCUMENT_MEMORY_NEEDLE" )
                 == std::string::npos );
    BOOST_CHECK( payload.dump().find( "LOW_TRUST_MEMORY_NEEDLE" )
                 == std::string::npos );
    BOOST_CHECK( payload.dump().find( "LOCAL_LOW_TRUST_NEEDLE" )
                 == std::string::npos );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_SUITE_END()
