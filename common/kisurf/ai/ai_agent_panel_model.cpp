#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf/ai/ai_tool_result_materializer.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <initializer_list>
#include <utility>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


wxString documentWriteKey( const AI_NEXT_ACTION_CONTEXT_VERSION& aContextVersion )
{
    if( !aContextVersion.m_DocumentId.IsEmpty() )
    {
        wxString key = wxS( "identity:" );

        if( !aContextVersion.m_ProjectId.IsEmpty() )
            key << aContextVersion.m_ProjectId;
        else
            key << wxS( "*" );

        key << wxS( "/" ) << aContextVersion.m_DocumentId;
        return key;
    }

    if( !aContextVersion.m_BoardBaseHash.IsEmpty() )
        return wxS( "board:" ) + aContextVersion.m_BoardBaseHash;

    if( aContextVersion.m_ContextVersion.m_DocumentRevision != 0 )
    {
        return wxString::Format(
                wxS( "doc:%llu" ),
                static_cast<unsigned long long>(
                        aContextVersion.m_ContextVersion.m_DocumentRevision ) );
    }

    return wxS( "unknown" );
}


bool documentWriteKeysConflict( const wxString& aActiveKey,
                                const wxString& aRequestedKey )
{
    return aActiveKey == aRequestedKey || aActiveKey == wxS( "unknown" )
           || aRequestedKey == wxS( "unknown" );
}


bool textContainsAny( wxString aText, std::initializer_list<const wxString> aNeedles )
{
    aText.MakeLower();

    for( const wxString& needle : aNeedles )
    {
        wxString normalizedNeedle = needle;
        normalizedNeedle.MakeLower();

        if( !normalizedNeedle.IsEmpty() && aText.Contains( normalizedNeedle ) )
            return true;
    }

    return false;
}


bool chatRequestShouldStartWithToolCall( const wxString& aText,
                                         AI_EDITOR_KIND aEditorKind )
{
    if( aEditorKind == AI_EDITOR_KIND::Unknown )
        return false;

    return textContainsAny(
            aText,
            { wxS( "删除" ), wxS( "清除" ), wxS( "移除" ), wxS( "创建" ),
              wxS( "新建" ), wxS( "添加" ), wxS( "放置" ), wxS( "移动" ),
              wxS( "修改" ), wxS( "更改" ), wxS( "改成" ), wxS( "生成" ),
              wxS( "绘制" ), wxS( "布线" ), wxS( "走线" ), wxS( "过孔" ),
              wxS( "铺铜" ), wxS( "检查" ), wxS( "查询" ), wxS( "多少" ),
              wxS( "几个" ), wxS( "数量" ), wxS( "板子" ), wxS( "当前板" ),
              wxS( "封装" ), wxS( "元件" ), wxS( "器件" ), wxS( "排列" ),
              wxS( "排序" ), wxS( "按大小" ), wxS( "对齐" ),
              wxS( "delete" ), wxS( "remove" ), wxS( "clear" ),
              wxS( "create" ), wxS( "add" ), wxS( "place" ),
              wxS( "move" ), wxS( "modify" ), wxS( "change" ),
              wxS( "set " ), wxS( "draw" ), wxS( "route" ),
              wxS( "routing" ), wxS( "track" ), wxS( "tracks" ),
              wxS( "via" ), wxS( "vias" ), wxS( "zone" ), wxS( "fill" ),
              wxS( "drc" ), wxS( "check" ), wxS( "inspect" ),
              wxS( "count" ), wxS( "how many" ), wxS( "query" ),
              wxS( "list" ), wxS( "current board" ), wxS( "pcb" ),
              wxS( "footprint" ), wxS( "footprints" ), wxS( "component" ),
              wxS( "components" ), wxS( "arrange" ), wxS( "sort" ),
              wxS( "order" ), wxS( "align" ) } );
}


nlohmann::json parseJsonObjectOrString( const wxString& aText )
{
    if( aText.IsEmpty() )
        return nlohmann::json::object();

    try
    {
        nlohmann::json parsed = nlohmann::json::parse( toUtf8String( aText ) );

        if( parsed.is_object() )
            return parsed;
    }
    catch( const nlohmann::json::exception& )
    {
    }

    return nlohmann::json{ { "raw", toUtf8String( aText ) } };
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


bool toolCallResultIndicatesLiveBoardChange( const AI_TOOL_CALL_RECORD& aToolCall )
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

    return payload.is_object() && payload.contains( "board_mutated" )
           && payload["board_mutated"].is_boolean()
           && payload["board_mutated"].get<bool>();
}


bool hasLiveBoardChangingToolCall( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    return std::any_of( aToolCalls.begin(), aToolCalls.end(),
                        toolCallResultIndicatesLiveBoardChange );
}


bool providerResponseLooksFailed( const AI_PROVIDER_RESPONSE& aResponse )
{
    nlohmann::json trace = nlohmann::json::parse(
            toUtf8String( aResponse.m_ProviderTraceJson ), nullptr, false );

    if( trace.is_object() && trace.contains( "status" )
        && trace["status"].is_string()
        && trace["status"].get<std::string>() == "provider_error" )
    {
        return true;
    }

    return textContainsAny(
            aResponse.m_Title + wxS( "\n" ) + aResponse.m_Body,
            { wxS( "provider network error" ), wxS( "provider error" ),
              wxS( "timeout was reached" ), wxS( "http 502" ),
              wxS( "bad gateway" ) } );
}


void preserveLiveToolCompletionForProviderFailure(
        AI_PROVIDER_RESPONSE& aResponse )
{
    if( !providerResponseLooksFailed( aResponse )
        || !hasLiveBoardChangingToolCall( aResponse.m_ToolCalls ) )
    {
        return;
    }

    aResponse.m_Title = wxS( "KiSurf Runtime" );
    aResponse.m_Body =
            wxS( "Tool execution completed, but the provider follow-up failed. "
                 "Recorded tool result facts:" );

    for( const AI_TOOL_CALL_RECORD& toolCall : aResponse.m_ToolCalls )
    {
        if( !toolCallResultIndicatesLiveBoardChange( toolCall ) )
            continue;

        aResponse.m_Body += wxS( "\n- " )
                            + AiSummarizeToolCallResult(
                                    toolCall );
    }
}


