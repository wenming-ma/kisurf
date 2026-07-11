#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_agent_session_runtime.h>

BOOST_AUTO_TEST_SUITE( AiAgentSessionRuntime )

BOOST_AUTO_TEST_CASE( ChatSessionRuntimeOwnsConversationIdAndMessages )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    BOOST_CHECK_EQUAL( runtime.ActiveConversationId(), 1 );
    BOOST_CHECK( runtime.Messages().empty() );

    BOOST_CHECK( runtime.RecordUserMessage( wxS( "place decoupling caps" ) ) );
    runtime.RecordAssistantMessage( wxS( "I will inspect the board first." ) );

    BOOST_REQUIRE_EQUAL( runtime.Messages().size(), 2 );
    BOOST_CHECK_EQUAL( runtime.Messages().front().m_Role, wxString( wxS( "user" ) ) );
    BOOST_CHECK_EQUAL( runtime.Messages().front().m_Text,
                       wxString( wxS( "place decoupling caps" ) ) );
    BOOST_CHECK_EQUAL( runtime.Messages().back().m_Role,
                       wxString( wxS( "assistant" ) ) );

    runtime.StartNewConversation( 7 );

    BOOST_CHECK_EQUAL( runtime.ActiveConversationId(), 7 );
    BOOST_CHECK( runtime.Messages().empty() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeSuppressesDuplicateCurrentUserMessage )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    BOOST_CHECK( runtime.RecordUserMessage( wxS( "route net GND" ) ) );
    BOOST_CHECK( !runtime.RecordUserMessage( wxS( "route net GND" ) ) );
    BOOST_CHECK( runtime.LastMessageIs( wxS( "user" ), wxS( "route net GND" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Messages().size(), 1 );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeOwnsDefaultContextBudgetPolicy )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    BOOST_CHECK_EQUAL( runtime.EffectiveContextLengthChars(), 200000 );
    BOOST_CHECK_EQUAL( runtime.ProviderInputBudgetChars(), 160000 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeStartsCompactionOnlyNearBudget )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    runtime.SetModelContextLengthChars( 100 );

    BOOST_CHECK_EQUAL( runtime.EffectiveContextLengthChars(), 100 );
    BOOST_CHECK_EQUAL( runtime.ProviderInputBudgetChars(), 80 );

    runtime.RecordUserMessage( wxString( 'a', 79 ) );
    BOOST_CHECK_EQUAL( runtime.MessageTextChars(), 79 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );

    runtime.RecordAssistantMessage( wxS( "b" ) );
    BOOST_CHECK_EQUAL( runtime.MessageTextChars(), 80 );
    BOOST_CHECK( runtime.ShouldCompactMessages() );

    runtime.StartNewConversation( 2 );
    BOOST_CHECK_EQUAL( runtime.MessageTextChars(), 0 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeBuildsRecentTurnsProviderBlock )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "remember USB_DP clearance" ) );
    runtime.RecordAssistantMessage( wxS( "Noted." ) );

    AI_PROVIDER_INPUT_BLOCK block =
            runtime.BuildRecentTurnsBlock( runtime.ProviderInputBudgetChars() );

    BOOST_CHECK_EQUAL( block.m_Id, wxString( wxS( "chat.recent_turns" ) ) );
    BOOST_CHECK_EQUAL( block.m_Kind, wxString( wxS( "chat_recent_turns" ) ) );
    BOOST_CHECK_EQUAL( block.m_Source, wxString( wxS( "chat_session" ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxS( "Previous chat turns" ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxS( "user: remember USB_DP clearance" ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxS( "assistant: Noted." ) ) );

    BOOST_CHECK( block.m_MetadataJson.Contains( wxS( "\"message_count\":2" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"omitted_message_count\":0" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeToolResultMessageKeepsEnvelopeSummary )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    AI_TOOL_CALL_RECORD      toolCall;
    toolCall.m_RequestId = 12;
    toolCall.m_ToolCallId = wxS( "call-large" );
    toolCall.m_ToolName = wxS( "kisurf_run_script" );
    toolCall.m_ArgumentsJson =
            wxS( "{\"script\":\"session.move_items(...)\"}" );
    toolCall.m_Allowed = true;
    toolCall.m_Executed = true;
    toolCall.m_ErrorCode = wxS( "none" );
    toolCall.m_Message = wxS( "Moved items." );
    toolCall.m_ResultJson =
            wxS( "{\"payload\":{\"large_blob\":\"" )
            + wxString( 'x', 1600 )
            + wxS( "\"},\"status\":\"success\","
                   "\"execution_id\":\"exec-large-1\","
                   "\"effect\":\"live_mutation\","
                   "\"details\":{\"modified_handles\":[\"H1\"]}}" );

    runtime.RecordToolResultMessage( toolCall );

    BOOST_REQUIRE_EQUAL( runtime.Messages().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Messages().front().m_Role,
                       wxString( wxS( "tool_result" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_Text.Contains(
            wxS( "\"status\":\"success\"" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_Text.Contains(
            wxS( "\"execution_id\":\"exec-large-1\"" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_Text.Contains(
            wxS( "\"effect\":\"live_mutation\"" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_Text.Contains(
            wxS( "\"details\"" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_Text.Contains(
            wxS( "\"modified_handles\"" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeRecentTurnsBlockKeepsRecentCompleteMessages )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxString( 'x', 17000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ) );

    AI_PROVIDER_INPUT_BLOCK block = runtime.BuildRecentTurnsBlock( 24000 );

    BOOST_CHECK( block.m_Text.Contains(
            wxS( "[omitted chat messages due to context budget: 1]" ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxS( "assistant: recent answer" ) ) );

    BOOST_CHECK( block.m_MetadataJson.Contains( wxS( "\"message_count\":2" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"sent_message_count\":1" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"omitted_message_count\":1" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"max_provider_input_chars\":24000" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeConversationProjectionHonorsSmallBudget )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxString( 'x', 1000 ) );
    runtime.RecordAssistantMessage( wxS( "small recent answer" ) );

    std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> messages =
            runtime.BuildProviderConversationMessages( 80 );

    size_t projectedChars = 0;

    for( const AI_PROVIDER_CONVERSATION_MESSAGE& message : messages )
        projectedChars += message.m_Role.length() + message.m_Content.length();

    BOOST_CHECK_LE( projectedChars, static_cast<size_t>( 80 ) );
    BOOST_CHECK_EQUAL( messages.size(), 1 );
    BOOST_CHECK_EQUAL( messages.front().m_Content,
                       wxString( wxS( "small recent answer" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeConversationProjectionKeepsContiguousRecentSuffix )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "old context that should not reappear" ) );
    runtime.RecordAssistantMessage( wxS( "old answer that should not reappear" ) );
    runtime.RecordUserMessage( wxString( 'x', 1000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ) );

    std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> messages =
            runtime.BuildProviderConversationMessages( 80 );

    BOOST_REQUIRE_EQUAL( messages.size(), 1 );
    BOOST_CHECK_EQUAL( messages.front().m_Content,
                       wxString( wxS( "recent answer" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeRecentTurnsBlockKeepsContiguousRecentSuffix )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "old context that should not reappear" ) );
    runtime.RecordAssistantMessage( wxS( "old answer that should not reappear" ) );
    runtime.RecordUserMessage( wxString( 'x', 17000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ) );

    AI_PROVIDER_INPUT_BLOCK block = runtime.BuildRecentTurnsBlock( 24000 );

    BOOST_CHECK( block.m_Text.Contains( wxS( "assistant: recent answer" ) ) );
    BOOST_CHECK( !block.m_Text.Contains( wxS( "old context that should not reappear" ) ) );
    BOOST_CHECK( !block.m_Text.Contains( wxS( "old answer that should not reappear" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"omitted_message_count\":3" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeBuildsTranscriptSummaryFromFirstUserMessage )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    BOOST_CHECK_EQUAL( runtime.TranscriptSummary(),
                       wxString( wxS( "Archived chat transcript." ) ) );

    runtime.RecordAssistantMessage( wxS( "Ready." ) );
    BOOST_CHECK_EQUAL( runtime.TranscriptSummary(),
                       wxString( wxS( "Archived chat transcript." ) ) );

    runtime.RecordUserMessage( wxS( "delete all tracks" ) );
    runtime.RecordUserMessage( wxS( "then place vias" ) );

    BOOST_CHECK_EQUAL( runtime.TranscriptSummary(),
                       wxString( wxS( "delete all tracks" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeTranscriptSummaryIsBounded )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    wxString                 text( 'x', 200 );

    runtime.RecordUserMessage( text );

    BOOST_CHECK_EQUAL( runtime.TranscriptSummary().length(), 160 );
    BOOST_CHECK_EQUAL( runtime.TranscriptSummary(), text.Left( 160 ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeBuildsTranscriptArchivePayload )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    runtime.SetActiveConversationId( 42 );
    runtime.RecordUserMessage( wxS( "inspect current board" ) );
    runtime.RecordAssistantMessage( wxS( "I will query the board." ) );

    AI_CHAT_TRANSCRIPT_ARCHIVE archive = runtime.BuildTranscriptArchive();

    BOOST_CHECK_EQUAL( archive.m_ConversationId, 42 );
    BOOST_CHECK_EQUAL( archive.m_MessageCount, 2 );
    BOOST_CHECK_EQUAL( archive.m_Summary,
                       wxString( wxS( "inspect current board" ) ) );
    BOOST_CHECK( archive.m_PayloadJson.Contains(
            wxS( "\"name\":\"kisurf.ai.chat_transcript\"" ) ) );
    BOOST_CHECK( archive.m_PayloadJson.Contains(
            wxS( "\"conversation_id\":42" ) ) );
    BOOST_CHECK( archive.m_PayloadJson.Contains(
            wxS( "\"role\":\"user\"" ) ) );
    BOOST_CHECK( archive.m_PayloadJson.Contains(
            wxS( "\"text\":\"inspect current board\"" ) ) );
    BOOST_CHECK( archive.m_MetadataJson.Contains(
            wxS( "\"conversation_id\":42" ) ) );
    BOOST_CHECK( archive.m_MetadataJson.Contains(
            wxS( "\"message_count\":2" ) ) );
    BOOST_CHECK( archive.m_MetadataJson.Contains(
            wxS( "\"summary_chars\":21" ) ) );
}

BOOST_AUTO_TEST_SUITE_END()
