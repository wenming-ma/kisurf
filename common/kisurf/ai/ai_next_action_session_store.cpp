#include <kisurf/ai/ai_next_action_session_store.h>

#include <nlohmann/json.hpp>

#include <optional>
#include <utility>

#include <wx/ffile.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/stdpaths.h>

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


nlohmann::json parseJsonOrString( const wxString& aText )
{
    if( aText.IsEmpty() )
        return nlohmann::json::object();

    nlohmann::json parsed =
            nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( parsed.is_discarded() )
        return toUtf8String( aText );

    return parsed;
}


nlohmann::json stepToJson( const AI_NEXT_ACTION_SESSION_STEP_RECORD& aStep )
{
    nlohmann::json attemptIds = nlohmann::json::array();

    for( uint64_t attemptId : aStep.m_AttemptIds )
        attemptIds.push_back( attemptId );

    return {
        { "step_id", aStep.m_StepId },
        { "status", toUtf8String( aStep.m_Status ) },
        { "suggestion_stream_id", toUtf8String( aStep.m_SuggestionStreamId ) },
        { "observation_packet_id", aStep.m_ObservationPacketId },
        { "published_suggestion_id", aStep.m_PublishedSuggestionId },
        { "attempt_ids", std::move( attemptIds ) },
        { "semantic_event", parseJsonOrString( aStep.m_SemanticEventJson ) },
        { "observation_packet", parseJsonOrString( aStep.m_ObservationPacketJson ) },
        { "llm_decision", parseJsonOrString( aStep.m_LlmDecisionJson ) },
        { "llm_decision_tool_results",
          parseJsonOrString( aStep.m_LlmDecisionToolResultsJson ) },
        { "review_decision", parseJsonOrString( aStep.m_ReviewDecisionJson ) },
        { "review_tool_results",
          parseJsonOrString( aStep.m_ReviewToolResultsJson ) }
    };
}


AI_NEXT_ACTION_SESSION_STEP_RECORD stepFromJson( const nlohmann::json& aStep )
{
    AI_NEXT_ACTION_SESSION_STEP_RECORD record;

    if( !aStep.is_object() )
        return record;

    record.m_StepId = aStep.value( "step_id", 0ull );
    record.m_Status =
            fromUtf8String( aStep.value( "status", std::string() ) );
    record.m_SuggestionStreamId =
            fromUtf8String( aStep.value( "suggestion_stream_id", std::string() ) );
    record.m_ObservationPacketId =
            aStep.value( "observation_packet_id", 0ull );
    record.m_PublishedSuggestionId =
            aStep.value( "published_suggestion_id", 0ull );

    if( aStep.contains( "attempt_ids" ) && aStep["attempt_ids"].is_array() )
    {
        for( const nlohmann::json& attemptId : aStep["attempt_ids"] )
        {
            if( attemptId.is_number_unsigned() )
                record.m_AttemptIds.push_back( attemptId.get<uint64_t>() );
        }
    }

    auto jsonFieldToText =
            []( const nlohmann::json& aObject, const char* aKey ) -> wxString
            {
                if( !aObject.contains( aKey ) )
                    return wxString();

                if( aObject[aKey].is_string() )
                    return fromUtf8String( aObject[aKey].get<std::string>() );

                return fromUtf8String( aObject[aKey].dump() );
            };

    record.m_SemanticEventJson = jsonFieldToText( aStep, "semantic_event" );
    record.m_ObservationPacketJson = jsonFieldToText( aStep, "observation_packet" );
    record.m_LlmDecisionJson = jsonFieldToText( aStep, "llm_decision" );
    record.m_LlmDecisionToolResultsJson =
            jsonFieldToText( aStep, "llm_decision_tool_results" );
    record.m_ReviewDecisionJson = jsonFieldToText( aStep, "review_decision" );
    record.m_ReviewToolResultsJson = jsonFieldToText( aStep, "review_tool_results" );
    return record;
}


AI_TOOL_CALL_RECORD toolCallFromJson( const nlohmann::json& aToolCall )
{
    AI_TOOL_CALL_RECORD record;

    if( !aToolCall.is_object() )
        return record;

    record.m_RequestId = aToolCall.value( "request_id", 0ull );
    record.m_ToolCallId = fromUtf8String( aToolCall.value( "tool_call_id", std::string() ) );
    record.m_ToolName = fromUtf8String( aToolCall.value( "tool_name", std::string() ) );
    record.m_ArgumentsJson = fromUtf8String( aToolCall.value( "arguments_json", std::string() ) );
    record.m_ResultJson = fromUtf8String( aToolCall.value( "result_json", std::string() ) );
    record.m_Allowed = aToolCall.value( "allowed", false );
    record.m_Executed = aToolCall.value( "executed", false );
    record.m_ErrorCode = fromUtf8String( aToolCall.value( "error_code", std::string() ) );
    record.m_Message = fromUtf8String( aToolCall.value( "message", std::string() ) );
    return record;
}


