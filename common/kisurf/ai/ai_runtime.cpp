#include <kisurf/ai/ai_runtime.h>

#include <kisurf/ai/ai_artifact_store.h>
#include <kisurf/ai/ai_provider_input_compiler.h>
#include <kisurf/ai/ai_prompt_trace_store.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf/ai/ai_visual_snapshot.h>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


nlohmann::json modelVisiblePayloadOrSelf( const nlohmann::json& aResult );


size_t providerOutputTokens( const AI_PROVIDER_RESPONSE& aResponse )
{
    if( aResponse.m_OutputTokens > 0 )
        return aResponse.m_OutputTokens;

    size_t tokens = AiEstimateTextTokens( aResponse.m_Body );

    for( const AI_TOOL_CALL_RECORD& toolCall : aResponse.m_ToolCalls )
    {
        tokens += AiEstimateTextTokens( toolCall.m_ToolName );
        tokens += AiEstimateTextTokens( toolCall.m_ArgumentsJson );
    }

    return tokens;
}


wxString fallbackToolResultEnvelopeJson( const AI_TOOL_INVOCATION_RESULT& aResult )
{
    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aResult.m_ActionName;
    envelope.m_Ok = false;
    envelope.m_Status = wxS( "blocked" );
    envelope.m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    envelope.m_ErrorCode = aResult.m_ErrorCode;
    envelope.m_Message = aResult.m_Message;
    envelope.m_StateChanged = false;
    envelope.m_BoardChanged = false;
    return envelope.ToJsonString();
}


void recordModelToolCall( AI_ACTIVITY_LOG& aActivityLog, const AI_PROVIDER_REQUEST& aRequest,
                          const AI_TOOL_CALL_RECORD& aToolCall )
{
    AI_ACTIVITY_RECORD record;
    record.m_RequestId = aRequest.m_RequestId;
    record.m_ToolCallId = aToolCall.m_ToolCallId;
    record.m_Kind = AI_ACTIVITY_KIND::ModelToolRequest;
    record.m_EditorKind = aRequest.m_EditorKind;
    record.m_ActionName = aToolCall.m_ToolName;
    record.m_ArgumentsJson = aToolCall.m_ArgumentsJson;
    record.m_Message = wxS( "Provider tool call requested." );
    aActivityLog.Append( record );
}


void copyToolResult( AI_TOOL_CALL_RECORD& aToolCall,
                     const AI_TOOL_INVOCATION_RESULT& aResult )
{
    aToolCall.m_Allowed = aResult.m_Allowed;
    aToolCall.m_Executed = aResult.m_Executed;
    aToolCall.m_ErrorCode = aResult.m_ErrorCode;
    aToolCall.m_Message = aResult.m_Message;
    aToolCall.m_ResultJson = aResult.m_ResultJson;
    aToolCall.m_Visual = aResult.m_Visual;
}


