#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_agent_session_runtime.h>

#include "ai_test_provider_context.h"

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


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeOwnsDefaultContextOutputTokenPolicy )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    BOOST_CHECK_EQUAL( runtime.EffectiveContextLengthTokens(), 200000 );
    BOOST_CHECK_EQUAL( runtime.ContextOutputTokenLimit(), 160000 );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 0 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeStartsCompactionOnlyNearBudget )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    runtime.SetModelContextWindow( 100 );

    BOOST_CHECK_EQUAL( runtime.EffectiveContextLengthTokens(), 100 );
    BOOST_CHECK_EQUAL( runtime.ContextOutputTokenLimit(), 80 );

    runtime.RecordUserMessage( wxString( 'a', 10000 ) );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 0 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );

    AI_TOOL_CALL_RECORD toolCall;
    toolCall.m_ToolName = wxS( "kisurf_query_items" );
    toolCall.m_ResultJson = wxString( 'x', 20000 );
    runtime.RecordToolCallMessages( toolCall );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 0 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );

    runtime.RecordAssistantMessage( wxS( "first answer" ), 79 );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 79 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );

    runtime.RecordAssistantMessage( wxS( "second answer" ), 1 );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 80 );
    BOOST_CHECK( runtime.ShouldCompactMessages() );

    runtime.StartNewConversation( 2 );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 0 );
    BOOST_CHECK( !runtime.ShouldCompactMessages() );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeBuildsRecentTurnsProviderBlock )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "remember USB_DP clearance" ) );
    runtime.RecordAssistantMessage( wxS( "Noted." ) );

    AI_PROVIDER_INPUT_BLOCK block =
            runtime.BuildRecentTurnsBlock( runtime.ContextOutputTokenLimit() );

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


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeKeepsSeparateCompleteToolCallAndResultMessages )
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

    runtime.RecordToolCallMessages( toolCall );

    BOOST_REQUIRE_EQUAL( runtime.Messages().size(), 2 );
    BOOST_CHECK_EQUAL( runtime.Messages().front().m_Role,
                       wxString( wxS( "assistant" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Messages().front().m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Messages().front().m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( runtime.Messages().front().m_ToolCalls.front().m_ArgumentsJson.Contains(
            wxS( "session.move_items(...)" ) ) );
    BOOST_CHECK_EQUAL( runtime.Messages().back().m_Role,
                       wxString( wxS( "tool" ) ) );
    BOOST_REQUIRE( runtime.Messages().back().m_ToolResult.has_value() );
    BOOST_CHECK_EQUAL( runtime.Messages().back().m_ToolResult->m_ToolCallId, wxString( wxS( "call-large" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains(
            wxS( "\"status\":\"success\"" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains(
            wxS( "\"execution_id\":\"exec-large-1\"" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains(
            wxS( "\"effect\":\"live_mutation\"" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains(
            wxS( "\"details\"" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains(
            wxS( "\"modified_handles\"" ) ) );
    BOOST_CHECK( runtime.Messages().back().m_Text.Contains( wxString( 'x', 1600 ) ) );
    BOOST_CHECK( !runtime.Messages().back().m_Text.Contains(
            wxS( "[truncated]" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeRecentTurnsBlockUsesOnlyModelOutputTokens )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "old request" ) );
    runtime.RecordAssistantMessage( wxS( "old answer" ), 90 );
    runtime.RecordUserMessage( wxString( 'x', 17000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ), 10 );

    AI_PROVIDER_INPUT_BLOCK block = runtime.BuildRecentTurnsBlock( 20 );

    BOOST_CHECK( block.m_Text.Contains(
            wxS( "[omitted chat messages due to context budget: 2]" ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxString( 'x', 256 ) ) );
    BOOST_CHECK( block.m_Text.Contains( wxS( "assistant: recent answer" ) ) );
    BOOST_CHECK( !block.m_Text.Contains( wxS( "old answer" ) ) );

    BOOST_CHECK( block.m_MetadataJson.Contains( wxS( "\"message_count\":4" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"sent_message_count\":2" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"omitted_message_count\":2" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"context_output_token_limit\":20" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeConversationProjectionExcludesToolResultsFromLimit )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxString( 'x', 1000 ) );
    AI_TOOL_CALL_RECORD toolCall;
    toolCall.m_ToolName = wxS( "kisurf_get_board_view" );
    toolCall.m_ResultJson = wxString( 'v', 20000 );
    runtime.RecordToolCallMessages( toolCall );
    runtime.RecordAssistantMessage( wxS( "small recent answer" ), 20 );

    std::vector<AI_MODEL_MESSAGE> messages =
            runtime.BuildModelMessages( 80 );

    BOOST_REQUIRE_EQUAL( messages.size(), 4 );
    BOOST_CHECK_EQUAL( messages.back().m_Text,
                       wxString( wxS( "small recent answer" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeConversationProjectionKeepsContiguousRecentSuffix )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "old context that should not reappear" ) );
    runtime.RecordAssistantMessage( wxS( "old answer that should not reappear" ), 90 );
    runtime.RecordUserMessage( wxString( 'x', 1000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ), 10 );

    std::vector<AI_MODEL_MESSAGE> messages =
            runtime.BuildModelMessages( 20 );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );
    BOOST_CHECK_EQUAL( messages.back().m_Text,
                       wxString( wxS( "recent answer" ) ) );
}


BOOST_AUTO_TEST_CASE( ChatSessionRuntimeRecentTurnsBlockKeepsContiguousRecentSuffix )
{
    AI_AGENT_SESSION_RUNTIME runtime;

    runtime.RecordUserMessage( wxS( "old context that should not reappear" ) );
    runtime.RecordAssistantMessage( wxS( "old answer that should not reappear" ), 90 );
    runtime.RecordUserMessage( wxString( 'x', 17000 ) );
    runtime.RecordAssistantMessage( wxS( "recent answer" ), 10 );

    AI_PROVIDER_INPUT_BLOCK block = runtime.BuildRecentTurnsBlock( 20 );

    BOOST_CHECK( block.m_Text.Contains( wxS( "assistant: recent answer" ) ) );
    BOOST_CHECK( !block.m_Text.Contains( wxS( "old context that should not reappear" ) ) );
    BOOST_CHECK( !block.m_Text.Contains( wxS( "old answer that should not reappear" ) ) );
    BOOST_CHECK( block.m_MetadataJson.Contains(
            wxS( "\"omitted_message_count\":2" ) ) );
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


BOOST_AUTO_TEST_CASE( CompactionRetainsOmittedConstraintsAndExecutionFacts )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    runtime.RecordUserMessage( wxS( "Route U1" ) );
    runtime.RecordUserMessage( wxS( "Keep the RF keepout clear" ) );
    AI_TOOL_CALL_RECORD call;
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ResultJson = wxS( R"({"execution_id":42,"board_changed":true,"payload":{"blob":"exclude-raw-data"}})" );
    runtime.RecordToolCallMessages( call );
    runtime.RecordAssistantMessage( wxS( "Moved U1; U2 still needs review" ), 80 );
    runtime.RecordUserMessage( wxS( "Continue with U2" ) );
    const auto projected = runtime.BuildModelMessages( 40 );
    const wxString summary = runtime.BuildHistorySummary(
            runtime.Messages(), 40, wxS( "Chat" ) );

    BOOST_REQUIRE_EQUAL( projected.size(), 1 );
    BOOST_CHECK( summary.Contains( wxS( "Route U1" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "Keep the RF keepout clear" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "execution_id=42" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "Moved U1; U2 still needs review" ) ) );
    BOOST_CHECK( !summary.Contains( wxS( "Continue with U2" ) ) );
    BOOST_CHECK( !summary.Contains( wxS( "exclude-raw-data" ) ) );
    BOOST_CHECK( runtime.BuildHistorySummary( runtime.Messages(), 100, wxS( "Chat" ) ).empty() );
}


BOOST_AUTO_TEST_CASE( ProviderDiagnosticsStayInTranscriptButOutOfModelHistory )
{
    AI_AGENT_SESSION_RUNTIME runtime;
    runtime.RecordUserMessage( wxS( "Check U1." ) );
    runtime.RecordAssistantMessage( wxS( "Checking U1." ), 10 );
    AI_PROVIDER_RESPONSE failure;
    failure.m_Outcome = AI_PROVIDER_OUTCOME::Failed;
    failure.m_Body = wxS( "private diagnostic from gateway" );
    runtime.RecordProviderReply( failure );
    BOOST_CHECK_EQUAL( runtime.ModelOutputTokens(), 10 );
    BOOST_CHECK_EQUAL( runtime.Messages().back().m_Text, failure.m_Body );
    BOOST_REQUIRE_EQUAL( runtime.BuildModelMessages( 20 ).size(), 2 );
    BOOST_CHECK( !runtime.BuildRecentTurnsBlock( 20 ).m_Text.Contains( failure.m_Body ) );
    runtime.RecordUserMessage( wxS( "Continue." ) );
    BOOST_REQUIRE_EQUAL( runtime.BuildModelMessages( 5 ).size(), 1 );
    const wxString summary = runtime.BuildHistorySummary( runtime.Messages(), 5, wxS( "Chat" ) );
    BOOST_CHECK( summary.Contains( wxS( "Check U1" ) ) );
    BOOST_CHECK( !summary.Contains( failure.m_Body ) );
    BOOST_CHECK( !summary.Contains( wxS( "Continue." ) ) );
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
