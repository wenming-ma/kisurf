#include <kisurf/ai/ai_agent_session_runtime.h>

#include <nlohmann/json.hpp>

#include <algorithm>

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


wxString boundedTextPreview( const wxString& aText )
{
    constexpr size_t MAX_TEXT_PREVIEW_CHARS = 768;

    if( aText.length() <= MAX_TEXT_PREVIEW_CHARS )
        return aText;

    return aText.Left( MAX_TEXT_PREVIEW_CHARS )
           + wxS( "...[truncated]" );
}


nlohmann::json boundedJsonValue( const nlohmann::json& aValue,
                                 size_t aDepth = 0 )
{
    if( aDepth >= 3 )
        return nlohmann::json();

    if( aValue.is_null() || aValue.is_boolean() || aValue.is_number() )
        return aValue;

    if( aValue.is_string() )
    {
        std::string value = aValue.get<std::string>();

        if( value.size() > 240 )
            value = value.substr( 0, 240 ) + "...";

        return value;
    }

    if( aValue.is_array() )
    {
        nlohmann::json array = nlohmann::json::array();
        const size_t    limit = std::min<size_t>( aValue.size(), 8 );

        for( size_t ii = 0; ii < limit; ++ii )
        {
            nlohmann::json child = boundedJsonValue( aValue[ii], aDepth + 1 );

            if( !child.is_discarded() && !child.is_null() )
                array.push_back( std::move( child ) );
        }

        if( aValue.size() > limit )
            array.push_back( { { "omitted_count", aValue.size() - limit } } );

        return array;
    }

    if( aValue.is_object() )
    {
        nlohmann::json object = nlohmann::json::object();
        size_t         copied = 0;

        for( const auto& [key, value] : aValue.items() )
        {
            if( copied >= 16 )
            {
                object["_omitted_fields"] = aValue.size() - copied;
                break;
            }

            nlohmann::json child = boundedJsonValue( value, aDepth + 1 );

            if( !child.is_discarded() && !child.is_null() )
            {
                object[key] = std::move( child );
                ++copied;
            }
        }

        return object;
    }

    return nlohmann::json();
}


void copyEnvelopeField( nlohmann::json& aSummary,
                        const nlohmann::json& aSource,
                        const char* aField )
{
    if( !aSource.is_object() || !aSource.contains( aField ) )
        return;

    nlohmann::json value = boundedJsonValue( aSource[aField] );

    if( !value.is_discarded() && !value.is_null() )
        aSummary[aField] = std::move( value );
}


nlohmann::json toolResultEnvelopeSummary( const wxString& aRaw )
{
    nlohmann::json root = nlohmann::json::parse( toUtf8String( aRaw ), nullptr,
                                                 false );

    if( root.is_discarded() || !root.is_object() )
        return nlohmann::json();

    nlohmann::json summary = nlohmann::json::object();

    for( const char* field :
         { "status", "execution_id", "attempt_id", "effect", "error_code",
           "message", "details", "diagnostics", "blocking_state",
           "state_changed", "board_changed" } )
    {
        copyEnvelopeField( summary, root, field );
    }

    if( summary.empty() )
        return nlohmann::json();

    return summary;
}


wxString toolResultConversationText( const AI_TOOL_CALL_RECORD& aToolCall )
{
    nlohmann::json payload = {
        { "kind", "tool_result" },
        { "request_id", aToolCall.m_RequestId },
        { "tool_call_id", toUtf8String( aToolCall.m_ToolCallId ) },
        { "tool_name", toUtf8String( aToolCall.m_ToolName ) },
        { "allowed", aToolCall.m_Allowed },
        { "executed", aToolCall.m_Executed },
        { "error_code", toUtf8String( aToolCall.m_ErrorCode ) },
        { "message", toUtf8String( aToolCall.m_Message ) },
        { "arguments_chars", aToolCall.m_ArgumentsJson.length() },
        { "arguments_preview",
          toUtf8String( boundedTextPreview( aToolCall.m_ArgumentsJson ) ) },
        { "result_chars", aToolCall.m_ResultJson.length() },
        { "result_preview",
          toUtf8String( boundedTextPreview( aToolCall.m_ResultJson ) ) }
    };

    nlohmann::json resultSummary =
            toolResultEnvelopeSummary( aToolCall.m_ResultJson );

    if( resultSummary.is_object() && !resultSummary.empty() )
        payload["result_summary"] = std::move( resultSummary );

    return wxS( "Tool result:\n" ) + fromUtf8String( payload.dump() );
}