void recordToolResult( AI_ACTIVITY_LOG& aActivityLog,
                       const AI_TOOL_INVOCATION_RESULT& aResult )
{
    AI_ACTIVITY_RECORD record;
    record.m_RequestId = aResult.m_RequestId;
    record.m_ToolCallId = aResult.m_ToolCallId;
    record.m_Kind = AI_ACTIVITY_KIND::ToolResult;
    record.m_ActionName = aResult.m_ActionName;
    record.m_ResultJson = aResult.m_ResultJson;
    record.m_ErrorCode = aResult.m_ErrorCode;
    record.m_Allowed = aResult.m_Allowed;
    record.m_Executed = aResult.m_Executed;
    record.m_Message = aResult.m_Message;
    aActivityLog.Append( record );
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


std::string jsonStringValue( const nlohmann::json& aJson, const char* aKey )
{
    if( !aJson.is_object() || !aJson.contains( aKey ) || !aJson[aKey].is_string() )
        return {};

    return aJson[aKey].get<std::string>();
}


void recordPythonWorkerEvents( AI_ACTIVITY_LOG& aActivityLog,
                               const AI_TOOL_INVOCATION_RESULT& aResult )
{
    if( aResult.m_ResultJson.IsEmpty() )
        return;

    nlohmann::json payload = nlohmann::json::parse( toUtf8String( aResult.m_ResultJson ),
                                                    nullptr, false );
    payload = modelVisiblePayloadOrSelf( payload );

    if( payload.is_discarded() || !payload.is_object()
        || !payload.contains( "recorded_events" )
        || !payload["recorded_events"].is_array() )
    {
        return;
    }

    for( const nlohmann::json& event : payload["recorded_events"] )
    {
        if( !event.is_object() )
            continue;

        const std::string eventKind = jsonStringValue( event, "kind" );
        const std::string actionSuffix = eventKind.empty() ? "event" : eventKind;

        AI_ACTIVITY_RECORD record;
        record.m_RequestId = aResult.m_RequestId;
        record.m_ToolCallId = aResult.m_ToolCallId;
        record.m_Kind = AI_ACTIVITY_KIND::ToolResult;
        record.m_ActionName = aResult.m_ActionName;

        if( record.m_ActionName.IsEmpty() )
            record.m_ActionName = wxS( "python" );

        record.m_ActionName << wxS( "." ) << fromUtf8String( actionSuffix );
        record.m_ResultJson = fromUtf8String( event.dump() );
        record.m_ErrorCode = aResult.m_ErrorCode;
        record.m_Allowed = aResult.m_Allowed;
        record.m_Executed = aResult.m_Executed;
        record.m_Message = fromUtf8String( jsonStringValue( event, "message" ) );
        aActivityLog.Append( record );
    }
}


AI_PROVIDER_INPUT_BLOCK toolBudgetFinalizationBlock( size_t aToolRounds,
                                                     size_t aToolResultCount )
{
    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = wxS( "runtime.tool_budget.final_answer" );
    block.m_Kind = wxS( "runtime_instruction" );
    block.m_Source = wxS( "ai_runtime" );
    block.m_Text = wxString::Format(
            wxS( "Tool round budget was exhausted after %llu round(s) with %llu "
                 "handled tool result(s). No more tools are available for this "
                 "request. Produce the final user-facing answer now using the "
                 "available tool results. Do not request additional tools." ),
            static_cast<unsigned long long>( aToolRounds ),
            static_cast<unsigned long long>( aToolResultCount ) );
    return block;
}


AI_PROVIDER_INPUT_BLOCK terminalToolFailureFinalizationBlock(
        const AI_TOOL_CALL_RECORD& aFailure )
{
    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = wxS( "runtime.terminal_tool_failure.final_answer" );
    block.m_Kind = wxS( "runtime_instruction" );
    block.m_Source = wxS( "ai_runtime" );
    block.m_Text = wxString::Format(
            wxS( "A terminal tool failure occurred for tool '%s' with error "
                 "'%s'. No more tools are available for this request. Produce "
                 "the final user-facing answer now using the successful prior "
                 "tool results and this failure result. Do not request the "
                 "identical tool call again." ),
            aFailure.m_ToolName, aFailure.m_ErrorCode );
    return block;
}


AI_PROVIDER_REQUEST finalAnswerRequestAfterToolBudget(
        const AI_PROVIDER_REQUEST& aOriginalRequest,
        const std::vector<AI_TOOL_CALL_RECORD>& aHandledToolCalls,
        size_t aToolRounds )
{
    AI_PROVIDER_REQUEST request = aOriginalRequest;
    request.m_ToolResults = aHandledToolCalls;
    request.m_ToolCatalogJson.Clear();
    request.m_DisableDefaultTools = true;
    request.m_ContextCompiled = false;
    request.m_CompiledUserMessageText.Clear();
    request.m_PromptTraceJson.Clear();
    request.m_ProviderInputBlocks.clear();
    request.m_ProviderInputBlocks.push_back(
            toolBudgetFinalizationBlock( aToolRounds, aHandledToolCalls.size() ) );
    return request;
}


AI_PROVIDER_REQUEST finalAnswerRequestAfterTerminalToolFailure(
        const AI_PROVIDER_REQUEST& aOriginalRequest,
        const std::vector<AI_TOOL_CALL_RECORD>& aHandledToolCalls,
        const AI_TOOL_CALL_RECORD& aFailure )
{
    AI_PROVIDER_REQUEST request = aOriginalRequest;
    request.m_ToolResults = aHandledToolCalls;
    request.m_ToolCatalogJson.Clear();
    request.m_DisableDefaultTools = true;
    request.m_ContextCompiled = false;
    request.m_CompiledUserMessageText.Clear();
    request.m_PromptTraceJson.Clear();
    request.m_ProviderInputBlocks.clear();
    request.m_ProviderInputBlocks.push_back(
            terminalToolFailureFinalizationBlock( aFailure ) );
    return request;
}


bool sameToolCallIdentity( const AI_TOOL_CALL_RECORD& aFirst,
                           const AI_TOOL_CALL_RECORD& aSecond )
{
    return !aFirst.m_ToolCallId.IsEmpty()
           && aFirst.m_ToolCallId == aSecond.m_ToolCallId
           && aFirst.m_ToolName == aSecond.m_ToolName
           && aFirst.m_ArgumentsJson == aSecond.m_ArgumentsJson;
}


bool repeatsHandledToolCall( const std::vector<AI_TOOL_CALL_RECORD>& aRoundToolCalls,
                             const std::vector<AI_TOOL_CALL_RECORD>& aHandledToolCalls )
{
    for( const AI_TOOL_CALL_RECORD& roundCall : aRoundToolCalls )
    {
        for( const AI_TOOL_CALL_RECORD& handledCall : aHandledToolCalls )
        {
            if( sameToolCallIdentity( roundCall, handledCall ) )
                return true;
        }
    }

    return false;
}


bool isTerminalRuntimeToolFailure( const AI_TOOL_CALL_RECORD& aToolCall )
{
    return !aToolCall.m_Allowed
           && aToolCall.m_ErrorCode == wxS( "duplicate_mutation_blocked" );
}


const AI_TOOL_CALL_RECORD* firstTerminalRuntimeToolFailure(
        const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        if( isTerminalRuntimeToolFailure( toolCall ) )
            return &toolCall;
    }

    return nullptr;
}


wxString promptTraceStatusForResponse( const AI_PROVIDER_RESPONSE& aResponse )
{
    if( aResponse.m_Title.CmpNoCase( wxS( "AI Provider Error" ) ) == 0 )
        return wxS( "provider_error" );

    return wxS( "provider_response" );
}


bool isScriptOutputTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_run_script" );
}


bool hasExecutedToolCall( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        if( toolCall.m_Executed )
            return true;
    }

    return false;
}


bool toolResultIndicatesStateChange( const AI_TOOL_CALL_RECORD& aToolCall )
{
    if( !aToolCall.m_Executed )
        return false;

    nlohmann::json result = nlohmann::json::parse(
            toUtf8String( aToolCall.m_ResultJson ), nullptr, false );

    if( !result.is_object() )
        return false;

    if( result.contains( "state_changed" ) && result["state_changed"].is_boolean()
        && result["state_changed"].get<bool>() )
    {
        return true;
    }

    if( result.contains( "board_changed" ) && result["board_changed"].is_boolean()
        && result["board_changed"].get<bool>() )
    {
        return true;
    }

    if( result.contains( "effect" ) && result["effect"].is_string()
        && result["effect"].get<std::string>() == "live_mutation" )
    {
        return true;
    }

    nlohmann::json payload = modelVisiblePayloadOrSelf( result );

    if( payload.is_object() && payload.contains( "board_mutated" )
        && payload["board_mutated"].is_boolean()
        && payload["board_mutated"].get<bool>() )
    {
        return true;
    }

    return false;
}


bool hasStateChangingToolCall( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    return std::any_of( aToolCalls.begin(), aToolCalls.end(),
                        toolResultIndicatesStateChange );
}


void emitRuntimeEvent( const AI_RUNTIME_STREAM_EVENT_SINK& aSink,
                       const AI_RUNTIME_STREAM_EVENT& aEvent )
{
    if( aSink )
        aSink( aEvent );
}


void emitProviderResponseEvent( const AI_RUNTIME_STREAM_EVENT_SINK& aSink,
                                uint64_t aRequestId,
                                const AI_PROVIDER_RESPONSE& aResponse )
{
    AI_RUNTIME_STREAM_EVENT event;
    event.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    event.m_RequestId = aRequestId;
    event.m_Message = wxS( "Provider response received." );
    event.m_Response = aResponse;
    emitRuntimeEvent( aSink, event );
}