AI_ACTIVITY_RECORD nextActionRuntimeFailureRecord(
        const AI_CONTEXT_SNAPSHOT& aContextSnapshot,
        const AI_ACTIVITY_RECORD& aActivity,
        const wxString& aReason,
        const wxString& aErrorCode,
        const wxString& aMessage )
{
    nlohmann::json args = {
        { "reason", toUtf8String( aReason ) },
        { "activity_sequence", aActivity.m_Sequence },
        { "context_version", toUtf8String( aContextSnapshot.m_Version.AsString() ) },
        { "tool_state", toUtf8String( aContextSnapshot.m_ToolState.KindAsString() ) },
        { "dynamic_context", toUtf8String( AiDynamicContextKind( aContextSnapshot ) ) }
    };

    nlohmann::json result = {
        { "ok", false },
        { "status", "failed" },
        { "error_code", toUtf8String( aErrorCode ) },
        { "message", toUtf8String( aMessage ) }
    };

    AI_ACTIVITY_RECORD record;
    record.m_RequestId = aActivity.m_RequestId;
    record.m_Kind = AI_ACTIVITY_KIND::PolicyDecision;
    record.m_EditorKind = aContextSnapshot.m_EditorKind;
    record.m_ActionName = wxS( "agent.next_action.next_action_failed" );
    record.m_ArgumentsJson = fromUtf8String( args.dump() );
    record.m_ResultJson = fromUtf8String( result.dump() );
    record.m_ErrorCode = aErrorCode;
    record.m_Allowed = false;
    record.m_Executed = true;
    record.m_Message = aMessage;
    return record;
}


void appendProviderRecoveryEntry(
        const AI_PROVIDER_RECOVERY_POLICY& aPolicy,
        const AI_PROVIDER_RECOVERY_RESUME_PLAN& aPlan,
        std::vector<AI_AGENT_OBSERVABILITY_ENTRY>& aEntries )
{
    if( !aPolicy.m_Available )
        return;

    nlohmann::json recoveryBasis =
            parseJsonObjectOrString( aPolicy.m_RecoveryBasisJson );
    nlohmann::json resumePacket = {
        { "schema",
          { { "name", "kisurf.ai.provider_recovery_resume" },
            { "version", 1 } } },
        { "artifact_uri", toUtf8String( aPolicy.m_ArtifactUri ) },
        { "agent_kind", toUtf8String( aPolicy.m_AgentKind ) },
        { "source", toUtf8String( aPolicy.m_Source ) },
        { "request_id", aPolicy.m_RequestId },
        { "reason", toUtf8String( aPolicy.m_Reason ) },
        { "provider_recovery_action", toUtf8String( aPolicy.m_Action ) },
        { "resume_action", "resume_from_checkpoint_or_journal" },
        { "replay_policy", "do_not_blindly_reexecute_tools" },
        { "blind_tool_replay_allowed", false },
        { "checkpoint_or_journal_resume_required", true },
        { "recovery_basis", recoveryBasis } };

    nlohmann::json details = {
        { "agent_kind", toUtf8String( aPolicy.m_AgentKind ) },
        { "artifact_kind", "provider_recovery" },
        { "artifact_uri", toUtf8String( aPolicy.m_ArtifactUri ) },
        { "request_id", aPolicy.m_RequestId },
        { "reason", toUtf8String( aPolicy.m_Reason ) },
        { "action", toUtf8String( aPolicy.m_Action ) },
        { "replay_policy", "do_not_blindly_reexecute_tools" },
        { "blind_tool_replay_allowed", aPolicy.m_BlindToolReplayAllowed },
        { "checkpoint_or_journal_resume_required",
          aPolicy.m_CheckpointOrJournalResumeRequired },
        { "resume_action", "resume_from_checkpoint_or_journal" },
        { "recovery_basis", recoveryBasis },
        { "resume_packet", resumePacket } };

    if( aPlan.m_Available )
        details["resume_plan"] = parseJsonObjectOrString( aPlan.m_PlanJson );

    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 900000000 + aPolicy.m_RequestId;
    entry.m_RequestId = aPolicy.m_RequestId;
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::System;
    entry.m_Title = wxS( "Provider recovery required" );
    entry.m_Summary =
            wxS( "[" ) + aPolicy.m_AgentKind
            + wxS( "] provider failed after side-effectful tool execution; "
                   "checkpoint/journal resume required; blind replay disabled." );
    entry.m_DetailsJson = fromUtf8String( details.dump() );
    aEntries.push_back( std::move( entry ) );
}
} // namespace


AI_AGENT_PANEL_MODEL::AI_AGENT_PANEL_MODEL( std::unique_ptr<AI_PROVIDER> aProvider ) :
        m_ActivityLog( 256 ),
        m_DefaultPromptTraceStore( std::make_unique<AI_PROMPT_TRACE_STORE>() ),
        m_DefaultMemoryStore( std::make_unique<AI_MEMORY_STORE>() ),
        m_DefaultLocalTextMemoryIndex( std::make_unique<AI_LOCAL_TEXT_MEMORY_INDEX>() ),
        m_DefaultArtifactStore( std::make_unique<AI_ARTIFACT_STORE>() ),
        m_DefaultChatSessionStore( std::make_unique<AI_CHAT_SESSION_STORE>() ),
        m_DefaultNextActionSessionStore( std::make_unique<AI_NEXT_ACTION_SESSION_STORE>() ),
        m_Runtime( std::move( aProvider ), m_ActivityLog ),
        m_NextActionRuntime( std::make_unique<AI_NEXT_ACTION_RUNTIME>(
                MakeDefaultAiProvider(), m_NextActionValidationService,
                m_NextActionPreviewService ) )
{
    SetPromptTraceStore( nullptr );
    SetMemoryStore( nullptr );
    SetLocalTextMemoryIndex( nullptr );
    SetArtifactStore( nullptr );
    SetChatSessionStore( nullptr );
    SetNextActionSessionStore( nullptr );
}