wxString providerRoleForMessage( const wxString& aRole )
{
    if( aRole == wxS( "tool_result" ) )
        return wxS( "assistant" );

    return aRole;
}


size_t recentTurnsTextBudget( size_t aMaxProviderInputChars )
{
    constexpr size_t MIN_RECENT_TURNS_TEXT_BUDGET = 16000;
    constexpr size_t FIXED_CONTEXT_RESERVE_CHARS = 8000;

    if( aMaxProviderInputChars == 0 )
        return 0;

    if( aMaxProviderInputChars <= FIXED_CONTEXT_RESERVE_CHARS )
        return aMaxProviderInputChars;

    const size_t reserveAdjusted =
            aMaxProviderInputChars - FIXED_CONTEXT_RESERVE_CHARS;

    if( aMaxProviderInputChars
        <= FIXED_CONTEXT_RESERVE_CHARS + MIN_RECENT_TURNS_TEXT_BUDGET )
    {
        return reserveAdjusted;
    }

    return std::max( MIN_RECENT_TURNS_TEXT_BUDGET, reserveAdjusted );
}
}

void AI_AGENT_SESSION_RUNTIME::SetActiveConversationId( uint64_t aConversationId )
{
    m_ActiveConversationId = aConversationId == 0 ? 1 : aConversationId;
}


size_t AI_AGENT_SESSION_RUNTIME::MessageTextChars() const
{
    size_t chars = 0;

    for( const AI_AGENT_MESSAGE& message : m_Messages )
        chars += message.m_Text.length();

    return chars;
}


wxString AI_AGENT_SESSION_RUNTIME::TranscriptSummary() const
{
    return TranscriptSummary( m_Messages );
}


AI_CHAT_TRANSCRIPT_ARCHIVE AI_AGENT_SESSION_RUNTIME::BuildTranscriptArchive() const
{
    return BuildTranscriptArchive( m_Messages, m_ActiveConversationId );
}


wxString AI_AGENT_SESSION_RUNTIME::TranscriptSummary(
        const std::vector<AI_AGENT_MESSAGE>& aMessages )
{
    for( const AI_AGENT_MESSAGE& message : aMessages )
    {
        if( message.m_Role == wxS( "user" ) && !message.m_Text.IsEmpty() )
            return message.m_Text.Left( 160 );
    }

    return wxS( "Archived chat transcript." );
}


AI_CHAT_TRANSCRIPT_ARCHIVE AI_AGENT_SESSION_RUNTIME::BuildTranscriptArchive(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        uint64_t aConversationId )
{
    nlohmann::json messages = nlohmann::json::array();

    for( const AI_AGENT_MESSAGE& message : aMessages )
    {
        messages.push_back( {
                { "role", toUtf8String( message.m_Role ) },
                { "text", toUtf8String( message.m_Text ) } } );
    }

    const wxString summaryText = TranscriptSummary( aMessages );

    nlohmann::json payload = {
        { "schema", { { "name", "kisurf.ai.chat_transcript" },
                      { "version", 1 } } },
        { "conversation_id", aConversationId },
        { "message_count", aMessages.size() },
        { "summary", toUtf8String( summaryText ) },
        { "messages", std::move( messages ) } };

    nlohmann::json metadata = {
        { "conversation_id", aConversationId },
        { "message_count", aMessages.size() },
        { "summary_chars", summaryText.length() } };

    AI_CHAT_TRANSCRIPT_ARCHIVE archive;
    archive.m_ConversationId = aConversationId;
    archive.m_MessageCount = aMessages.size();
    archive.m_Summary = summaryText;
    archive.m_PayloadJson = fromUtf8String( payload.dump() );
    archive.m_MetadataJson = fromUtf8String( metadata.dump() );
    return archive;
}


void AI_AGENT_SESSION_RUNTIME::SetModelContextLengthChars( size_t aContextLengthChars )
{
    m_ContextLengthChars = aContextLengthChars;
}


size_t AI_AGENT_SESSION_RUNTIME::EffectiveContextLengthChars() const
{
    return m_ContextLengthChars > 0 ? m_ContextLengthChars
                                    : DEFAULT_CONTEXT_LENGTH_CHARS;
}