AI_PROVIDER_STREAM_EVENT_SINK providerStreamSinkForRuntime(
        const AI_RUNTIME_STREAM_EVENT_SINK& aSink, uint64_t aRequestId,
        size_t aProviderRound )
{
    if( !aSink )
        return AI_PROVIDER_STREAM_EVENT_SINK();

    return [aSink, aRequestId, aProviderRound](
                   const AI_PROVIDER_STREAM_EVENT& aEvent )
    {
        AI_RUNTIME_STREAM_EVENT event;
        event.m_Kind = aEvent.m_Kind == AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta
                               ? AI_RUNTIME_STREAM_EVENT_KIND::ReasoningDelta
                               : AI_RUNTIME_STREAM_EVENT_KIND::TextDelta;
        event.m_RequestId = aRequestId;
        event.m_ProviderRound = aProviderRound;
        event.m_Message = aEvent.m_Kind == AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta
                                  ? wxString( wxS( "Provider reasoning delta received." ) )
                                  : wxString( wxS( "Provider text delta received." ) );
        event.m_TextDelta = aEvent.m_TextDelta;
        emitRuntimeEvent( aSink, event );
    };
}


AI_PROVIDER_STREAM_EVENT_SINK providerStreamSinkForRequest(
        const AI_RUNTIME_STREAM_EVENT_SINK& aSink, uint64_t aRequestId,
        const AI_PROVIDER_REQUEST& aProviderRequest,
        size_t aProviderRound )
{
    wxUnusedVar( aProviderRequest );

    const char* streamingEnabled = std::getenv( "KISURF_AI_ENABLE_PROVIDER_STREAMING" );

    if( streamingEnabled && std::string( streamingEnabled ) == "0" )
        return AI_PROVIDER_STREAM_EVENT_SINK();

    return providerStreamSinkForRuntime( aSink, aRequestId, aProviderRound );
}


size_t providerRetryCount( const AI_PROVIDER_RESPONSE& aResponse )
{
    nlohmann::json trace = nlohmann::json::parse(
            toUtf8String( aResponse.m_ProviderTraceJson ), nullptr, false );

    if( !trace.is_object() || !trace.contains( "retry_history" )
        || !trace["retry_history"].is_array() )
    {
        return 0;
    }

    return trace["retry_history"].size();
}


nlohmann::json executedToolCallRefsJson( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    nlohmann::json refs = nlohmann::json::array();

    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        if( !toolCall.m_Executed )
            continue;

        refs.push_back( {
                { "tool_call_id", toUtf8String( toolCall.m_ToolCallId ) },
                { "tool_name", toUtf8String( toolCall.m_ToolName ) },
                { "allowed", toolCall.m_Allowed },
                { "executed", toolCall.m_Executed },
                { "error_code", toUtf8String( toolCall.m_ErrorCode ) }
        } );
    }

    return refs;
}


void copyIfPresent( nlohmann::json& aTarget, const nlohmann::json& aSource,
                    const char* aKey )
{
    if( aSource.contains( aKey ) )
        aTarget[aKey] = aSource[aKey];
}


nlohmann::json modelVisiblePayloadOrSelf( const nlohmann::json& aResult )
{
    if( aResult.is_object() && aResult.contains( "payload" )
        && aResult["payload"].is_object() )
    {
        return aResult["payload"];
    }

    return aResult;
}


nlohmann::json contextVersionJson( const AI_CONTEXT_VERSION& aVersion )
{
    return {
        { "document_revision", aVersion.m_DocumentRevision },
        { "selection_revision", aVersion.m_SelectionRevision },
        { "view_revision", aVersion.m_ViewRevision }
    };
}


nlohmann::json recoveryBasisJson( const AI_PROVIDER_REQUEST& aRequest,
                                  const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    nlohmann::json basis = {
        { "requires_checkpoint_resume", true },
        { "executed_tool_result_count", 0 },
        { "board_state_version", contextVersionJson( aRequest.m_ContextVersion ) },
        { "tool_results", nlohmann::json::array() }
    };

    size_t executedCount = 0;

    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        if( !toolCall.m_Executed )
            continue;

        ++executedCount;

        nlohmann::json tool = {
            { "tool_call_id", toUtf8String( toolCall.m_ToolCallId ) },
            { "tool_name", toUtf8String( toolCall.m_ToolName ) },
            { "allowed", toolCall.m_Allowed },
            { "executed", toolCall.m_Executed }
        };

        nlohmann::json result = nlohmann::json::parse(
                toUtf8String( toolCall.m_ResultJson ), nullptr, false );

        if( result.is_object() )
        {
            result = modelVisiblePayloadOrSelf( result );

            copyIfPresent( tool, result, "session_id" );
            copyIfPresent( tool, result, "hidden_session_id" );
            copyIfPresent( tool, result, "checkpoint_id" );
            copyIfPresent( tool, result, "rollback_checkpoint_id" );
            copyIfPresent( tool, result, "preview_id" );
            copyIfPresent( tool, result, "attempt_id" );

            if( result.contains( "session_journal" )
                && result["session_journal"].is_object()
                && result["session_journal"].contains( "operations" )
                && result["session_journal"]["operations"].is_array() )
            {
                tool["session_journal"] = result["session_journal"];
                tool["journal_operation_count"] =
                        result["session_journal"]["operations"].size();
            }

            if( result.contains( "attempt_session_journal" )
                && result["attempt_session_journal"].is_object()
                && result["attempt_session_journal"].contains( "operations" )
                && result["attempt_session_journal"]["operations"].is_array() )
            {
                tool["attempt_session_journal"] = result["attempt_session_journal"];
                tool["attempt_journal_operation_count"] =
                        result["attempt_session_journal"]["operations"].size();
            }
        }

        basis["tool_results"].push_back( std::move( tool ) );
    }

    basis["executed_tool_result_count"] = executedCount;
    return basis;
}


