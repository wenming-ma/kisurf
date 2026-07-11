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


nlohmann::json jsonValueOrText( const wxString& aText )
{
    if( aText.IsEmpty() )
        return nlohmann::json();

    nlohmann::json value = nlohmann::json::parse( toUtf8String( aText ), nullptr,
                                                 false );

    return value.is_discarded() ? nlohmann::json( toUtf8String( aText ) )
                                : value;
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
        { "result", jsonValueOrText( aToolCall.m_ResultJson ) }
    };

    return wxS( "Tool result:\n" ) + fromUtf8String( payload.dump() );
}


wxString toolCallConversationText( const AI_TOOL_CALL_RECORD& aToolCall )
{
    nlohmann::json payload = {
        { "kind", "tool_call" },
        { "request_id", aToolCall.m_RequestId },
        { "tool_call_id", toUtf8String( aToolCall.m_ToolCallId ) },
        { "tool_name", toUtf8String( aToolCall.m_ToolName ) },
        { "arguments", jsonValueOrText( aToolCall.m_ArgumentsJson ) }
    };

    return wxS( "Tool call:\n" ) + fromUtf8String( payload.dump() );
}


wxString providerRoleForMessage( const wxString& aRole )
{
    if( aRole == wxS( "tool_call" ) || aRole == wxS( "tool_result" ) )
        return wxS( "assistant" );

    return aRole;
}


size_t messageOutputTokens( const AI_AGENT_MESSAGE& aMessage )
{
    return aMessage.m_Role == wxS( "assistant" )
                   ? aMessage.m_ModelOutputTokens
                   : 0;
}


size_t messagesOutputTokens( const std::vector<AI_AGENT_MESSAGE>& aMessages )
{
    size_t tokens = 0;

    for( const AI_AGENT_MESSAGE& message : aMessages )
        tokens += messageOutputTokens( message );

    return tokens;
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


size_t AI_AGENT_SESSION_RUNTIME::ModelOutputTokens() const
{
    return messagesOutputTokens( m_Messages );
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
                { "text", toUtf8String( message.m_Text ) },
                { "model_output_tokens", message.m_ModelOutputTokens } } );
    }

    const wxString summaryText = TranscriptSummary( aMessages );

    nlohmann::json payload = {
        { "schema", { { "name", "kisurf.ai.chat_transcript" },
                      { "version", 1 } } },
        { "conversation_id", aConversationId },
        { "message_count", aMessages.size() },
        { "model_output_tokens", messagesOutputTokens( aMessages ) },
        { "summary", toUtf8String( summaryText ) },
        { "messages", std::move( messages ) } };

    nlohmann::json metadata = {
        { "conversation_id", aConversationId },
        { "message_count", aMessages.size() },
        { "model_output_tokens", messagesOutputTokens( aMessages ) },
        { "summary_chars", summaryText.length() } };

    AI_CHAT_TRANSCRIPT_ARCHIVE archive;
    archive.m_ConversationId = aConversationId;
    archive.m_MessageCount = aMessages.size();
    archive.m_Summary = summaryText;
    archive.m_PayloadJson = fromUtf8String( payload.dump() );
    archive.m_MetadataJson = fromUtf8String( metadata.dump() );
    return archive;
}


void AI_AGENT_SESSION_RUNTIME::SetModelContextLengthTokens( size_t aContextLengthTokens )
{
    m_ContextLengthTokens = aContextLengthTokens;
}


size_t AI_AGENT_SESSION_RUNTIME::EffectiveContextLengthTokens() const
{
    return m_ContextLengthTokens > 0 ? m_ContextLengthTokens
                                     : DEFAULT_CONTEXT_LENGTH_TOKENS;
}


size_t AI_AGENT_SESSION_RUNTIME::ContextOutputTokenLimit() const
{
    return std::max<size_t>( 1, ( EffectiveContextLengthTokens() * 8 ) / 10 );
}