bool AI_AGENT_PANEL_MODEL::CanSend( const wxString& aText ) const
{
    wxString trimmed = aText;
    trimmed.Trim( true ).Trim( false );
    return !trimmed.IsEmpty();
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::SendUserText( const wxString& aText,
                                                         AI_EDITOR_KIND aEditorKind )
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = aEditorKind;
    return SendUserText( aText, aEditorKind, snapshot );
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::SendUserText( const wxString& aText,
                                                         AI_EDITOR_KIND aEditorKind,
                                                         AI_CONTEXT_SNAPSHOT aContextSnapshot )
{
    AI_CHAT_REQUEST_STATE state =
            PrepareUserTextRequest( aText, aEditorKind, std::move( aContextSnapshot ) );
    AI_PROVIDER_RESPONSE response = ExecutePreparedChatRequest( state );
    return FinishPreparedChatRequest( std::move( state ), std::move( response ) );
}


AI_RUNTIME_REQUEST_HANDLE AI_AGENT_PANEL_MODEL::BeginChatRequest()
{
    CancelActiveChatRequest();
    m_LastChatRequest = m_Runtime.NewRequest();
    m_ChatRequestActive = true;
    return m_LastChatRequest;
}


AI_CHAT_REQUEST_STATE AI_AGENT_PANEL_MODEL::PrepareUserTextRequest(
        const wxString& aText, AI_EDITOR_KIND aEditorKind,
        AI_CONTEXT_SNAPSHOT aContextSnapshot, AI_RUNTIME_REQUEST_HANDLE aHandle )
{
    AI_CHAT_REQUEST_STATE state;
    state.m_Handle = aHandle.Id() ? std::move( aHandle ) : BeginChatRequest();
    bool currentUserMessageAlreadyRecorded = false;

    const std::vector<AI_AGENT_MESSAGE>& messages =
            m_ChatSessionRuntime.Messages();

    if( !messages.empty() )
    {
        const AI_AGENT_MESSAGE& lastMessage = messages.back();
        currentUserMessageAlreadyRecorded =
                lastMessage.m_Role == wxS( "user" )
                && lastMessage.m_Text == aText;
    }

    std::vector<AI_AGENT_MESSAGE> priorMessages = messages;

    if( currentUserMessageAlreadyRecorded )
        priorMessages.pop_back();

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = state.m_Handle.Id();
    request.m_ConversationId = m_ChatSessionRuntime.ActiveConversationId();
    request.m_EditorKind = aEditorKind;
    request.m_ContextSnapshot = std::move( aContextSnapshot );
    request.m_ContextOutputTokenLimit = m_ChatSessionRuntime.ContextOutputTokenLimit();
    request.m_ContextOutputTokens = m_ChatSessionRuntime.ModelOutputTokens();

    if( request.m_ContextSnapshot.m_EditorKind == AI_EDITOR_KIND::Unknown )
        request.m_ContextSnapshot.m_EditorKind = aEditorKind;

    m_LastChatProjectId = request.m_ContextSnapshot.m_ProjectId;
    m_LastChatDocumentId = request.m_ContextSnapshot.m_DocumentId;
    if( !currentUserMessageAlreadyRecorded )
        RecordUserMessageForActiveChat( aText );

    std::vector<AI_ACTIVITY_RECORD> activity = ActivityRecords();

    for( const AI_ACTIVITY_RECORD& record : activity )
    {
        if( record.m_Sequence > m_ChatActivityBoundarySequence )
            request.m_ContextSnapshot.m_RecentActivity.push_back( record );
    }

    request.m_ContextVersion = request.m_ContextSnapshot.m_Version;
    request.m_UserText = aText;
    if( m_ToolRegistry )
        request.m_Context.m_Tools =
                m_ToolRegistry->ProjectModelTools( m_ToolRegistryProfile );
        request.m_Context.m_ToolChoice = chatRequestShouldStartWithToolCall( aText, aEditorKind )
                                             ? AI_MODEL_TOOL_CHOICE::Required
                                             : AI_MODEL_TOOL_CHOICE::Auto;

    request.m_Context.m_Messages =
            AI_AGENT_SESSION_RUNTIME::BuildModelMessages( priorMessages,
                                                          request.m_ContextOutputTokenLimit );

    if( request.m_ContextOutputTokens >= request.m_ContextOutputTokenLimit )
    {
        request.m_Context.m_HistorySummary =
            AI_AGENT_SESSION_RUNTIME::BuildHistorySummary(
                    priorMessages, request.m_Context.m_Messages, request.m_ContextOutputTokenLimit,
                        wxS( "Chat" ) );
    }

    AI_NEXT_ACTION_CONTEXT_VERSION ownershipContext;
    ownershipContext.m_ContextVersion = request.m_ContextVersion;
    ownershipContext.m_ProjectId = request.m_ContextSnapshot.m_ProjectId;
    ownershipContext.m_DocumentId = request.m_ContextSnapshot.m_DocumentId;
    state.m_OwnershipContext = ownershipContext;
    state.m_DocumentWriteOwned =
            TryAcquireDocumentWriteOwnership( wxS( "chat" ), ownershipContext );

    if( !state.m_DocumentWriteOwned )
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = state.m_Handle.Id();
        response.m_Title = wxS( "Document write ownership unavailable" );
        response.m_Body =
                wxS( "Cannot run chat tool calls because document write ownership "
                     "is currently held by another AI runtime." );
        state.m_PreflightCompleted = true;
        state.m_PreflightResponse = std::move( response );
    }

    state.m_Request = std::move( request );
    return state;
}