size_t AI_AGENT_SESSION_RUNTIME::ProviderInputBudgetChars() const
{
    return std::max<size_t>( 1, ( EffectiveContextLengthChars() * 8 ) / 10 );
}


bool AI_AGENT_SESSION_RUNTIME::ShouldCompactMessages() const
{
    return MessageTextChars() >= ProviderInputBudgetChars();
}


AI_PROVIDER_INPUT_BLOCK AI_AGENT_SESSION_RUNTIME::BuildRecentTurnsBlock(
        size_t aMaxProviderInputChars ) const
{
    return BuildRecentTurnsBlock( m_Messages, aMaxProviderInputChars );
}


std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>
AI_AGENT_SESSION_RUNTIME::BuildProviderConversationMessages(
        size_t aMaxProviderInputChars ) const
{
    return BuildProviderConversationMessages( m_Messages, aMaxProviderInputChars );
}


std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>
AI_AGENT_SESSION_RUNTIME::BuildProviderConversationMessages(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        size_t aMaxProviderInputChars )
{
    const size_t textBudget = recentTurnsTextBudget( aMaxProviderInputChars );

    size_t projectedChars = 0;
    std::vector<size_t> includedMessageIndexes;

    for( size_t offset = 0; offset < aMessages.size(); ++offset )
    {
        const size_t            index = aMessages.size() - 1 - offset;
        const AI_AGENT_MESSAGE& message = aMessages[index];
        const size_t            entryChars =
                message.m_Role.length() + message.m_Text.length();

        if( projectedChars + entryChars > textBudget )
            break;

        includedMessageIndexes.push_back( index );
        projectedChars += entryChars;
    }

    std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> messages;
    messages.reserve( includedMessageIndexes.size() );

    for( auto it = includedMessageIndexes.rbegin();
         it != includedMessageIndexes.rend(); ++it )
    {
        const AI_AGENT_MESSAGE& message = aMessages[*it];
        messages.push_back( { providerRoleForMessage( message.m_Role ),
                              message.m_Text } );
    }

    return messages;
}


AI_PROVIDER_INPUT_BLOCK AI_AGENT_SESSION_RUNTIME::BuildCompactionNoticeBlock(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        const std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>& aProjectedMessages,
        size_t aMaxProviderInputChars,
        const wxString& aContextLabel,
        const wxString& aBlockNamespace )
{
    AI_PROVIDER_INPUT_BLOCK block;

    if( aMessages.empty() || aProjectedMessages.size() >= aMessages.size() )
        return block;

    size_t originalChars = 0;
    size_t sentMessageChars = 0;

    for( const AI_AGENT_MESSAGE& message : aMessages )
        originalChars += message.m_Text.length();

    for( const AI_PROVIDER_CONVERSATION_MESSAGE& message : aProjectedMessages )
        sentMessageChars += message.m_Content.length();

    const size_t omittedMessageCount =
            aMessages.size() - aProjectedMessages.size();
    const wxString summary = TranscriptSummary( aMessages );

    wxString text;
    text << aContextLabel
         << wxS( " context compaction notice: older " )
         << aContextLabel.Lower()
         << wxS( " messages were omitted "
                 "because the active context reached the provider input budget. "
                 "Recent complete messages are still provided as role messages." );
    text << wxS( "\nConversation summary: " ) << summary;
    text << wxS( "\nOmitted message count: " )
         << static_cast<unsigned long long>( omittedMessageCount );

    nlohmann::json metadata = {
        { "message_count", aMessages.size() },
        { "sent_message_count", aProjectedMessages.size() },
        { "omitted_message_count", omittedMessageCount },
        { "original_message_chars", originalChars },
        { "sent_message_chars", sentMessageChars },
        { "max_provider_input_chars", aMaxProviderInputChars },
        { "max_projected_chars",
          recentTurnsTextBudget( aMaxProviderInputChars ) },
        { "summary", toUtf8String( summary ) },
        { "context_label", toUtf8String( aContextLabel ) },
        { "block_namespace", toUtf8String( aBlockNamespace ) },
        { "compression_policy", "message_list_budget_notice" }
    };

    block.m_Id = aBlockNamespace + wxS( ".context_compaction" );
    block.m_Kind = aBlockNamespace + wxS( "_context_compaction" );
    block.m_Source = aBlockNamespace + wxS( "_session" );
    block.m_Text = text;
    block.m_OriginalChars = originalChars;
    block.m_SentChars = text.length();
    block.m_MetadataJson = fromUtf8String( metadata.dump() );
    return block;
}