void markPostSideEffectProviderFailure(
        AI_PROVIDER_RESPONSE& aResponse,
        const AI_PROVIDER_REQUEST& aRequest,
        const std::vector<AI_TOOL_CALL_RECORD>& aHandledToolCalls )
{
    if( promptTraceStatusForResponse( aResponse ) != wxS( "provider_error" )
        || !hasExecutedToolCall( aHandledToolCalls ) )
    {
        return;
    }

    nlohmann::json trace = nlohmann::json::parse(
            toUtf8String( aResponse.m_ProviderTraceJson ), nullptr, false );

    if( trace.is_discarded() || !trace.is_object() )
    {
        trace = nlohmann::json::object();
        trace["schema"] = { { "name", "kisurf.ai.provider_trace" },
                            { "version", 1 } };
    }

    trace["runtime_guard"] = {
        { "reason", "post_side_effect_ambiguity" },
        { "action", "checkpoint_or_journal_recovery_required" },
        { "replay_policy", "do_not_blindly_reexecute_tools" },
        { "executed_tool_calls", executedToolCallRefsJson( aHandledToolCalls ) },
        { "recovery_basis", recoveryBasisJson( aRequest, aHandledToolCalls ) }
    };

    aResponse.m_ProviderTraceJson = fromUtf8String( trace.dump() );
}


void preserveToolCompletionWhenProviderFailsAfterStateChange(
        AI_PROVIDER_RESPONSE& aResponse,
        const std::vector<AI_TOOL_CALL_RECORD>& aHandledToolCalls )
{
    if( promptTraceStatusForResponse( aResponse ) != wxS( "provider_error" )
        || !hasStateChangingToolCall( aHandledToolCalls ) )
    {
        return;
    }

    aResponse.m_Title = wxS( "KiSurf Runtime" );
    aResponse.m_Body =
            wxS( "Tool execution completed, but the provider follow-up failed. "
                 "Recorded tool result facts:" );

    for( const AI_TOOL_CALL_RECORD& toolCall : aHandledToolCalls )
    {
        if( !toolResultIndicatesStateChange( toolCall ) )
            continue;

        aResponse.m_Body += wxS( "\n- " )
                            + AiSummarizeToolCallResultForProviderFailure(
                                    toolCall );
    }

    aResponse.m_ToolCalls.clear();
}


void appendPromptTrace( AI_PROMPT_TRACE_STORE* aStore,
                        const AI_PROVIDER_REQUEST& aRequest,
                        const AI_PROVIDER_RESPONSE& aResponse )
{
    if( !aStore )
        return;

    wxString error;
    aStore->Append( aRequest, promptTraceStatusForResponse( aResponse ),
                    aResponse.m_ProviderTraceJson, error );
}


void archiveLargeToolResult( AI_ARTIFACT_STORE* aStore,
                             const AI_PROVIDER_REQUEST& aRequest,
                             const AI_TOOL_CALL_RECORD& aToolCall,
                             const wxString& aAgentKind )
{
    constexpr size_t ARTIFACT_ARCHIVE_THRESHOLD_CHARS = 65536;

    if( !aStore || aToolCall.m_ResultJson.IsEmpty()
        || aToolCall.m_ResultJson.length() <= ARTIFACT_ARCHIVE_THRESHOLD_CHARS )
    {
        return;
    }

    if( aToolCall.m_ResultJson.Contains( wxS( "\"artifact_archive\"" ) ) )
        return;

    AI_ARTIFACT_RECORD artifact;
    wxString           error;

    if( isScriptOutputTool( aToolCall.m_ToolName ) )
    {
        AiStoreScriptOutputArtifact( aRequest.m_ContextSnapshot.m_ProjectId,
                                     aRequest.m_ContextSnapshot.m_DocumentId,
                                     aAgentKind, wxS( "trace" ),
                                     aToolCall.m_ToolCallId,
                                     aToolCall.m_ToolName,
                                     aToolCall.m_ArgumentsJson,
                                     aToolCall.m_ResultJson,
                                     *aStore, artifact, error );
        return;
    }

    AiStoreToolResultArtifact( aRequest.m_ContextSnapshot.m_ProjectId,
                               aRequest.m_ContextSnapshot.m_DocumentId,
                               aAgentKind, wxS( "trace" ),
                               aToolCall.m_ToolCallId,
                               aToolCall.m_ToolName,
                               aToolCall.m_ResultJson,
                               *aStore, artifact, error );
}


void archiveProviderRecoveryArtifact( AI_ARTIFACT_STORE* aStore,
                                      const AI_PROVIDER_REQUEST& aRequest,
                                      AI_PROVIDER_RESPONSE& aResponse,
                                      const wxString& aAgentKind,
                                      const wxString& aRuntimeName )
{
    if( !aStore || aResponse.m_ProviderTraceJson.IsEmpty() )
        return;

    nlohmann::json trace = nlohmann::json::parse(
            toUtf8String( aResponse.m_ProviderTraceJson ), nullptr, false );

    if( trace.is_discarded() || !trace.is_object()
        || !trace.contains( "runtime_guard" )
        || !trace["runtime_guard"].is_object()
        || !trace["runtime_guard"].contains( "recovery_basis" ) )
    {
        return;
    }

    AI_ARTIFACT_RECORD artifact;
    wxString           error;

    if( !AiStoreProviderRecoveryArtifact(
                aRequest.m_ContextSnapshot.m_ProjectId,
                aRequest.m_ContextSnapshot.m_DocumentId,
                aAgentKind, wxS( "trace" ), aRuntimeName,
                aRequest.m_RequestId, aResponse.m_ProviderTraceJson,
                *aStore, artifact, error ) )
    {
        return;
    }

    trace["runtime_guard"]["recovery_artifact_ref"] = {
        { "uri", toUtf8String( artifact.m_Uri ) },
        { "kind", "provider_recovery" },
        { "retention", toUtf8String( artifact.m_RetentionClass ) },
        { "request_id", aRequest.m_RequestId }
    };

    aResponse.m_ProviderTraceJson = fromUtf8String( trace.dump() );
}


nlohmann::json parseObjectOrEmpty( const wxString& aText )
{
    nlohmann::json parsed = nlohmann::json::parse( toUtf8String( aText ),
                                                   nullptr, false );

    if( parsed.is_discarded() || !parsed.is_object() )
        return nlohmann::json::object();

    return parsed;
}