bool AI_AGENT_PANEL_MODEL::RecordUserMessageForActiveChat( const wxString& aText )
{
    if( !CanSend( aText ) )
        return false;

    if( !m_ChatSessionRuntime.RecordUserMessage( aText ) )
        return false;

    persistActiveChatSession();
    return true;
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::ExecutePreparedChatRequest(
        const AI_CHAT_REQUEST_STATE& aState )
{
    return ExecutePreparedChatRequest( aState, AI_RUNTIME_STREAM_EVENT_SINK() );
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::ExecutePreparedChatRequest(
        const AI_CHAT_REQUEST_STATE& aState,
        AI_RUNTIME_STREAM_EVENT_SINK aEventSink )
{
    return ExecutePreparedChatRequest( aState, std::move( aEventSink ), {} );
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::ExecutePreparedChatRequest(
        const AI_CHAT_REQUEST_STATE& aState,
        AI_RUNTIME_STREAM_EVENT_SINK aEventSink,
        AI_RUNTIME_CANCEL_CHECK aCancelCheck )
{
    if( aState.m_PreflightCompleted )
        return aState.m_PreflightResponse;

    return m_Runtime.Submit( aState.m_Request, std::move( aEventSink ),
                             std::move( aCancelCheck ), aState.m_Handle );
}


AI_PROVIDER_RESPONSE AI_AGENT_PANEL_MODEL::FinishPreparedChatRequest(
        AI_CHAT_REQUEST_STATE aState, AI_PROVIDER_RESPONSE aResponse )
{
    if( aState.m_DocumentWriteOwned )
        ReleaseDocumentWriteOwnership( wxS( "chat" ), aState.m_OwnershipContext );

    if( aState.m_Handle.Id() != LastRequestId() || !m_ChatRequestActive )
        return aResponse;

    m_ChatRequestActive = false;
    preserveLiveToolCompletionForProviderFailure( aResponse );

    if( aResponse.m_CompletedToolCallRounds.empty() )
    {
        m_ChatSessionRuntime.RecordToolCallMessages( aResponse.m_ToolCalls );
    }
    else
    {
        for( const std::vector<AI_TOOL_CALL_RECORD>& round :
             aResponse.m_CompletedToolCallRounds )
        {
            m_ChatSessionRuntime.RecordToolCallMessages( round );
        }
    }

    m_ChatSessionRuntime.RecordAssistantMessage( aResponse.m_Body,
                                                  aResponse.m_OutputTokens );
    persistActiveChatSession();

    return aResponse;
}


void AI_AGENT_PANEL_MODEL::DiscardPreparedChatRequest( AI_CHAT_REQUEST_STATE aState )
{
    if( aState.m_DocumentWriteOwned )
        ReleaseDocumentWriteOwnership( wxS( "chat" ), aState.m_OwnershipContext );
}


bool AI_AGENT_PANEL_MODEL::CancelActiveChatRequest()
{
    if( !m_ChatRequestActive )
        return false;

    m_LastChatRequest.Cancel();
    m_ChatRequestActive = false;
    return true;
}


bool AI_AGENT_PANEL_MODEL::LastRequestCancelled() const
{
    return m_LastChatRequest.IsCancelled();
}


void AI_AGENT_PANEL_MODEL::StartNewChat()
{
    CancelActiveChatRequest();
    m_LastChatRequest = {};
    const std::vector<AI_AGENT_MESSAGE>& existingMessages =
            m_ChatSessionRuntime.Messages();
    const uint64_t activeConversationId =
            m_ChatSessionRuntime.ActiveConversationId();

    if( m_ArtifactStore && !existingMessages.empty() )
    {
        const AI_CHAT_TRANSCRIPT_ARCHIVE archive =
                m_ChatSessionRuntime.BuildTranscriptArchive();

        AI_ARTIFACT_RECORD record;
        record.m_Kind = wxS( "chat_transcript" );
        record.m_ProjectId = m_LastChatProjectId;
        record.m_DocumentId = m_LastChatDocumentId;
        record.m_AgentKind = wxS( "chat" );
        record.m_Source = wxS( "chat.new" );
        record.m_MimeType = wxS( "application/json" );
        record.m_RetentionClass = wxS( "session_archive" );
        record.m_Summary = wxString::Format(
                wxS( "Archived chat session %llu with %llu messages" ),
                static_cast<unsigned long long>( archive.m_ConversationId ),
                static_cast<unsigned long long>( archive.m_MessageCount ) );
        record.m_MetadataJson = archive.m_MetadataJson;

        wxString error;
        m_ArtifactStore->StorePayload( record, archive.m_PayloadJson, error );
    }

    if( m_ToolSessionCancelHandler )
        m_ToolSessionCancelHandler( wxS( "chat.new" ) );

    if( m_NextActionRuntime )
        m_NextActionRuntime->ExpireActive();

    const uint64_t nextConversationId =
            m_ChatSessionStore
                    ? m_ChatSessionStore->NextConversationId(
                            activeConversationId + 1 )
                    : activeConversationId + 1;

    m_ChatSessionRuntime.StartNewConversation( nextConversationId );
    m_LastChatProjectId.Clear();
    m_LastChatDocumentId.Clear();

    AI_ACTIVITY_RECORD record;
    record.m_Kind = AI_ACTIVITY_KIND::UserAction;
    record.m_ActionName = wxS( "chat.new" );
    record.m_Message = wxS( "Started a new chat session." );
    AI_ACTIVITY_RECORD boundary = m_ActivityLog.Append( std::move( record ) );
    m_ChatActivityBoundarySequence = boundary.m_Sequence;
}


void AI_AGENT_PANEL_MODEL::SetProvider( std::unique_ptr<AI_PROVIDER> aProvider )
{
    m_Runtime.SetProvider( std::move( aProvider ) );
}


void AI_AGENT_PANEL_MODEL::SetPromptTraceStore( AI_PROMPT_TRACE_STORE* aStore )
{
    m_PromptTraceStore = aStore ? aStore : m_DefaultPromptTraceStore.get();

    m_Runtime.SetPromptTraceStore( m_PromptTraceStore );

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetPromptTraceStore( m_PromptTraceStore );
}


const wxString& AI_AGENT_PANEL_MODEL::PromptTraceStorePath() const
{
    return m_PromptTraceStore ? m_PromptTraceStore->Path()
                              : m_DefaultPromptTraceStore->Path();
}


void AI_AGENT_PANEL_MODEL::SetMemoryStore( AI_MEMORY_STORE* aStore )
{
    m_MemoryStore = aStore ? aStore : m_DefaultMemoryStore.get();

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetMemoryStore( m_MemoryStore );
}


void AI_AGENT_PANEL_MODEL::SetLocalTextMemoryIndex( AI_LOCAL_TEXT_MEMORY_INDEX* aIndex )
{
    m_LocalTextMemoryIndex =
            aIndex ? aIndex : m_DefaultLocalTextMemoryIndex.get();

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetLocalTextMemoryIndex( m_LocalTextMemoryIndex );
}


bool AI_AGENT_PANEL_MODEL::LoadLocalTextResearchDirectory(
        const wxString& aDirectory,
        const wxString& aProjectId,
        const wxString& aDocumentId,
        wxString& aError )
{
    if( !m_LocalTextMemoryIndex )
        SetLocalTextMemoryIndex( nullptr );

    AI_LOCAL_TEXT_FILE_RECORD_OPTIONS options;
    options.m_ProjectId = aProjectId;
    options.m_DocumentId = aDocumentId;
    options.m_AgentKind = wxS( "shared" );
    options.m_Type = wxS( "project_research" );
    options.m_Source = wxS( "research_folder" );
    options.m_AcceptanceState = wxS( "accepted" );
    options.m_TrustLevel = 75;
    options.m_Sequence = static_cast<uint64_t>(
            m_LocalTextMemoryIndex->Records().size() + 1 );

    return m_LocalTextMemoryIndex->LoadTextDirectory( aDirectory, options, aError );
}


const wxString& AI_AGENT_PANEL_MODEL::MemoryStorePath() const
{
    return m_MemoryStore ? m_MemoryStore->Path() : m_DefaultMemoryStore->Path();
}


void AI_AGENT_PANEL_MODEL::SetArtifactStore( AI_ARTIFACT_STORE* aStore )
{
    m_ArtifactStore = aStore ? aStore : m_DefaultArtifactStore.get();

    m_Runtime.SetArtifactStore( m_ArtifactStore );

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetArtifactStore( m_ArtifactStore );
}


const wxString& AI_AGENT_PANEL_MODEL::ArtifactStorePath() const
{
    return m_ArtifactStore ? m_ArtifactStore->ManifestPath()
                           : m_DefaultArtifactStore->ManifestPath();
}


void AI_AGENT_PANEL_MODEL::SetChatSessionStore( AI_CHAT_SESSION_STORE* aStore )
{
    m_ChatSessionStore = aStore ? aStore : m_DefaultChatSessionStore.get();

    if( m_ChatSessionStore && m_ChatSessionRuntime.Empty() )
        m_ChatSessionRuntime.SetActiveConversationId(
                m_ChatSessionStore->NextConversationId() );
}


const wxString& AI_AGENT_PANEL_MODEL::ChatSessionStoreDirectory() const
{
    return m_ChatSessionStore ? m_ChatSessionStore->Directory()
                              : m_DefaultChatSessionStore->Directory();
}


void AI_AGENT_PANEL_MODEL::SetNextActionSessionStore(
        AI_NEXT_ACTION_SESSION_STORE* aStore )
{
    m_NextActionSessionStore =
            aStore ? aStore : m_DefaultNextActionSessionStore.get();

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetSessionStore( m_NextActionSessionStore );
}


const wxString& AI_AGENT_PANEL_MODEL::NextActionSessionStoreDirectory() const
{
    return m_NextActionSessionStore ? m_NextActionSessionStore->Directory()
                                    : m_DefaultNextActionSessionStore->Directory();
}


void AI_AGENT_PANEL_MODEL::persistActiveChatSession()
{
    const std::vector<AI_AGENT_MESSAGE>& messages =
            m_ChatSessionRuntime.Messages();

    if( !m_ChatSessionStore || messages.empty() )
        return;

    AI_CHAT_SESSION_RECORD record;
    record.m_ConversationId = m_ChatSessionRuntime.ActiveConversationId();
    record.m_ProjectId = m_LastChatProjectId;
    record.m_DocumentId = m_LastChatDocumentId;
    record.m_Messages = messages;

    wxString error;
    m_ChatSessionStore->WriteSession( record, error );
}


AI_PROVIDER_RECOVERY_POLICY AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryPolicy() const
{
    AI_PROVIDER_RECOVERY_POLICY policy;

    if( !m_ArtifactStore )
        return policy;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastChatProjectId;
    query.m_DocumentId = m_LastChatDocumentId;
    query.m_AgentKind = wxS( "chat" );

    wxString error;
    return AiEvaluateLatestProviderRecovery( *m_ArtifactStore, query, error );
}


AI_PROVIDER_RECOVERY_POLICY
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryPolicy() const
{
    AI_PROVIDER_RECOVERY_POLICY policy;

    if( !m_ArtifactStore )
        return policy;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastNextActionProjectId;
    query.m_DocumentId = m_LastNextActionDocumentId;
    query.m_AgentKind = wxS( "next_action" );

    wxString error;
    return AiEvaluateLatestProviderRecovery( *m_ArtifactStore, query, error );
}


AI_PROVIDER_RECOVERY_RESUME_PACKET
AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryResumePacket() const
{
    AI_PROVIDER_RECOVERY_RESUME_PACKET packet;

    if( !m_ArtifactStore )
        return packet;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastChatProjectId;
    query.m_DocumentId = m_LastChatDocumentId;
    query.m_AgentKind = wxS( "chat" );

    wxString error;
    return AiBuildLatestProviderRecoveryResumePacket( *m_ArtifactStore, query,
                                                      error );
}


AI_PROVIDER_RECOVERY_RESUME_PACKET
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryResumePacket() const
{
    AI_PROVIDER_RECOVERY_RESUME_PACKET packet;

    if( !m_ArtifactStore )
        return packet;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastNextActionProjectId;
    query.m_DocumentId = m_LastNextActionDocumentId;
    query.m_AgentKind = wxS( "next_action" );

    wxString error;
    return AiBuildLatestProviderRecoveryResumePacket( *m_ArtifactStore, query,
                                                      error );
}


AI_PROVIDER_RECOVERY_RESUME_PLAN
AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryResumePlan() const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan;

    if( !m_ArtifactStore )
        return plan;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastChatProjectId;
    query.m_DocumentId = m_LastChatDocumentId;
    query.m_AgentKind = wxS( "chat" );

    wxString error;
    return AiBuildLatestProviderRecoveryResumePlan( *m_ArtifactStore, query,
                                                    error );
}


AI_PROVIDER_RECOVERY_RESUME_PLAN
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryResumePlan() const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan;

    if( !m_ArtifactStore )
        return plan;

    AI_PROVIDER_RECOVERY_QUERY query;
    query.m_ProjectId = m_LastNextActionProjectId;
    query.m_DocumentId = m_LastNextActionDocumentId;
    query.m_AgentKind = wxS( "next_action" );

    wxString error;
    return AiBuildLatestProviderRecoveryResumePlan( *m_ArtifactStore, query,
                                                    error );
}


AI_PROVIDER_RECOVERY_PREFLIGHT_RESULT
AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryPreflight(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestChatProviderRecoveryResumePlan();

    return AiPreflightProviderRecoveryResumePlan( plan, aContext );
}


AI_PROVIDER_RECOVERY_PREFLIGHT_RESULT
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryPreflight(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestNextActionProviderRecoveryResumePlan();

    return AiPreflightProviderRecoveryResumePlan( plan, aContext );
}


AI_PROVIDER_RECOVERY_REPLAY_REQUEST
AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryReplayRequest(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestChatProviderRecoveryResumePlan();

    return AiBuildProviderRecoveryReplayRequest( plan, aContext );
}


AI_PROVIDER_RECOVERY_REPLAY_REQUEST
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryReplayRequest(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestNextActionProviderRecoveryResumePlan();

    return AiBuildProviderRecoveryReplayRequest( plan, aContext );
}


AI_PROVIDER_RECOVERY_EPISODE
AI_AGENT_PANEL_MODEL::LatestChatProviderRecoveryEpisode(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestChatProviderRecoveryResumePlan();

    return AiBuildProviderRecoveryEpisode( plan, aContext );
}


AI_PROVIDER_RECOVERY_EPISODE
AI_AGENT_PANEL_MODEL::LatestNextActionProviderRecoveryEpisode(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext ) const
{
    AI_PROVIDER_RECOVERY_RESUME_PLAN plan =
            LatestNextActionProviderRecoveryResumePlan();

    return AiBuildProviderRecoveryEpisode( plan, aContext );
}


AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_RESULT
AI_AGENT_PANEL_MODEL::ExecuteChatProviderRecoveryReplayRequest(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext,
        const AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_OPTIONS& aOptions,
        AI_ACCEPT_APPLY_ADAPTER& aAdapter ) const
{
    AI_PROVIDER_RECOVERY_REPLAY_REQUEST request =
            LatestChatProviderRecoveryReplayRequest( aContext );

    return AiExecuteProviderRecoveryReplayRequest( request, aOptions, aAdapter );
}


AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_RESULT
AI_AGENT_PANEL_MODEL::ExecuteNextActionProviderRecoveryReplayRequest(
        const AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT& aContext,
        const AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_OPTIONS& aOptions,
        AI_ACCEPT_APPLY_ADAPTER& aAdapter ) const
{
    AI_PROVIDER_RECOVERY_REPLAY_REQUEST request =
            LatestNextActionProviderRecoveryReplayRequest( aContext );

    return AiExecuteProviderRecoveryReplayRequest( request, aOptions, aAdapter );
}


void AI_AGENT_PANEL_MODEL::SetNextActionProvider( std::unique_ptr<AI_PROVIDER> aProvider )
{
    if( aProvider )
    {
        m_NextActionRuntime = std::make_unique<AI_NEXT_ACTION_RUNTIME>(
                std::move( aProvider ), m_NextActionValidationService,
                m_NextActionPreviewService );
        m_NextActionRuntime->SetShadowBoardSeeder( m_NextActionShadowBoardSeeder );
        m_NextActionRuntime->SetInspectionReader( m_NextActionInspectionReader );

        if( m_NextActionContextSampler )
            m_NextActionRuntime->SetCurrentContextSampler( m_NextActionContextSampler );

        if( m_PromptTraceStore )
            m_NextActionRuntime->SetPromptTraceStore( m_PromptTraceStore );

        if( m_MemoryStore )
            m_NextActionRuntime->SetMemoryStore( m_MemoryStore );

        if( m_LocalTextMemoryIndex )
            m_NextActionRuntime->SetLocalTextMemoryIndex( m_LocalTextMemoryIndex );

        if( m_ArtifactStore )
            m_NextActionRuntime->SetArtifactStore( m_ArtifactStore );

        if( m_NextActionSessionStore )
            m_NextActionRuntime->SetSessionStore( m_NextActionSessionStore );

        m_NextActionRuntime->SetModelContextWindow( m_ChatSessionRuntime.ModelContextWindow() );

        if( m_NextActionPythonWorker )
            m_NextActionRuntime->SetPythonWorker( m_NextActionPythonWorker.get() );
    }
    else
    {
        m_NextActionRuntime.reset();
    }
}


void AI_AGENT_PANEL_MODEL::SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW aWindow )
{
    m_ChatSessionRuntime.SetModelContextWindow( aWindow );

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetModelContextWindow( std::move( aWindow ) );
}