AI_PROVIDER_INPUT_BLOCK AI_AGENT_SESSION_RUNTIME::BuildRecentTurnsBlock(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        size_t aMaxProviderInputChars )
{
    const size_t textBudget = recentTurnsTextBudget( aMaxProviderInputChars );

    AI_PROVIDER_INPUT_BLOCK block;

    if( aMessages.empty() )
        return block;

    const wxString header = wxS( "Previous chat turns (current chat only):" );
    size_t         originalChars = 0;
    size_t         sentMessageChars = 0;
    size_t         projectedChars = header.length();
    size_t         omittedMessageCount = 0;
    std::vector<size_t> includedMessageIndexes;

    for( const AI_AGENT_MESSAGE& message : aMessages )
        originalChars += message.m_Text.length();

    for( size_t offset = 0; offset < aMessages.size(); ++offset )
    {
        const size_t            index = aMessages.size() - 1 - offset;
        const AI_AGENT_MESSAGE& message = aMessages[index];
        const size_t            entryChars =
                1 + message.m_Role.length() + 2 + message.m_Text.length();

        if( projectedChars + entryChars > textBudget )
            break;

        includedMessageIndexes.push_back( index );
        projectedChars += entryChars;
        sentMessageChars += message.m_Text.length();
    }

    omittedMessageCount = aMessages.size() - includedMessageIndexes.size();

    wxString text;
    text << header;

    if( omittedMessageCount > 0 )
    {
        text << wxS( "\n[omitted chat messages due to context budget: " )
             << static_cast<unsigned long long>( omittedMessageCount )
             << wxS( "]" );
    }

    for( auto it = includedMessageIndexes.rbegin();
         it != includedMessageIndexes.rend(); ++it )
    {
        const AI_AGENT_MESSAGE& message = aMessages[*it];
        text << wxS( "\n" ) << message.m_Role << wxS( ": " )
             << message.m_Text;
    }

    nlohmann::json metadata = {
        { "message_count", aMessages.size() },
        { "sent_message_count", includedMessageIndexes.size() },
        { "older_message_count", omittedMessageCount },
        { "omitted_message_count", omittedMessageCount },
        { "truncated_chat_turn_count", 0 },
        { "original_message_chars", originalChars },
        { "sent_message_chars", sentMessageChars },
        { "max_projected_chars", textBudget },
        { "max_provider_input_chars", aMaxProviderInputChars },
        { "compression_policy",
          "recent_complete_messages_at_model_context_threshold" }
    };

    block.m_Id = wxS( "chat.recent_turns" );
    block.m_Kind = wxS( "chat_recent_turns" );
    block.m_Source = wxS( "chat_session" );
    block.m_Text = text;
    block.m_OriginalChars = originalChars;
    block.m_SentChars = text.length();
    block.m_MetadataJson = fromUtf8String( metadata.dump() );
    return block;
}


bool AI_AGENT_SESSION_RUNTIME::LastMessageIs( const wxString& aRole,
                                              const wxString& aText ) const
{
    if( m_Messages.empty() )
        return false;

    const AI_AGENT_MESSAGE& last = m_Messages.back();
    return last.m_Role == aRole && last.m_Text == aText;
}


bool AI_AGENT_SESSION_RUNTIME::RecordUserMessage( const wxString& aText )
{
    if( LastMessageIs( wxS( "user" ), aText ) )
        return false;

    m_Messages.push_back( { wxS( "user" ), aText } );
    return true;
}


void AI_AGENT_SESSION_RUNTIME::RecordAssistantMessage( const wxString& aText )
{
    m_Messages.push_back( { wxS( "assistant" ), aText } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolResultMessage(
        const AI_TOOL_CALL_RECORD& aToolCall )
{
    m_Messages.push_back(
            { wxS( "tool_result" ), toolResultConversationText( aToolCall ) } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolResultMessages(
        const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
        RecordToolResultMessage( toolCall );
}


void AI_AGENT_SESSION_RUNTIME::StartNewConversation( uint64_t aConversationId )
{
    SetActiveConversationId( aConversationId );
    m_Messages.clear();
}