void archiveVisualObservationForProviderInput( AI_ARTIFACT_STORE* aStore,
                                               AI_PROVIDER_REQUEST& aRequest,
                                               const wxString& aAgentKind )
{
    AI_VISUAL_SNAPSHOT& visual = aRequest.m_ContextSnapshot.m_Visual;

    if( !aStore || !visual.HasPixels() )
        return;

    AI_VISUAL_OBSERVATION_ARTIFACT visualArtifact;
    visualArtifact.m_Snapshot = visual;
    visualArtifact.m_SidecarJson = visual.m_SidecarJson;

    AI_ARTIFACT_RECORD artifact;
    wxString           error;

    if( !AiStoreVisualObservationArtifact(
                aRequest.m_ContextSnapshot.m_ProjectId,
                aRequest.m_ContextSnapshot.m_DocumentId,
                aAgentKind, wxS( "trace" ), visualArtifact,
                *aStore, artifact, error ) )
    {
        return;
    }

    nlohmann::json sidecar = parseObjectOrEmpty( visual.m_SidecarJson );

    sidecar["artifact_ref"] = {
        { "uri", toUtf8String( artifact.m_Uri ) },
        { "kind", "visual_observation" },
        { "retention", toUtf8String( artifact.m_RetentionClass ) },
        { "frame_id", toUtf8String( visual.m_FrameId ) },
        { "frame_kind", toUtf8String( visual.m_FrameKind ) }
    };

    visual.m_SidecarJson = fromUtf8String( sidecar.dump() );
}


class AI_CHAT_PROFILE_POLICY : public AI_AGENT_PROFILE_POLICY
{
public:
    wxString SystemPrompt() const override
    {
        return AiChatAgentSystemPrompt();
    }
};
} // namespace


wxString AI_AGENT_PROFILE_POLICY::SystemPrompt() const
{
    return wxString();
}


AI_RUNTIME::AI_RUNTIME( std::unique_ptr<AI_PROVIDER> aProvider ) :
        m_Provider( std::move( aProvider ) ),
        m_NextRequestId( 1 ),
        m_OwnedActivityLog( 256 ),
        m_ActivityLog( &m_OwnedActivityLog )
{
}


AI_RUNTIME::AI_RUNTIME( std::unique_ptr<AI_PROVIDER> aProvider,
                        AI_ACTIVITY_LOG& aActivityLog ) :
        m_Provider( std::move( aProvider ) ),
        m_NextRequestId( 1 ),
        m_OwnedActivityLog( 0 ),
        m_ActivityLog( &aActivityLog )
{
}


AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest )
{
    return Submit( std::move( aRequest ), AI_RUNTIME_STREAM_EVENT_SINK() );
}


AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(
        AI_PROVIDER& aProvider,
        AI_PROVIDER_REQUEST aRequest,
        AI_AGENT_CORE_CONTEXT aContext )
{
    AI_TOOL_EXECUTOR* executor = aContext.m_ToolExecutor;
    AI_PROMPT_TRACE_STORE* traceStore = aContext.m_PromptTraceStore;
    AI_ARTIFACT_STORE* artifactStore = aContext.m_ArtifactStore;
    AI_ACTIVITY_LOG* activityLog = aContext.m_ActivityLog;
    AI_RUNTIME_STREAM_EVENT_SINK eventSink = std::move( aContext.m_EventSink );
    AI_AGENT_PROFILE_POLICY defaultProfilePolicy;
    AI_AGENT_PROFILE_POLICY* profilePolicy = aContext.m_ProfilePolicy
                                                     ? aContext.m_ProfilePolicy
                                                     : &defaultProfilePolicy;

    if( aRequest.m_SystemPromptOverride.IsEmpty() )
        aRequest.m_SystemPromptOverride = profilePolicy->SystemPrompt();

    const wxString agentKind = aContext.m_AgentKind.IsEmpty()
                                       ? wxString( wxS( "agent" ) )
                                       : aContext.m_AgentKind;
    const wxString runtimeName = aContext.m_RuntimeName.IsEmpty()
                                         ? wxString( wxS( "AI_AGENT_CORE" ) )
                                         : aContext.m_RuntimeName;
    const auto runtimeCancelled =
            [&aContext]() -> bool
            {
                return aContext.m_CancelCheck && aContext.m_CancelCheck();
            };
    const auto providerInputForCall =
            [&aContext]( const AI_PROVIDER_REQUEST& aCompiledRequest,
                         const AI_PROVIDER_REQUEST& aRawRequest )
                    -> const AI_PROVIDER_REQUEST&
            {
                return aContext.m_ProviderReceivesCompiledInput
                               ? aCompiledRequest
                               : aRawRequest;
            };
    bool requestCancelled = false;

    const auto markCancelledResponse =
            [&aRequest]( AI_PROVIDER_RESPONSE& aResponse )
            {
                aResponse.m_RequestId = aRequest.m_RequestId;
                aResponse.m_Title = wxS( "AI Provider" );
                aResponse.m_Body = wxS( "Request cancelled." );
                aResponse.m_ToolCalls.clear();
            };

    AI_RUNTIME_STREAM_EVENT startedEvent;
    startedEvent.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::RequestStarted;
    startedEvent.m_RequestId = aRequest.m_RequestId;
    startedEvent.m_Message = wxS( "Request started." );
    emitRuntimeEvent( eventSink, startedEvent );

    if( executor )
        executor->BeginRequest( aRequest );

    struct REQUEST_EXECUTION_GUARD
    {
        AI_TOOL_EXECUTOR*          m_Executor = nullptr;
        const AI_PROVIDER_REQUEST* m_Request = nullptr;
        bool                       m_Finished = false;

        ~REQUEST_EXECUTION_GUARD()
        {
            if( m_Executor && m_Request && !m_Finished )
                m_Executor->AbortRequest( *m_Request );
        }
    } requestExecutionGuard{ executor, &aRequest, false };

    archiveVisualObservationForProviderInput( artifactStore, aRequest, agentKind );

    AI_PROVIDER_REQUEST providerRequest = AiCompileProviderInput( aRequest );

    const AI_PROVIDER_REQUEST& initialProviderRequest =
            providerInputForCall( providerRequest, aRequest );

    size_t totalOutputTokens = 0;
    const auto accumulateOutputTokens =
            [&totalOutputTokens]( const AI_PROVIDER_RESPONSE& aResponse )
            {
                totalOutputTokens += providerOutputTokens( aResponse );
            };

    size_t providerRound = 0;
    const auto invokeProvider =
            [&]( const AI_PROVIDER_REQUEST& aProviderRequest )
            {
                using CLOCK = std::chrono::steady_clock;

                AI_PROVIDER_REQUEST cancellableRequest = aProviderRequest;
                cancellableRequest.m_CancelCheck = aContext.m_CancelCheck;

                const size_t currentRound = ++providerRound;
                const auto   startedAt = CLOCK::now();

                AI_RUNTIME_STREAM_EVENT roundStarted;
                roundStarted.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundStarted;
                roundStarted.m_RequestId = aRequest.m_RequestId;
                roundStarted.m_ProviderRound = currentRound;
                roundStarted.m_Message = wxString::Format(
                        wxS( "Provider round %llu started." ),
                        static_cast<unsigned long long>( currentRound ) );
                emitRuntimeEvent( eventSink, roundStarted );

                bool firstOutputEmitted = false;
                AI_PROVIDER_STREAM_EVENT_SINK providerSink =
                        providerStreamSinkForRequest(
                                eventSink, aRequest.m_RequestId,
                                cancellableRequest, currentRound );

                if( providerSink )
                {
                    AI_PROVIDER_STREAM_EVENT_SINK downstream =
                            std::move( providerSink );
                    providerSink =
                            [&, downstream = std::move( downstream ),
                             currentRound, startedAt](
                                    const AI_PROVIDER_STREAM_EVENT& aEvent )
                            {
                                if( !firstOutputEmitted )
                                {
                                    firstOutputEmitted = true;
                                    const auto elapsed =
                                            std::chrono::duration_cast<
                                                    std::chrono::milliseconds>(
                                                    CLOCK::now() - startedAt );

                                    AI_RUNTIME_STREAM_EVENT firstOutput;
                                    firstOutput.m_Kind =
                                            AI_RUNTIME_STREAM_EVENT_KIND::ProviderFirstOutput;
                                    firstOutput.m_RequestId = aRequest.m_RequestId;
                                    firstOutput.m_ProviderRound = currentRound;
                                    firstOutput.m_ElapsedMilliseconds =
                                            static_cast<uint64_t>( elapsed.count() );
                                    firstOutput.m_Message = wxString::Format(
                                            wxS( "Provider round %llu produced its first output." ),
                                            static_cast<unsigned long long>( currentRound ) );
                                    emitRuntimeEvent( eventSink, firstOutput );
                                }

                                downstream( aEvent );
                            };
                }

                AI_PROVIDER_RESPONSE providerResponse =
                        aProvider.Generate( cancellableRequest,
                                            std::move( providerSink ) );
                const auto elapsed = std::chrono::duration_cast<
                        std::chrono::milliseconds>( CLOCK::now() - startedAt );

                AI_RUNTIME_STREAM_EVENT roundFinished;
                roundFinished.m_Kind =
                        AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundFinished;
                roundFinished.m_RequestId = aRequest.m_RequestId;
                roundFinished.m_ProviderRound = currentRound;
                roundFinished.m_ElapsedMilliseconds =
                        static_cast<uint64_t>( elapsed.count() );
                roundFinished.m_ProviderRetryCount =
                        providerRetryCount( providerResponse );
                roundFinished.m_Response = providerResponse;
                roundFinished.m_Message = wxString::Format(
                        wxS( "Provider round %llu finished." ),
                        static_cast<unsigned long long>( currentRound ) );
                emitRuntimeEvent( eventSink, roundFinished );
                return providerResponse;
            };

    AI_PROVIDER_RESPONSE response = invokeProvider( initialProviderRequest );
    accumulateOutputTokens( response );
    emitProviderResponseEvent( eventSink, aRequest.m_RequestId, response );

    appendPromptTrace( traceStore, providerRequest, response );

    if( runtimeCancelled() )
    {
        requestCancelled = true;
        markCancelledResponse( response );
    }

    std::vector<AI_TOOL_CALL_RECORD> handledToolCalls = aRequest.m_ToolResults;
    size_t                           toolRounds = 0;
    std::optional<AI_TOOL_CALL_RECORD> terminalToolFailure;

    while( !requestCancelled && !response.m_ToolCalls.empty()
           && toolRounds < aRequest.m_MaxToolRounds )
    {
        std::vector<AI_TOOL_CALL_RECORD> roundToolCalls = std::move( response.m_ToolCalls );
        std::vector<AI_TOOL_CALL_RECORD> completedRoundToolCalls;

        if( repeatsHandledToolCall( roundToolCalls, handledToolCalls ) )
            break;

        for( AI_TOOL_CALL_RECORD& toolCall : roundToolCalls )
        {
            if( runtimeCancelled() )
            {
                requestCancelled = true;
                break;
            }

            toolCall.m_RequestId = aRequest.m_RequestId;
            recordModelToolCall( *activityLog, providerRequest, toolCall );

            AI_RUNTIME_STREAM_EVENT toolStartedEvent;
            toolStartedEvent.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted;
            toolStartedEvent.m_RequestId = aRequest.m_RequestId;
            toolStartedEvent.m_ToolCall = toolCall;
            toolStartedEvent.m_Message =
                    wxString::Format( wxS( "Executing tool: %s" ),
                                      toolCall.m_ToolName );
            emitRuntimeEvent( eventSink, toolStartedEvent );

            AI_TOOL_INVOCATION_RESULT result;

            if( executor )
            {
                result = executor->HandleToolCall( providerRequest, toolCall,
                                                   aContext.m_ToolProfileContext );
            }
            else
            {
                result.m_RequestId = aRequest.m_RequestId;
                result.m_ToolCallId = toolCall.m_ToolCallId;
                result.m_ActionName = toolCall.m_ToolName;
                result.m_Allowed = false;
                result.m_Executed = false;
                result.m_ErrorCode = wxS( "no_tool_handler" );
                result.m_Message = wxS( "No tool handler installed." );
                result.m_ResultJson = fallbackToolResultEnvelopeJson( result );
            }

            if( aContext.m_AfterToolResult )
                aContext.m_AfterToolResult( toolCall, result );

            copyToolResult( toolCall, result );
            recordToolResult( *activityLog, result );
            recordPythonWorkerEvents( *activityLog, result );
            archiveLargeToolResult( artifactStore, aRequest, toolCall,
                                    agentKind );

            AI_RUNTIME_STREAM_EVENT toolFinishedEvent;
            toolFinishedEvent.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished;
            toolFinishedEvent.m_RequestId = aRequest.m_RequestId;
            toolFinishedEvent.m_ToolCall = toolCall;
            toolFinishedEvent.m_ToolResult = result;
            toolFinishedEvent.m_Message = result.m_Message;
            emitRuntimeEvent( eventSink, toolFinishedEvent );

            completedRoundToolCalls.push_back( std::move( toolCall ) );
        }

        handledToolCalls.insert( handledToolCalls.end(),
                                 std::make_move_iterator(
                                         completedRoundToolCalls.begin() ),
                                 std::make_move_iterator(
                                         completedRoundToolCalls.end() ) );
        ++toolRounds;

        if( aContext.m_AfterToolRound )
            aContext.m_AfterToolRound( handledToolCalls, toolRounds );

        if( requestCancelled || runtimeCancelled() )
        {
            requestCancelled = true;
            markCancelledResponse( response );
            break;
        }

        if( const AI_TOOL_CALL_RECORD* failure =
                    firstTerminalRuntimeToolFailure( handledToolCalls ) )
        {
            terminalToolFailure = *failure;
            break;
        }

        AI_PROVIDER_REQUEST continuationRequest = aRequest;
        continuationRequest.m_ToolResults = handledToolCalls;
        continuationRequest.m_ContextCompiled = false;
        continuationRequest.m_CompiledUserMessageText.Clear();
        continuationRequest.m_PromptTraceJson.Clear();

        providerRequest = AiCompileProviderInput( continuationRequest );
        const AI_PROVIDER_REQUEST& continuationProviderRequest =
                providerInputForCall( providerRequest, continuationRequest );

        AI_PROVIDER_RESPONSE continuationResponse =
                invokeProvider( continuationProviderRequest );
        accumulateOutputTokens( continuationResponse );
        emitProviderResponseEvent( eventSink, aRequest.m_RequestId, continuationResponse );
        markPostSideEffectProviderFailure( continuationResponse, providerRequest,
                                           handledToolCalls );
        archiveProviderRecoveryArtifact( artifactStore, providerRequest,
                                         continuationResponse, agentKind,
                                         runtimeName );
        appendPromptTrace( traceStore, providerRequest, continuationResponse );
        preserveToolCompletionWhenProviderFailsAfterStateChange(
                continuationResponse, handledToolCalls );

        if( runtimeCancelled() )
        {
            requestCancelled = true;
            markCancelledResponse( continuationResponse );
            continuationResponse.m_RequestId = aRequest.m_RequestId;
            response = std::move( continuationResponse );
            break;
        }

        continuationResponse.m_RequestId = aRequest.m_RequestId;
        response = std::move( continuationResponse );
    }

    if( !requestCancelled && terminalToolFailure )
    {
        AI_PROVIDER_REQUEST finalRequest =
                finalAnswerRequestAfterTerminalToolFailure(
                        aRequest, handledToolCalls, *terminalToolFailure );

        providerRequest = AiCompileProviderInput( finalRequest );
        const AI_PROVIDER_REQUEST& terminalFailureProviderRequest =
                providerInputForCall( providerRequest, finalRequest );

        AI_PROVIDER_RESPONSE finalResponse =
                invokeProvider( terminalFailureProviderRequest );
        accumulateOutputTokens( finalResponse );
        emitProviderResponseEvent( eventSink, aRequest.m_RequestId, finalResponse );
        markPostSideEffectProviderFailure( finalResponse, providerRequest,
                                           handledToolCalls );
        archiveProviderRecoveryArtifact( artifactStore, providerRequest,
                                         finalResponse, agentKind, runtimeName );
        appendPromptTrace( traceStore, providerRequest, finalResponse );
        preserveToolCompletionWhenProviderFailsAfterStateChange(
                finalResponse, handledToolCalls );
        finalResponse.m_RequestId = aRequest.m_RequestId;

        if( !finalResponse.m_ToolCalls.empty() )
        {
            finalResponse.m_ToolCalls.clear();

            if( finalResponse.m_Body.IsEmpty()
                || finalResponse.m_Body == wxS( "Tool call requested." ) )
            {
                finalResponse.m_Body =
                        wxS( "A terminal tool failure occurred after running the "
                             "available tools. Review the tool results in the log." );
            }
        }

        response = std::move( finalResponse );
    }

    if( !requestCancelled && !handledToolCalls.empty() && !response.m_ToolCalls.empty()
        && toolRounds >= aRequest.m_MaxToolRounds )
    {
        if( aContext.m_OnToolRoundBudgetExceeded )
        {
            std::vector<AI_TOOL_CALL_RECORD> unhandledToolCalls =
                    std::move( response.m_ToolCalls );

            aContext.m_OnToolRoundBudgetExceeded(
                    unhandledToolCalls, handledToolCalls, toolRounds, aRequest );

            handledToolCalls.insert(
                    handledToolCalls.end(),
                    std::make_move_iterator( unhandledToolCalls.begin() ),
                    std::make_move_iterator( unhandledToolCalls.end() ) );

            response.m_ToolCalls.clear();
        }
        else
        {
            AI_PROVIDER_REQUEST finalRequest =
                    finalAnswerRequestAfterToolBudget( aRequest, handledToolCalls,
                                                       toolRounds );

            providerRequest = AiCompileProviderInput( finalRequest );
            const AI_PROVIDER_REQUEST& budgetProviderRequest =
                    providerInputForCall( providerRequest, finalRequest );

            AI_PROVIDER_RESPONSE finalResponse =
                    invokeProvider( budgetProviderRequest );
            accumulateOutputTokens( finalResponse );
            emitProviderResponseEvent( eventSink, aRequest.m_RequestId, finalResponse );
            markPostSideEffectProviderFailure( finalResponse, providerRequest,
                                               handledToolCalls );
            archiveProviderRecoveryArtifact( artifactStore, providerRequest,
                                             finalResponse, agentKind, runtimeName );
            appendPromptTrace( traceStore, providerRequest, finalResponse );
            preserveToolCompletionWhenProviderFailsAfterStateChange(
                    finalResponse, handledToolCalls );
            finalResponse.m_RequestId = aRequest.m_RequestId;

            if( !finalResponse.m_ToolCalls.empty() )
            {
                finalResponse.m_ToolCalls.clear();

                if( finalResponse.m_Body.IsEmpty()
                    || finalResponse.m_Body == wxS( "Tool call requested." ) )
                {
                    finalResponse.m_Body =
                            wxS( "Tool round budget was exhausted after running the "
                                 "available tools. Review the tool results in the log." );
                }
            }

            response = std::move( finalResponse );
        }
    }

    if( requestCancelled || runtimeCancelled() )
    {
        requestCancelled = true;
        markCancelledResponse( response );
    }

    if( executor )
    {
        wxString transactionError;

        if( !executor->FinishRequest( aRequest, transactionError ) )
        {
            response.m_Title = wxS( "AI request transaction failed" );
            response.m_Body = transactionError.IsEmpty()
                                      ? wxString( wxS( "The editor could not commit the AI request transaction. No AI changes were committed." ) )
                                      : wxString( wxS( "The editor could not commit the AI request transaction: " ) )
                                                + transactionError;
        }

        requestExecutionGuard.m_Finished = true;
    }

    response.m_OutputTokens = totalOutputTokens;

    if( !handledToolCalls.empty() )
        response.m_ToolCalls = std::move( handledToolCalls );

    AI_TRACE_RECORD record;
    record.m_RequestId = aRequest.m_RequestId;
    record.m_Request = providerRequest;
    record.m_Response = response;
    record.m_Cancelled = requestCancelled;


    AI_RUNTIME_STREAM_EVENT finalEvent;
    finalEvent.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse;
    finalEvent.m_RequestId = aRequest.m_RequestId;
    finalEvent.m_Message = wxS( "Final response received." );
    finalEvent.m_TextDelta = response.m_Body;
    finalEvent.m_Response = response;
    emitRuntimeEvent( eventSink, finalEvent );

    AI_AGENT_CORE_RESULT run;
    run.m_Response = std::move( response );
    run.m_TraceRecord = std::move( record );
    return run;
}

AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest,
                                         AI_RUNTIME_STREAM_EVENT_SINK aEventSink )
{
    return Submit( std::move( aRequest ), std::move( aEventSink ),
                   AI_RUNTIME_CANCEL_CHECK() );
}


AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest,
                                         AI_RUNTIME_STREAM_EVENT_SINK aEventSink,
                                         AI_RUNTIME_CANCEL_CHECK aCancelCheck )
{
    aRequest.m_RequestId = m_NextRequestId.fetch_add( 1 );

    AI_PROVIDER* provider = nullptr;
    AI_AGENT_CORE_CONTEXT context;
    AI_CHAT_PROFILE_POLICY chatPolicy;
    context.m_EventSink = std::move( aEventSink );
    context.m_CancelCheck = std::move( aCancelCheck );
    context.m_ProfilePolicy = &chatPolicy;
    context.m_AgentKind = wxS( "chat" );
    context.m_RuntimeName = wxS( "AI_RUNTIME" );

    {
        std::lock_guard<std::mutex> lock( m_Mutex );
        provider = m_Provider.get();
        context.m_ToolExecutor = m_ToolExecutor;
        context.m_PromptTraceStore = m_PromptTraceStore;
        context.m_ArtifactStore = m_ArtifactStore;
        context.m_ActivityLog = m_ActivityLog;

        if( !context.m_EventSink )
            context.m_EventSink = m_StreamEventSink;
    }

    AI_AGENT_CORE core;
    AI_AGENT_CORE_RESULT run = core.Run( *provider, std::move( aRequest ),
                                         std::move( context ) );

    {
        std::lock_guard<std::mutex> lock( m_Mutex );
        m_TraceRecords.push_back( run.m_TraceRecord );
    }

    return std::move( run.m_Response );
}