void AI_AGENT_PANEL_MODEL::ConfigureNextActionServices(
        AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        AI_SESSION_VALIDATION_SERVICE* aValidationService,
        AI_SESSION_SHADOW_BOARD_SEEDER* aShadowBoardSeeder )
{
    m_NextActionPreviewService = aPreviewService;
    m_NextActionValidationService = aValidationService;
    m_NextActionShadowBoardSeeder = aShadowBoardSeeder;

    if( m_NextActionRuntime )
    {
        m_NextActionRuntime->SetServices( aValidationService, aPreviewService );
        m_NextActionRuntime->SetShadowBoardSeeder( aShadowBoardSeeder );
    }
}


void AI_AGENT_PANEL_MODEL::ConfigureNextActionPythonWorker(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker )
{
    m_NextActionPythonWorker = std::move( aPythonWorker );

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetPythonWorker( m_NextActionPythonWorker.get() );
}


void AI_AGENT_PANEL_MODEL::ConfigureNextActionCurrentContextSampler(
        std::function<AI_NEXT_ACTION_CONTEXT_VERSION()> aSampler )
{
    m_NextActionContextSampler = std::move( aSampler );

    if( m_NextActionRuntime )
        m_NextActionRuntime->SetCurrentContextSampler( m_NextActionContextSampler );
}