bool AI_AGENT_SESSION_RUNTIME::ShouldCompactMessages() const
{
    return ModelOutputTokens() >= ContextOutputTokenLimit();
}


AI_PROVIDER_INPUT_BLOCK AI_AGENT_SESSION_RUNTIME::BuildRecentTurnsBlock(
        size_t aOutputTokenLimit ) const
{
    return BuildRecentTurnsBlock( m_Messages, aOutputTokenLimit );
}


std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>
AI_AGENT_SESSION_RUNTIME::BuildProviderConversationMessages(
        size_t aOutputTokenLimit ) const
{
    return BuildProviderConversationMessages( m_Messages, aOutputTokenLimit );
}


std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>
AI_AGENT_SESSION_RUNTIME::BuildProviderConversationMessages(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        size_t aOutputTokenLimit )
{
    size_t projectedOutputTokens = 0;
    std::vector<size_t> includedMessageIndexes;

    for( size_t offset = 0; offset < aMessages.size(); ++offset )
    {
        const size_t            index = aMessages.size() - 1 - offset;
        const AI_AGENT_MESSAGE& message = aMessages[index];
        const size_t entryTokens = messageOutputTokens( message );

        if( entryTokens > 0
            && projectedOutputTokens + entryTokens > aOutputTokenLimit )
        {
            break;
        }

        includedMessageIndexes.push_back( index );
        projectedOutputTokens += entryTokens;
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
        size_t aOutputTokenLimit,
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
        { "model_output_tokens", messagesOutputTokens( aMessages ) },
        { "context_output_token_limit", aOutputTokenLimit },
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
        size_t aOutputTokenLimit )
{
    AI_PROVIDER_INPUT_BLOCK block;

    if( aMessages.empty() )
        return block;

    const wxString header = wxS( "Previous chat turns (current chat only):" );
    size_t         originalChars = 0;
    size_t         sentMessageChars = 0;
    size_t         projectedOutputTokens = 0;
    size_t         omittedMessageCount = 0;
    std::vector<size_t> includedMessageIndexes;

    for( const AI_AGENT_MESSAGE& message : aMessages )
        originalChars += message.m_Text.length();

    for( size_t offset = 0; offset < aMessages.size(); ++offset )
    {
        const size_t            index = aMessages.size() - 1 - offset;
        const AI_AGENT_MESSAGE& message = aMessages[index];
        const size_t entryTokens = messageOutputTokens( message );

        if( entryTokens > 0
            && projectedOutputTokens + entryTokens > aOutputTokenLimit )
        {
            break;
        }

        includedMessageIndexes.push_back( index );
        projectedOutputTokens += entryTokens;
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
        { "model_output_tokens", messagesOutputTokens( aMessages ) },
        { "sent_model_output_tokens", projectedOutputTokens },
        { "context_output_token_limit", aOutputTokenLimit },
        { "compression_policy",
          "recent_complete_messages_at_model_output_token_threshold" }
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

    m_Messages.push_back( { wxS( "user" ), aText, 0 } );
    return true;
}


void AI_AGENT_SESSION_RUNTIME::RecordAssistantMessage( const wxString& aText,
                                                        size_t aOutputTokens )
{
    const size_t outputTokens = aOutputTokens > 0 ? aOutputTokens
                                                  : AiEstimateTextTokens( aText );
    m_Messages.push_back( { wxS( "assistant" ), aText, outputTokens } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolCallMessages(
        const AI_TOOL_CALL_RECORD& aToolCall )
{
    m_Messages.push_back(
            { wxS( "tool_call" ), toolCallConversationText( aToolCall ), 0 } );
    m_Messages.push_back(
            { wxS( "tool_result" ), toolResultConversationText( aToolCall ), 0 } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolCallMessages(
        const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
        RecordToolCallMessages( toolCall );
}


void AI_AGENT_SESSION_RUNTIME::StartNewConversation( uint64_t aConversationId )
{
    SetActiveConversationId( aConversationId );
    m_Messages.clear();
}
