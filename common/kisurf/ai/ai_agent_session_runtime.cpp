#include <kisurf/ai/ai_agent_session_runtime.h>

#include <kisurf/ai/ai_provider_input_compiler.h>
#include <kisurf/ai/ai_tool_execution.h>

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


size_t messageOutputTokens( const AI_AGENT_MESSAGE& aMessage )
{
    return aMessage.m_Role == wxS( "assistant" ) || aMessage.m_Role == wxS( "runtime" )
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


size_t firstRetainedMessage( const std::vector<AI_AGENT_MESSAGE>& aMessages, size_t aBudget )
{
    size_t index = aMessages.size();
    while( index )
    {
        const size_t tokens = messageOutputTokens( aMessages[index - 1] );
        if( tokens > aBudget )
            break;

        aBudget -= tokens;
        --index;
    }
    return index;
}


nlohmann::json transcriptToolCallJson( const AI_TOOL_CALL_RECORD& aToolCall )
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


nlohmann::json transcriptMessageJson( const AI_AGENT_MESSAGE& aMessage )
{
    nlohmann::json toolCalls = nlohmann::json::array();

    for( const AI_TOOL_CALL_RECORD& toolCall : aMessage.m_ToolCalls )
        toolCalls.push_back( transcriptToolCallJson( toolCall ) );

    nlohmann::json result = { { "role", toUtf8String( aMessage.m_Role ) },
                              { "text", toUtf8String( aMessage.m_Text ) },
                              { "model_output_tokens", aMessage.m_ModelOutputTokens },
                              { "tool_calls", std::move( toolCalls ) } };

    if( aMessage.m_ToolResult )
        result["tool_result"] = transcriptToolCallJson( *aMessage.m_ToolResult );

    return result;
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
        messages.push_back( transcriptMessageJson( message ) );

    const wxString summaryText = TranscriptSummary( aMessages );

    nlohmann::json payload = {
        { "schema", { { "name", "kisurf.ai.chat_transcript" },
                      { "version", 2 } } },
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


size_t AI_AGENT_SESSION_RUNTIME::EffectiveContextLengthTokens() const
{
    return m_Window.Tokens();
}


size_t AI_AGENT_SESSION_RUNTIME::ContextOutputTokenLimit() const
{
    return AI_PROVIDER_SETTINGS::OutputTokenLimitForContextLength( EffectiveContextLengthTokens() );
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


std::vector<AI_MODEL_MESSAGE> AI_AGENT_SESSION_RUNTIME::BuildModelMessages(
        size_t aOutputTokenLimit ) const
{
    return BuildModelMessages( m_Messages, aOutputTokenLimit );
}


std::vector<AI_MODEL_MESSAGE>
AI_AGENT_SESSION_RUNTIME::BuildModelMessages(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        size_t aOutputTokenLimit )
{
    const size_t first = firstRetainedMessage( aMessages, aOutputTokenLimit );
    std::vector<AI_MODEL_MESSAGE> messages;
    messages.reserve( aMessages.size() - first );
    for( size_t i = first; i < aMessages.size(); ++i )
    {
        if( aMessages[i].m_Role != wxS( "runtime" ) )
            messages.push_back( aMessages[i] );
    }
    return messages;
}


wxString AI_AGENT_SESSION_RUNTIME::BuildHistorySummary(
        const std::vector<AI_AGENT_MESSAGE>& aMessages,
        size_t aOutputTokenLimit,
        const wxString& aContextLabel )
{

    const size_t omittedMessageCount = firstRetainedMessage( aMessages, aOutputTokenLimit );
    if( !omittedMessageCount )
        return wxString();

    wxString text;
    text << aContextLabel
         << wxS( " history summary: older " )
         << aContextLabel.Lower()
         << wxS( " messages were omitted "
                 "because the active context reached the provider input budget. "
                 "Recent complete messages are still provided as role messages." );
    // Keep the original request and recent evidence of each kind. A run of tool
    // calls should not displace the engineer's last correction or constraint.
    constexpr size_t maxEntriesPerRole = 4;
    constexpr size_t excerptChars = 384;
    size_t firstUser = 0;
    while( firstUser < omittedMessageCount && aMessages[firstUser].m_Role != wxS( "user" ) )
        ++firstUser;

    std::vector<wxString> recent;
    size_t userCount = 0, assistantCount = 0, toolCount = 0;
    for( size_t i = omittedMessageCount; i > 0; --i )
    {
        const AI_MODEL_MESSAGE& msg = aMessages[i - 1];
        if( msg.m_ToolResult )
        {
            if( toolCount < maxEntriesPerRole )
            {
                recent.push_back( AiSummarizeToolCallResult( *msg.m_ToolResult, excerptChars ) );
                ++toolCount;
            }
            continue;
        }

        const bool user = msg.m_Role == wxS( "user" );
        size_t& count = user ? userCount : assistantCount;
        if( ( !user && msg.m_Role != wxS( "assistant" ) ) || msg.m_Text.empty()
            || i - 1 == firstUser || count >= maxEntriesPerRole )
            continue;

        wxString excerpt = msg.m_Text.length() <= excerptChars ? msg.m_Text
                : msg.m_Text.Left( excerptChars / 2 ) + wxS( " ... " )
                  + msg.m_Text.Right( excerptChars / 2 );
        recent.push_back( msg.m_Role + wxS( ": " ) + excerpt );
        ++count;
    }

    if( firstUser < omittedMessageCount )
        text << wxS( "\nInitial request: " ) << aMessages[firstUser].m_Text.Left( excerptChars );

    for( auto it = recent.rbegin(); it != recent.rend(); ++it )
        text << wxS( "\n" ) << *it;
    text << wxS( "\nOmitted message count: " )
         << static_cast<unsigned long long>( omittedMessageCount );
    text << wxS( "\nModel output token threshold: " ) << static_cast<unsigned long long>( aOutputTokenLimit );
    return text;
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

    size_t modelVisibleCount = 0;
    for( const AI_AGENT_MESSAGE& message : aMessages )
    {
        if( message.m_Role != wxS( "runtime" ) )
        {
            ++modelVisibleCount;
            originalChars += message.m_Text.length();
        }
    }
    if( !modelVisibleCount )
        return block;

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

        projectedOutputTokens += entryTokens;
        if( message.m_Role == wxS( "runtime" ) )
            continue;
        includedMessageIndexes.push_back( index );
        sentMessageChars += message.m_Text.length();
    }

    omittedMessageCount = modelVisibleCount - includedMessageIndexes.size();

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
        { "message_count", modelVisibleCount },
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


void AI_AGENT_SESSION_RUNTIME::RecordProviderReply( const AI_PROVIDER_RESPONSE& aResponse )
{
    if( aResponse.m_Outcome == AI_PROVIDER_OUTCOME::Completed )
        RecordAssistantMessage( aResponse.m_Body, aResponse.m_OutputTokens );
    else
        m_Messages.push_back( { wxS( "runtime" ), aResponse.m_Body, aResponse.m_OutputTokens } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolCallMessages(
        const AI_TOOL_CALL_RECORD& aToolCall )
{
    RecordToolCallMessages( std::vector<AI_TOOL_CALL_RECORD>{ aToolCall } );
}


void AI_AGENT_SESSION_RUNTIME::RecordToolCallMessages( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    if( aToolCalls.empty() )
        return;

    AI_AGENT_MESSAGE assistantMessage;
    assistantMessage.m_Role = wxS( "assistant" );
    assistantMessage.m_ToolCalls = aToolCalls;
    m_Messages.push_back( std::move( assistantMessage ) );
    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        AI_AGENT_MESSAGE toolMessage;
        toolMessage.m_Role = wxS( "tool" );
        toolMessage.m_Text = AiBuildModelToolResultContent( toolCall );
        toolMessage.m_ToolResult = toolCall;
        toolMessage.m_ToolResult->m_Visual = AI_VISUAL_SNAPSHOT();
        m_Messages.push_back( std::move( toolMessage ) );
    }
}


void AI_AGENT_SESSION_RUNTIME::StartNewConversation( uint64_t aConversationId )
{
    SetActiveConversationId( aConversationId );
    m_Messages.clear();
}