void AI_AGENT_PANEL_MODEL::ConfigureNextActionInspectionReader( AI_NEXT_ACTION_INSPECTION_READER aReader )
{
    m_NextActionInspectionReader = std::move( aReader );
    if( m_NextActionRuntime )
        m_NextActionRuntime->SetInspectionReader( m_NextActionInspectionReader );
}


bool AI_AGENT_PANEL_MODEL::TryAcquireDocumentWriteOwnership(
        const wxString& aOwnerNamespace,
        const AI_NEXT_ACTION_CONTEXT_VERSION& aContextVersion )
{
    if( aOwnerNamespace.IsEmpty() )
        return false;

    const wxString documentKey = documentWriteKey( aContextVersion );

    for( DOCUMENT_WRITE_OWNERSHIP& ownership : m_DocumentWriteOwnerships )
    {
        if( !documentWriteKeysConflict( ownership.m_DocumentKey, documentKey ) )
            continue;

        if( ownership.m_OwnerNamespace != aOwnerNamespace )
            return false;

        if( ownership.m_DocumentKey == documentKey )
        {
            ++ownership.m_Depth;
            return true;
        }
    }

    m_DocumentWriteOwnerships.push_back( DOCUMENT_WRITE_OWNERSHIP{
        aOwnerNamespace,
        documentKey,
        m_NextDocumentWriteLeaseId++
    } );

    return true;
}


bool AI_AGENT_PANEL_MODEL::ReleaseDocumentWriteOwnership(
        const wxString& aOwnerNamespace,
        const AI_NEXT_ACTION_CONTEXT_VERSION& aContextVersion )
{
    const wxString documentKey = documentWriteKey( aContextVersion );

    for( auto it = m_DocumentWriteOwnerships.begin();
         it != m_DocumentWriteOwnerships.end(); ++it )
    {
        if( it->m_OwnerNamespace != aOwnerNamespace
            || it->m_DocumentKey != documentKey )
        {
            continue;
        }

        if( it->m_Depth > 1 )
        {
            --it->m_Depth;
            return true;
        }

        m_DocumentWriteOwnerships.erase( it );
        return true;
    }

    return false;
}


std::optional<wxString> AI_AGENT_PANEL_MODEL::ActiveDocumentWriteOwnerNamespace() const
{
    if( m_DocumentWriteOwnerships.empty() )
        return std::nullopt;

    return m_DocumentWriteOwnerships.front().m_OwnerNamespace;
}