bool AI_RUNTIME::Cancel( uint64_t aRequestId )
{
    std::lock_guard<std::mutex> lock( m_Mutex );

    for( AI_TRACE_RECORD& record : m_TraceRecords )
    {
        if( record.m_RequestId == aRequestId )
        {
            record.m_Cancelled = true;
            return true;
        }
    }

    return false;
}


void AI_RUNTIME::SetProvider( std::unique_ptr<AI_PROVIDER> aProvider )
{
    if( !aProvider )
        return;

    std::lock_guard<std::mutex> lock( m_Mutex );
    m_Provider = std::move( aProvider );
}


void AI_RUNTIME::SetToolExecutor( AI_TOOL_EXECUTOR* aExecutor )
{
    std::lock_guard<std::mutex> lock( m_Mutex );
    m_ToolExecutor = aExecutor;
}


void AI_RUNTIME::SetStreamEventSink( AI_RUNTIME_STREAM_EVENT_SINK aSink )
{
    std::lock_guard<std::mutex> lock( m_Mutex );
    m_StreamEventSink = std::move( aSink );
}


void AI_RUNTIME::SetPromptTraceStore( AI_PROMPT_TRACE_STORE* aStore )
{
    std::lock_guard<std::mutex> lock( m_Mutex );
    m_PromptTraceStore = aStore;
}


void AI_RUNTIME::SetArtifactStore( AI_ARTIFACT_STORE* aStore )
{
    std::lock_guard<std::mutex> lock( m_Mutex );
    m_ArtifactStore = aStore;
}


std::vector<AI_TRACE_RECORD> AI_RUNTIME::TraceRecords() const
{
    std::lock_guard<std::mutex> lock( m_Mutex );
    return m_TraceRecords;
}


std::vector<AI_ACTIVITY_RECORD> AI_RUNTIME::ActivityRecords() const
{
    return m_ActivityLog->Records();
}