nlohmann::json toolCallToJson( const AI_TOOL_CALL_RECORD& aToolCall )
{
    return { { "request_id", aToolCall.m_RequestId },
             { "tool_call_id", toUtf8String( aToolCall.m_ToolCallId ) },
             { "tool_name", toUtf8String( aToolCall.m_ToolName ) },
             { "arguments_json", toUtf8String( aToolCall.m_ArgumentsJson ) },
             { "result_json", toUtf8String( aToolCall.m_ResultJson ) },
             { "allowed", aToolCall.m_Allowed },
             { "executed", aToolCall.m_Executed },
             { "error_code", toUtf8String( aToolCall.m_ErrorCode ) },
             { "message", toUtf8String( aToolCall.m_Message ) } };
}


nlohmann::json messageToJson( const AI_AGENT_MESSAGE& aMessage )
{
    nlohmann::json toolCalls = nlohmann::json::array();

    for( const AI_TOOL_CALL_RECORD& toolCall : aMessage.m_ToolCalls )
        toolCalls.push_back( toolCallToJson( toolCall ) );

    nlohmann::json result = { { "role", toUtf8String( aMessage.m_Role ) },
             { "text", toUtf8String( aMessage.m_Text ) },
             { "model_output_tokens", aMessage.m_ModelOutputTokens },
                              { "tool_calls", std::move( toolCalls ) } };

    if( aMessage.m_ToolResult )
        result["tool_result"] = toolCallToJson( *aMessage.m_ToolResult );

    return result;
}


std::optional<AI_AGENT_MESSAGE> messageFromJson( const nlohmann::json& aMessage )
{
    if( !aMessage.is_object() || !aMessage.contains( "role" )
        || !aMessage["role"].is_string() )
    {
        return std::nullopt;
    }

    AI_AGENT_MESSAGE message;
    message.m_Role = fromUtf8String( aMessage["role"].get<std::string>() );
    message.m_Text = fromUtf8String( aMessage.value( "text", std::string() ) );
    message.m_ModelOutputTokens = aMessage.value( "model_output_tokens", 0ull );

    if( aMessage.contains( "tool_calls" ) && aMessage["tool_calls"].is_array() )
    {
        for( const nlohmann::json& toolCall : aMessage["tool_calls"] )
    message.m_ToolCalls.push_back( toolCallFromJson( toolCall ) );
    }

    if( aMessage.contains( "tool_result" ) && aMessage["tool_result"].is_object() )
        message.m_ToolResult = toolCallFromJson( aMessage["tool_result"] );
    return message;
}
}


AI_NEXT_ACTION_SESSION_STORE::AI_NEXT_ACTION_SESSION_STORE() :
        AI_NEXT_ACTION_SESSION_STORE( DefaultDirectory() )
{
}


AI_NEXT_ACTION_SESSION_STORE::AI_NEXT_ACTION_SESSION_STORE( wxString aDirectory ) :
        m_Directory( std::move( aDirectory ) )
{
}


wxString AI_NEXT_ACTION_SESSION_STORE::DefaultDirectory()
{
    wxString base = wxStandardPaths::Get().GetUserLocalDataDir();

    if( base.IsEmpty() )
        base = wxStandardPaths::Get().GetUserDataDir();

    if( base.IsEmpty() )
        base = wxStandardPaths::Get().GetTempDir();

    wxFileName path;
    path.AssignDir( base );
    path.AppendDir( wxS( "ai" ) );
    path.AppendDir( wxS( "next_action_sessions" ) );
    return path.GetFullPath();
}


wxString AI_NEXT_ACTION_SESSION_STORE::SessionPath(
        uint64_t aConversationId ) const
{
    wxFileName path;
    path.AssignDir( m_Directory );
    path.SetFullName( wxString::Format(
            wxS( "next_action_session_%llu.json" ),
            static_cast<unsigned long long>( aConversationId ) ) );
    return path.GetFullPath();
}