void AI_AGENT_PANEL_MODEL::ReloadDefaultProviders()
{
    AI_MODEL_PROFILE profile = AI_MODEL_CONFIG_STORE::LoadActiveUserProfile();
    SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW::ForProfile( profile ) );
    SetProvider( MakeAiProviderFromProfile( profile ) );
    SetNextActionProvider( MakeAiProviderFromProfile( profile ) );
}


void AI_AGENT_PANEL_MODEL::SetToolExecutor( AI_TOOL_EXECUTOR* aExecutor )
{
    m_Runtime.SetToolExecutor( aExecutor );
}


void AI_AGENT_PANEL_MODEL::SetToolSessionCancelHandler(
        std::function<void( const wxString& )> aCancelHandler )
{
    m_ToolSessionCancelHandler = std::move( aCancelHandler );
}


void AI_AGENT_PANEL_MODEL::SetToolRegistry( const AI_TOOL_REGISTRY* aRegistry,
                                            AI_AGENT_PROFILE_KIND aProfile )
{
    m_ToolRegistry = aRegistry;
    m_ToolRegistryProfile = aProfile;
}


void AI_AGENT_PANEL_MODEL::RegisterMemorySearchTool(
        AI_TOOL_REGISTRY& aRegistry ) const
{
    ::RegisterMemorySearchTool( aRegistry, m_MemoryStore, m_LocalTextMemoryIndex );
}


void AI_AGENT_PANEL_MODEL::RegisterArtifactReadTool(
        AI_TOOL_REGISTRY& aRegistry ) const
{
    ::RegisterArtifactReadTool( aRegistry,
                                [this]() { return m_ArtifactStore; } );
}


AI_ACTIVITY_RECORD AI_AGENT_PANEL_MODEL::RecordActivity( AI_ACTIVITY_RECORD aRecord )
{
    return m_ActivityLog.Append( std::move( aRecord ) );
}


void AI_AGENT_PANEL_MODEL::SetNextActionAgentEnabled( bool aEnabled )
{
    m_NextActionAgentEnabled = aEnabled;
}


std::vector<AI_ACTIVITY_RECORD> AI_AGENT_PANEL_MODEL::ActivityRecords() const
{
    return m_ActivityLog.Records();
}


std::vector<AI_AGENT_OBSERVABILITY_ENTRY> AI_AGENT_PANEL_MODEL::ObservabilityEntries(
        size_t aLimit ) const
{
    AI_AGENT_OBSERVABILITY_LOG formatter;
    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> nextActionReplayTraces;

    if( m_NextActionRuntime )
        nextActionReplayTraces = m_NextActionRuntime->ReplayTraceRecords();

    std::vector<AI_AGENT_OBSERVABILITY_ENTRY> entries =
            formatter.Build( m_Runtime.TraceRecords(), ActivityRecords(),
                             Suggestions(), nextActionReplayTraces, 0 );

    appendProviderRecoveryEntry( LatestChatProviderRecoveryPolicy(),
                                 LatestChatProviderRecoveryResumePlan(), entries );
    appendProviderRecoveryEntry( LatestNextActionProviderRecoveryPolicy(),
                                 LatestNextActionProviderRecoveryResumePlan(),
                                 entries );

    std::stable_sort( entries.begin(), entries.end(),
                      []( const AI_AGENT_OBSERVABILITY_ENTRY& aFirst,
                          const AI_AGENT_OBSERVABILITY_ENTRY& aSecond )
                      {
                          return aFirst.m_Sequence < aSecond.m_Sequence;
                      } );

    if( aLimit > 0 && entries.size() > aLimit )
        entries.erase( entries.begin(),
                       entries.end() - static_cast<std::ptrdiff_t>( aLimit ) );

    for( size_t ii = 0; ii < entries.size(); ++ii )
        entries[ii].m_Sequence = ii + 1;

    return entries;
}


void AI_AGENT_PANEL_MODEL::SetActiveWorkspaceContext( AI_AGENT_WORKSPACE_CONTEXT_KIND aMode )
{
    m_ActiveWorkspaceContext = aMode;

    if( !m_WorkspaceContextStates.contains( aMode ) )
    {
        AI_AGENT_WORKSPACE_CONTEXT_STATE state;
        state.m_ContextKind = aMode;
        m_WorkspaceContextStates.emplace( aMode, state );
    }
}


void AI_AGENT_PANEL_MODEL::SaveWorkspaceContextState( AI_AGENT_WORKSPACE_CONTEXT_STATE aState )
{
    const AI_AGENT_WORKSPACE_CONTEXT_KIND mode = aState.m_ContextKind;
    m_WorkspaceContextStates[mode] = std::move( aState );
}


AI_AGENT_WORKSPACE_CONTEXT_STATE AI_AGENT_PANEL_MODEL::ActiveWorkspaceContextState() const
{
    auto it = m_WorkspaceContextStates.find( m_ActiveWorkspaceContext );

    if( it != m_WorkspaceContextStates.end() )
        return it->second;

    AI_AGENT_WORKSPACE_CONTEXT_STATE state;
    state.m_ContextKind = m_ActiveWorkspaceContext;
    return state;
}


std::optional<AI_AGENT_WORKSPACE_CONTEXT_STATE> AI_AGENT_PANEL_MODEL::WorkspaceContextState(
        AI_AGENT_WORKSPACE_CONTEXT_KIND aMode ) const
{
    auto it = m_WorkspaceContextStates.find( aMode );

    if( it == m_WorkspaceContextStates.end() )
        return std::nullopt;

    return it->second;
}


std::vector<AI_AGENT_WORKSPACE_CONTEXT_STATE> AI_AGENT_PANEL_MODEL::WorkspaceContextStates() const
{
    std::vector<AI_AGENT_WORKSPACE_CONTEXT_STATE> states;
    states.reserve( m_WorkspaceContextStates.size() );

    for( const auto& [mode, state] : m_WorkspaceContextStates )
        states.push_back( state );

    return states;
}