bool AI_NEXT_ACTION_SESSION_STORE::WriteSession(
        const AI_NEXT_ACTION_SESSION_RECORD& aRecord,
        wxString& aError ) const
{
    if( aRecord.m_ConversationId == 0 )
    {
        aError = wxS( "Next Action session conversation id must be non-zero." );
        return false;
    }

    wxFileName directory;
    directory.AssignDir( m_Directory );

    if( !directory.DirExists()
        && !directory.Mkdir( wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
    {
        aError = wxString::Format(
                wxS( "Unable to create Next Action session directory: %s" ),
                m_Directory );
        return false;
    }

    nlohmann::json steps = nlohmann::json::array();
    nlohmann::json messages = nlohmann::json::array();

    for( const AI_NEXT_ACTION_SESSION_STEP_RECORD& step : aRecord.m_Steps )
        steps.push_back( stepToJson( step ) );

    for( const AI_AGENT_MESSAGE& message : aRecord.m_Messages )
        messages.push_back( messageToJson( message ) );

    nlohmann::json payload = {
        { "schema",
          { { "name", "kisurf.ai.next_action_session" },
            { "version", 4 } } },
        { "conversation_id", aRecord.m_ConversationId },
        { "session_type", toUtf8String( aRecord.m_SessionType ) },
        { "project_id", toUtf8String( aRecord.m_ProjectId ) },
        { "document_id", toUtf8String( aRecord.m_DocumentId ) },
        { "context_key", toUtf8String( aRecord.m_ContextKey ) },
        { "message_count", aRecord.m_Messages.size() },
        { "messages", std::move( messages ) },
        { "step_count", aRecord.m_Steps.size() },
        { "steps", std::move( steps ) }
    };

    const wxString path = SessionPath( aRecord.m_ConversationId );
    wxFFile       file( path, wxS( "wb" ) );

    if( !file.IsOpened() )
    {
        aError = wxString::Format(
                wxS( "Unable to open Next Action session file: %s" ), path );
        return false;
    }

    file.Write( fromUtf8String( payload.dump( 2 ) ), wxConvUTF8 );
    file.Close();

    aError.clear();
    return true;
}


AI_NEXT_ACTION_SESSION_RECORD AI_NEXT_ACTION_SESSION_STORE::LoadSession(
        uint64_t aConversationId, wxString& aError ) const
{
    AI_NEXT_ACTION_SESSION_RECORD record;
    const wxString                path = SessionPath( aConversationId );

    if( !wxFileExists( path ) )
    {
        aError = wxString::Format(
                wxS( "Next Action session file does not exist: %s" ), path );
        return record;
    }

    wxFFile file( path, wxS( "rb" ) );

    if( !file.IsOpened() )
    {
        aError = wxString::Format(
                wxS( "Unable to open Next Action session file: %s" ), path );
        return record;
    }

    wxString content;

    if( !file.ReadAll( &content, wxConvUTF8 ) )
    {
        aError = wxString::Format(
                wxS( "Unable to read Next Action session file: %s" ), path );
        return record;
    }

    nlohmann::json payload =
            nlohmann::json::parse( toUtf8String( content ), nullptr, false );

    if( payload.is_discarded() || !payload.is_object() )
    {
        aError = wxString::Format(
                wxS( "Invalid Next Action session JSON: %s" ), path );
        return record;
    }

    if( !payload.contains( "schema" ) || !payload["schema"].is_object()
        || payload["schema"].value( "name", std::string() )
                   != "kisurf.ai.next_action_session"
        || payload["schema"].value( "version", 0 ) != 4
        || !payload.contains( "messages" )
        || !payload["messages"].is_array() )
    {
        aError = wxString::Format(
                wxS( "Unsupported Next Action session schema: %s" ), path );
        return record;
    }

    record.m_ConversationId = payload.value( "conversation_id", 0ull );
    record.m_SessionType =
            fromUtf8String( payload.value( "session_type", std::string() ) );
    record.m_ProjectId =
            fromUtf8String( payload.value( "project_id", std::string() ) );
    record.m_DocumentId =
            fromUtf8String( payload.value( "document_id", std::string() ) );
    record.m_ContextKey =
            fromUtf8String( payload.value( "context_key", std::string() ) );

    for( const nlohmann::json& messageJson : payload["messages"] )
    {
        std::optional<AI_AGENT_MESSAGE> message = messageFromJson( messageJson );

        if( !message )
        {
            aError = wxString::Format(
                    wxS( "Invalid Next Action session message: %s" ), path );
            return AI_NEXT_ACTION_SESSION_RECORD();
        }

        record.m_Messages.push_back( std::move( *message ) );
    }

    if( payload.contains( "steps" ) && payload["steps"].is_array() )
    {
        for( const nlohmann::json& step : payload["steps"] )
            record.m_Steps.push_back( stepFromJson( step ) );
    }

    aError.clear();
    return record;
}