std::optional<AI_SUGGESTION_RECORD>
AI_AGENT_PANEL_MODEL::UpdateNextActionSuggestionsIfEnabled(
        AI_CONTEXT_SNAPSHOT aContextSnapshot, AI_ACTIVITY_RECORD aActivity,
        const wxString& aReason,
        AI_RUNTIME_CANCEL_CHECK aCancelCheck )
{
    if( !m_NextActionAgentEnabled )
        return std::nullopt;

    if( !m_NextActionRuntime )
        return std::nullopt;

    m_LastNextActionProjectId = aContextSnapshot.m_ProjectId;
    m_LastNextActionDocumentId = aContextSnapshot.m_DocumentId;

    const AI_CONTEXT_SNAPSHOT failureContext = aContextSnapshot;
    const AI_ACTIVITY_RECORD   failureActivity = aActivity;

    try
    {
        AI_SUGGESTION_TRIGGER trigger;
        trigger.m_EditorKind = aContextSnapshot.m_EditorKind;
        trigger.m_ContextVersion = aContextSnapshot.m_Version;
        trigger.m_ContextSnapshot = std::move( aContextSnapshot );
        trigger.m_Activity = std::move( aActivity );
        trigger.m_Reason = aReason;
        trigger.m_PreviewOnly = true;
        std::optional<AI_SUGGESTION_RECORD> suggestion =
                m_NextActionRuntime->Update( std::move( trigger ),
                                             std::move( aCancelCheck ) );
        return suggestion;
    }
    catch( const std::exception& e )
    {
        RecordActivity( nextActionRuntimeFailureRecord(
                failureContext, failureActivity, aReason,
                wxS( "next_action_runtime_exception" ),
                wxString::FromUTF8( e.what() ) ) );
        return std::nullopt;
    }
    catch( ... )
    {
        RecordActivity( nextActionRuntimeFailureRecord(
                failureContext, failureActivity, aReason,
                wxS( "next_action_runtime_exception" ),
                wxS( "Next Action runtime failed with an unknown exception." ) ) );
        return std::nullopt;
    }
}


std::optional<AI_SUGGESTION_RECORD> AI_AGENT_PANEL_MODEL::AddSuggestion(
        AI_SUGGESTION_RECORD aSuggestion )
{
    return m_NextActionRuntime
           ? m_NextActionRuntime->AddPublishedSuggestion( std::move( aSuggestion ) )
           : std::nullopt;
}


std::vector<AI_SUGGESTION_RECORD> AI_AGENT_PANEL_MODEL::Suggestions() const
{
    return m_NextActionRuntime ? m_NextActionRuntime->Suggestions()
                               : std::vector<AI_SUGGESTION_RECORD>();
}


std::optional<AI_SUGGESTION_RECORD> AI_AGENT_PANEL_MODEL::FindSuggestion(
        uint64_t aSuggestionId ) const
{
    if( m_NextActionRuntime )
    {
        if( std::optional<AI_SUGGESTION_RECORD> suggestion =
                    m_NextActionRuntime->FindSuggestion( aSuggestionId ) )
        {
            return suggestion;
        }
    }

    return std::nullopt;
}


std::optional<uint64_t> AI_AGENT_PANEL_MODEL::LatestActiveSuggestionId() const
{
    std::vector<AI_SUGGESTION_RECORD> records = Suggestions();

    for( auto it = records.rbegin(); it != records.rend(); ++it )
    {
        if( it->m_Status == AI_SUGGESTION_STATUS::Pending
            || it->m_Status == AI_SUGGESTION_STATUS::Previewing )
        {
            return it->m_Id;
        }
    }

    return std::nullopt;
}


bool AI_AGENT_PANEL_MODEL::CanPreviewSuggestion( uint64_t aSuggestionId ) const
{
    if( m_NextActionRuntime && m_NextActionRuntime->CanPreview( aSuggestionId ) )
        return true;

    return false;
}


bool AI_AGENT_PANEL_MODEL::CanAcceptSuggestion( uint64_t aSuggestionId ) const
{
    if( m_NextActionRuntime && m_NextActionRuntime->CanAccept( aSuggestionId ) )
        return true;

    return false;
}


bool AI_AGENT_PANEL_MODEL::PreviewSuggestion( uint64_t aSuggestionId,
                                              AI_PREVIEW_MANAGER& aPreviewManager )
{
    if( m_NextActionRuntime && m_NextActionRuntime->BeginPreview( aSuggestionId,
                                                                  aPreviewManager ) )
    {
        return true;
    }

    return false;
}


bool AI_AGENT_PANEL_MODEL::AcceptSuggestion( uint64_t aSuggestionId,
                                             AI_EDIT_SESSION& aEditSession,
                                             const AI_NEXT_ACTION_CONTEXT_VERSION& aCurrentContextVersion )
{
    if( m_NextActionRuntime && m_NextActionRuntime->FindSuggestion( aSuggestionId ) )
    {
        if( !TryAcquireDocumentWriteOwnership( wxS( "nextaction" ),
                                               aCurrentContextVersion ) )
        {
            return false;
        }

        const bool accepted = m_NextActionRuntime->Accept(
                aSuggestionId, aEditSession, aCurrentContextVersion );

        ReleaseDocumentWriteOwnership( wxS( "nextaction" ),
                                       aCurrentContextVersion );
        return accepted;
    }

    wxUnusedVar( aEditSession );
    wxUnusedVar( aCurrentContextVersion );
    return false;
}


bool AI_AGENT_PANEL_MODEL::RecordSuggestionGateResult(
        uint64_t aSuggestionId, const wxString& aKey,
        const AI_NEXT_ACTION_GATE_RESULT& aGate )
{
    return m_NextActionRuntime
           && m_NextActionRuntime->RecordSuggestionGateResult(
                   aSuggestionId, aKey, aGate );
}


bool AI_AGENT_PANEL_MODEL::MarkSuggestionAccepted( uint64_t aSuggestionId )
{
    if( m_NextActionRuntime && m_NextActionRuntime->MarkAccepted( aSuggestionId ) )
        return true;

    return false;
}


bool AI_AGENT_PANEL_MODEL::RejectSuggestion( uint64_t aSuggestionId )
{
    if( m_NextActionRuntime && m_NextActionRuntime->Reject( aSuggestionId ) )
        return true;

    return false;
}


bool AI_AGENT_PANEL_MODEL::ExpireSuggestion( uint64_t aSuggestionId )
{
    return m_NextActionRuntime && m_NextActionRuntime->Expire( aSuggestionId );
}


size_t AI_AGENT_PANEL_MODEL::ExpireActiveSuggestions()
{
    return m_NextActionRuntime ? m_NextActionRuntime->ExpireActive() : 0;
}


size_t AI_AGENT_PANEL_MODEL::ExpireSuggestions( const AI_CONTEXT_VERSION& aCurrentVersion )
{
    return m_NextActionRuntime ? m_NextActionRuntime->ExpireStale( aCurrentVersion )
                               : 0;
}


size_t AI_AGENT_PANEL_MODEL::ExpireSuggestions(
        const AI_NEXT_ACTION_CONTEXT_VERSION& aCurrentVersion )
{
    return m_NextActionRuntime ? m_NextActionRuntime->ExpireStale( aCurrentVersion )
                               : 0;
}
