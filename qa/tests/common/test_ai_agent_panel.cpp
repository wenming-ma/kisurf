#include <boost/test/unit_test.hpp>
#include <json_common.h>
#include <kisurf/ai/ai_agent_panel.h>
#include <kisurf/ai/ai_agent_panel_base.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>

#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>
#include <wx/defs.h>
#include <wx/panel.h>

#ifndef QA_SRC_ROOT
#error QA_SRC_ROOT must be defined for AI agent panel tests.
#endif

BOOST_AUTO_TEST_SUITE( AiAgentPanel )

static bool wouldDispatch( const AI_CONTEXT_SNAPSHOT& aSnapshot, const wxString& aPrevious )
{
    return AiAgentNextActionSlotChange( aPrevious, AiAgentNextActionTickFingerprint( aSnapshot ), false )
           == AI_NEXT_ACTION_SLOT_CHANGE::Dispatch;
}

BOOST_AUTO_TEST_CASE( OnlyAChangedNativeSlotCanCancelAnInFlightDecision )
{
    using CHANGE = AI_NEXT_ACTION_SLOT_CHANGE;
    BOOST_CHECK( AiAgentNextActionSlotChange( "via", "via", true ) == CHANGE::Unchanged );
    BOOST_CHECK( AiAgentNextActionSlotChange( "via", "", true ) == CHANGE::Supersede );
    BOOST_CHECK( AiAgentNextActionSlotChange( "via", "route", true ) == CHANGE::Supersede );
    BOOST_CHECK( AiAgentNextActionSlotChange( "via", "", false ) == CHANGE::Withdraw );
    BOOST_CHECK( AiAgentNextActionSlotChange( "", "via", false ) == CHANGE::Dispatch );
}

BOOST_AUTO_TEST_CASE( ViaLeaseTracksLayerAndDimensionsButNotPointerPosition )
{
    AI_CONTEXT_SNAPSHOT event;
    event.m_EditorKind = AI_EDITOR_KIND::Pcb;
    event.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    auto lease = [&]( const char* mode )
    {
        event.m_ToolState.m_ModeContextJson = wxString::FromUTF8( mode );
        return AiNextActionContextVersionFromSnapshot( event, 15 ).DependencyFingerprint();
    };
    auto first = lease( R"({"layer":"F.Cu","diameter":600000,"cursor":{"x":10,"y":20}})" );
    BOOST_CHECK_EQUAL( first, lease( R"({"layer":"F.Cu","diameter":600000,"cursor":{"x":30,"y":40}})" ) );
    BOOST_CHECK_NE( first, lease( R"({"layer":"B.Cu","diameter":600000})" ) );
    BOOST_CHECK_NE( first, lease( R"({"layer":"F.Cu","diameter":800000})" ) );
}


static std::string readAiAgentPanelSource()
{
    const std::string path = std::string( QA_SRC_ROOT )
                             + "/common/kisurf/ai/ai_agent_panel.cpp";
    std::ifstream     in( path, std::ios::binary );

    BOOST_REQUIRE_MESSAGE( in.good(), "Unable to read source file: " << path );

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}


static std::string readAiSessionToolCallHandlerSource()
{
    const std::string path = std::string( QA_SRC_ROOT )
                             + "/common/kisurf/ai/ai_session_tool_call_handler.cpp";
    std::ifstream     in( path, std::ios::binary );

    BOOST_REQUIRE_MESSAGE( in.good(), "Unable to read source file: " << path );

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}


static std::string readRepoRelativeFile( const std::string& aPath )
{
    const std::string path = std::string( QA_SRC_ROOT ) + "/" + aPath;
    std::ifstream     in( path, std::ios::binary );

    BOOST_REQUIRE_MESSAGE( in.good(), "Unable to read source file: " << path );

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}


static std::string sourceFunctionBody( const std::string& aSource,
                                       const std::string& aFunctionName,
                                       const std::string& aNextFunctionName )
{
    const size_t start = aSource.find( aFunctionName );
    BOOST_REQUIRE_MESSAGE( start != std::string::npos,
                           "Unable to find function: " << aFunctionName );

    const size_t end = aSource.find( aNextFunctionName, start + aFunctionName.size() );
    BOOST_REQUIRE_MESSAGE( end != std::string::npos,
                           "Unable to find next function: " << aNextFunctionName );

    return aSource.substr( start, end - start );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesWxPanelSurface )
{
    BOOST_CHECK( ( std::is_base_of_v<wxPanel, AI_AGENT_PANEL> ) );
}


class AI_AGENT_PANEL_BASE_SURFACE_TEST : public AI_AGENT_PANEL_BASE
{
public:
    explicit AI_AGENT_PANEL_BASE_SURFACE_TEST( wxWindow* aParent ) :
            AI_AGENT_PANEL_BASE( aParent )
    {
    }

    static constexpr bool HasTimelineMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_Timeline )>;
    }

    static constexpr bool HasNotebookMember()
    {
        return HasNotebookMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

    static constexpr bool HasLogMember()
    {
        return HasLogMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

    static constexpr bool HasInputMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_Input )>;
    }

    static constexpr bool HasComposerPanelMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_ComposerPanel )>;
    }

    static constexpr bool HasComposerStatusMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_ComposerStatus )>;
    }

    static constexpr bool HasSendButtonMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_SendButton )>;
    }

    static constexpr bool HasNewChatButtonMember()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::m_NewChatButton )>;
    }

    static constexpr bool HasNewChatEvent()
    {
        return std::is_member_function_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::OnNewChat )>;
    }

    static constexpr bool HasPreviewButtonMember()
    {
        return HasPreviewButtonMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

    static constexpr bool HasAcceptButtonMember()
    {
        return HasAcceptButtonMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

    static constexpr bool HasRejectButtonMember()
    {
        return HasRejectButtonMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

    static constexpr bool HasPromptTextChangedEvent()
    {
        return std::is_member_function_pointer_v<
                decltype( &AI_AGENT_PANEL_BASE_SURFACE_TEST::OnPromptTextChanged )>;
    }

    static constexpr bool HasModeChoiceMember()
    {
        return HasModeChoiceMemberImpl<AI_AGENT_PANEL_BASE_SURFACE_TEST>();
    }

private:
    template<typename T>
    static constexpr bool HasNotebookMemberImpl()
    {
        return requires { &T::m_Notebook; };
    }

    template<typename T>
    static constexpr bool HasLogMemberImpl()
    {
        return requires { &T::m_Log; };
    }

    template<typename T>
    static constexpr bool HasModeChoiceMemberImpl()
    {
        return requires { &T::m_ModeChoice; };
    }

    template<typename T>
    static constexpr bool HasPreviewButtonMemberImpl()
    {
        return requires { &T::m_PreviewButton; };
    }

    template<typename T>
    static constexpr bool HasAcceptButtonMemberImpl()
    {
        return requires { &T::m_AcceptButton; };
    }

    template<typename T>
    static constexpr bool HasRejectButtonMemberImpl()
    {
        return requires { &T::m_RejectButton; };
    }
};


template<typename T>
constexpr bool hasPendingChatSessionPreviewMember()
{
    return requires { &T::HasPendingChatSessionPreview; };
}


template<typename T>
static constexpr bool HasPublicSetActiveWorkspaceContext()
{
    return requires { &T::SetActiveWorkspaceContext; };
}


template<typename T>
static constexpr bool HasPublicActiveWorkspaceContext()
{
    return requires { &T::ActiveWorkspaceContext; };
}


BOOST_AUTO_TEST_CASE( AgentPanelInheritsGeneratedWxFormBuilderBase )
{
    BOOST_CHECK( ( std::is_base_of_v<AI_AGENT_PANEL_BASE, AI_AGENT_PANEL> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelBaseExposesExpectedControlSurface )
{
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasTimelineMember() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasNotebookMember() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasLogMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasComposerPanelMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasComposerStatusMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasInputMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasSendButtonMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasNewChatButtonMember() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasNewChatEvent() );
    BOOST_CHECK( AI_AGENT_PANEL_BASE_SURFACE_TEST::HasPromptTextChangedEvent() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasPreviewButtonMember() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasAcceptButtonMember() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasRejectButtonMember() );
    BOOST_CHECK( !AI_AGENT_PANEL_BASE_SURFACE_TEST::HasModeChoiceMember() );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesNewChatSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::StartNewChat )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotExposeWorkspaceContextsAsVisibleModes )
{
    BOOST_CHECK( !HasPublicSetActiveWorkspaceContext<AI_AGENT_PANEL>() );
    BOOST_CHECK( !HasPublicActiveWorkspaceContext<AI_AGENT_PANEL>() );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineHtmlEscapesMessageText )
{
    std::vector<AI_AGENT_TIMELINE_ITEM> items;
    items.push_back( { wxS( "user-1" ), 0,
                       AI_AGENT_TIMELINE_ITEM_KIND::User,
                       AI_AGENT_TIMELINE_ITEM_STATUS::Complete,
                       wxS( "You" ), wxS( "<route & preview>" ) } );
    items.push_back( { wxS( "assistant-1" ), 0,
                       AI_AGENT_TIMELINE_ITEM_KIND::Assistant,
                       AI_AGENT_TIMELINE_ITEM_STATUS::Complete,
                       wxS( "Agent" ), wxS( "Use anchor A1" ) } );

    wxString html = AiAgentTimelineHtml( items );

    BOOST_CHECK( html.Contains( wxS( "You" ) ) );
    BOOST_CHECK( html.Contains( wxS( "Agent" ) ) );
    BOOST_CHECK( html.Contains( wxS( "&lt;route &amp; preview&gt;" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "<route & preview>" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineShowsOneToolItemWithoutPayloads )
{
    AI_RUNTIME_STREAM_EVENT started;
    started.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted;
    started.m_RequestId = 9;
    started.m_ToolCall.m_ToolCallId = wxS( "call-1" );
    started.m_ToolCall.m_ToolName = wxS( "kisurf_run_script" );
    started.m_ToolCall.m_ArgumentsJson = wxS( "RAW_ARGUMENT_NEEDLE" );

    std::vector<AI_AGENT_TIMELINE_ITEM> items =
            AiAgentTimelineItemsAfterEvent( {}, started );

    AI_RUNTIME_STREAM_EVENT finished = started;
    finished.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished;
    finished.m_ToolResult.m_Allowed = true;
    finished.m_ToolResult.m_Executed = true;
    finished.m_ToolResult.m_ResultJson = wxS( "RAW_TOOL_JSON_NEEDLE" );
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), finished );

    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items.front().m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool );
    BOOST_CHECK( items.front().m_Status
                 == AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded );

    wxString html = AiAgentTimelineHtml( items );
    BOOST_CHECK( html.Contains( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( html.Contains( wxS( "Completed" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "RAW_ARGUMENT_NEEDLE" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "RAW_TOOL_JSON_NEEDLE" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineKeepsStreamEventsAsSeparateItems )
{
    std::vector<AI_AGENT_TIMELINE_ITEM> items;

    AI_RUNTIME_STREAM_EVENT requestStarted;
    requestStarted.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::RequestStarted;
    requestStarted.m_RequestId = 12;
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), requestStarted );
    BOOST_CHECK( items.empty() );

    AI_RUNTIME_STREAM_EVENT reasoningDelta;
    reasoningDelta.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ReasoningDelta;
    reasoningDelta.m_RequestId = 12;
    reasoningDelta.m_TextDelta = wxS( "I should inspect first." );
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), reasoningDelta );
    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items[0].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning );
    BOOST_CHECK( items[0].m_Expanded );

    AI_RUNTIME_STREAM_EVENT textDelta;
    textDelta.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::TextDelta;
    textDelta.m_RequestId = 12;
    textDelta.m_TextDelta = wxS( "I will inspect the board." );

    items = AiAgentTimelineItemsAfterEvent( std::move( items ), textDelta );
    BOOST_REQUIRE_EQUAL( items.size(), 2 );
    BOOST_CHECK( !items[0].m_Expanded );
    BOOST_CHECK( items[1].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant );
    BOOST_CHECK_EQUAL( items[1].m_Text,
                       wxString( wxS( "I will inspect the board." ) ) );

    AI_RUNTIME_STREAM_EVENT providerResponse;
    providerResponse.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    providerResponse.m_RequestId = 12;
    providerResponse.m_Response.m_Reasoning = wxS( "I should inspect first." );
    providerResponse.m_Response.m_Body = wxS( "I will inspect the board." );
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), providerResponse );
    BOOST_REQUIRE_EQUAL( items.size(), 2 );

    AI_RUNTIME_STREAM_EVENT toolStarted;
    toolStarted.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted;
    toolStarted.m_RequestId = 12;
    toolStarted.m_ToolCall.m_ToolName = wxS( "kisurf_get_board_view" );
    toolStarted.m_ToolCall.m_ToolCallId = wxS( "call-1" );
    toolStarted.m_ToolCall.m_ArgumentsJson = wxS( "{\"layers\":[\"F.Cu\"]}" );

    items = AiAgentTimelineItemsAfterEvent( std::move( items ), toolStarted );
    BOOST_REQUIRE_EQUAL( items.size(), 3 );
    BOOST_CHECK( items[2].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool );
    BOOST_CHECK_EQUAL( items[2].m_Title,
                       wxString( wxS( "kisurf_get_board_view" ) ) );

    AI_RUNTIME_STREAM_EVENT toolFinished;
    toolFinished.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished;
    toolFinished.m_RequestId = 12;
    toolFinished.m_ToolCall = toolStarted.m_ToolCall;
    toolFinished.m_ToolResult.m_Allowed = true;
    toolFinished.m_ToolResult.m_Executed = true;
    toolFinished.m_ToolResult.m_Message = wxS( "board view captured" );
    toolFinished.m_ToolResult.m_ResultJson = wxS( "{\"artifact_id\":\"view-1\"}" );

    items = AiAgentTimelineItemsAfterEvent( std::move( items ), toolFinished );
    BOOST_REQUIRE_EQUAL( items.size(), 3 );
    BOOST_CHECK( items[2].m_Status
                 == AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded );

    AI_RUNTIME_STREAM_EVENT finalProvider;
    finalProvider.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    finalProvider.m_RequestId = 12;
    finalProvider.m_Response.m_Body = wxS( "Done." );
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), finalProvider );
    BOOST_REQUIRE_EQUAL( items.size(), 4 );

    AI_RUNTIME_STREAM_EVENT finalResponse;
    finalResponse.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse;
    finalResponse.m_RequestId = 12;
    finalResponse.m_TextDelta = wxS( "Done." );

    items = AiAgentTimelineItemsAfterEvent( std::move( items ), finalResponse );
    BOOST_REQUIRE_EQUAL( items.size(), 4 );
    BOOST_CHECK( items[3].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant );
    BOOST_CHECK_EQUAL( items[3].m_Text, wxString( wxS( "Done." ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineKeepsDeltaWhenFinalResponseHasNoText )
{
    AI_RUNTIME_STREAM_EVENT textDelta;
    textDelta.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::TextDelta;
    textDelta.m_RequestId = 13;
    textDelta.m_TextDelta = wxS( "Streaming answer" );

    std::vector<AI_AGENT_TIMELINE_ITEM> items =
            AiAgentTimelineItemsAfterEvent( {}, textDelta );

    AI_RUNTIME_STREAM_EVENT finalResponse;
    finalResponse.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse;
    finalResponse.m_RequestId = 13;

    items = AiAgentTimelineItemsAfterEvent( std::move( items ), finalResponse );

    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items[0].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant );
    BOOST_CHECK( items[0].m_Status
                 == AI_AGENT_TIMELINE_ITEM_STATUS::Complete );
    BOOST_CHECK_EQUAL( items[0].m_Text, wxString( wxS( "Streaming answer" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineKeepsProviderTextBeforeToolCalls )
{
    AI_RUNTIME_STREAM_EVENT providerResponse;
    providerResponse.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    providerResponse.m_RequestId = 14;
    providerResponse.m_Response.m_Body = wxS( "I will inspect the selected area." );

    AI_TOOL_CALL_RECORD toolCall;
    toolCall.m_ToolName = wxS( "kisurf_get_board_view" );
    providerResponse.m_Response.m_ToolCalls.push_back( std::move( toolCall ) );

    std::vector<AI_AGENT_TIMELINE_ITEM> items =
            AiAgentTimelineItemsAfterEvent( {}, providerResponse );

    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items[0].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant );
    BOOST_CHECK_EQUAL( items[0].m_Text,
                       wxString( wxS( "I will inspect the selected area." ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineReasoningCollapsesAndCanBeExpanded )
{
    AI_RUNTIME_STREAM_EVENT response;
    response.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    response.m_RequestId = 15;
    response.m_Response.m_Reasoning = wxS( "Inspect geometry and clearance." );
    response.m_Response.m_Body = wxS( "The placement is valid." );

    std::vector<AI_AGENT_TIMELINE_ITEM> items =
            AiAgentTimelineItemsAfterEvent( {}, response );
    BOOST_REQUIRE_EQUAL( items.size(), 2 );
    BOOST_CHECK( !items[0].m_Expanded );

    wxString collapsed = AiAgentTimelineHtml( items );
    BOOST_CHECK( collapsed.Contains( wxS( "Show" ) ) );
    BOOST_CHECK( !collapsed.Contains( wxS( "Inspect geometry and clearance." ) ) );

    BOOST_CHECK( AiAgentToggleTimelineReasoning( items, items[0].m_Id ) );
    wxString expanded = AiAgentTimelineHtml( items );
    BOOST_CHECK( expanded.Contains( wxS( "Hide" ) ) );
    BOOST_CHECK( expanded.Contains( wxS( "Inspect geometry and clearance." ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelTimelineHidesCompletedRoundWithoutReasoning )
{
    AI_RUNTIME_STREAM_EVENT started;
    started.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundStarted;
    started.m_RequestId = 16;
    started.m_ProviderRound = 2;

    std::vector<AI_AGENT_TIMELINE_ITEM> items =
            AiAgentTimelineItemsAfterEvent( {}, started );
    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK_EQUAL( items[0].m_Title, wxString( wxS( "Thinking" ) ) );
    BOOST_CHECK( items[0].m_Text.IsEmpty() );
    BOOST_CHECK( AiAgentTimelineHtml( items ).Contains( wxS( "Thinking" ) ) );

    AI_RUNTIME_STREAM_EVENT firstOutput = started;
    firstOutput.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderFirstOutput;
    firstOutput.m_ElapsedMilliseconds = 42100;
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), firstOutput );

    AI_RUNTIME_STREAM_EVENT finished = started;
    finished.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundFinished;
    finished.m_ElapsedMilliseconds = 45700;
    finished.m_ProviderRetryCount = 1;
    finished.m_Response.m_Title = wxS( "AI Provider" );
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), finished );

    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items[0].m_Status == AI_AGENT_TIMELINE_ITEM_STATUS::Complete );
    BOOST_CHECK_EQUAL( items[0].m_FirstOutputMilliseconds, 42100 );
    BOOST_CHECK_EQUAL( items[0].m_ElapsedMilliseconds, 45700 );
    BOOST_CHECK_EQUAL( items[0].m_ProviderRetryCount, 1 );

    wxString html = AiAgentTimelineHtml( items );
    BOOST_CHECK( !html.Contains( wxS( "Thinking" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "45.7 s" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "first output 42.1 s" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "1 provider retry" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "Show" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderHttpFailureIsOneSystemNoticeNotAnAssistantMessage )
{
    AI_RUNTIME_STREAM_EVENT event;
    event.m_RequestId = 17;
    event.m_ProviderRound = 1;
    event.m_Response.m_Title = wxS( "AI Provider" );
    event.m_Response.m_Outcome = AI_PROVIDER_OUTCOME::Failed;
    event.m_Response.m_Body = wxS( "HTTP 400: project not found or deleted." );
    event.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundFinished;
    auto items = AiAgentTimelineItemsAfterEvent( {}, event );
    BOOST_REQUIRE_EQUAL( items.size(), 1 );
    BOOST_CHECK( items.front().m_Status == AI_AGENT_TIMELINE_ITEM_STATUS::Failed );
    event.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse;
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), event );
    event.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse;
    items = AiAgentTimelineItemsAfterEvent( std::move( items ), event );
    BOOST_REQUIRE_EQUAL( items.size(), 2 );
    BOOST_CHECK( items.back().m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::System );
    BOOST_CHECK_EQUAL( items.back().m_Text, event.m_Response.m_Body );
    auto history = AiAgentTimelineItemsFromMessages( { { wxS( "runtime" ), event.m_Response.m_Body } } );
    BOOST_REQUIRE_EQUAL( history.size(), 1 );
    BOOST_CHECK( history.front().m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::System );
}


BOOST_AUTO_TEST_CASE( AgentPanelSendCurrentTextRendersTimelineBeforeContextSampling )
{
    const std::string source = readAiAgentPanelSource();
    const std::string sendBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::SendCurrentText()",
            "void AI_AGENT_PANEL::prepareAndRunPendingChatRequest(" );

    const size_t recordUser =
            sendBody.find( "RecordUserMessageForActiveChat( text )" );
    const size_t pendingRender = sendBody.find( "renderPendingChatRequest()" );
    const size_t deferredWork = sendBody.find( "m_ChatStartTimer.StartOnce" );
    const size_t consumeDraft = sendBody.find( "m_Input->Clear()" );

    BOOST_REQUIRE( recordUser != std::string::npos );
    BOOST_REQUIRE( pendingRender != std::string::npos );
    BOOST_REQUIRE( deferredWork != std::string::npos );
    BOOST_REQUIRE( consumeDraft != std::string::npos );
    BOOST_CHECK_LT( recordUser, consumeDraft );
    BOOST_CHECK_LT( consumeDraft, pendingRender );
    BOOST_CHECK_LT( pendingRender, deferredWork );
    BOOST_CHECK_EQUAL( sendBody.find( "contextSnapshotWithPanelState()" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( sendBody.find( "PrepareUserTextRequest(" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( sendBody.find( "wxTheApp->CallAfter" ),
                       std::string::npos );

    const std::string renderBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::renderPendingChatRequest()",
            "void AI_AGENT_PANEL::handlePreparedChatStreamEvent(" );

    BOOST_CHECK( renderBody.find( "m_TimelineHistory" ) != std::string::npos );
    BOOST_CHECK_EQUAL( renderBody.find( "m_Input" ), std::string::npos );
    BOOST_CHECK( renderBody.find( "m_StreamingTimelineItems" )
                 != std::string::npos );
    BOOST_CHECK( renderBody.find( "m_Timeline->Refresh()" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDefersChatStartLongEnoughForPendingTimelinePaint )
{
    const std::string source = readAiAgentPanelSource();
    const std::string sendBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::SendCurrentText()",
            "void AI_AGENT_PANEL::prepareAndRunPendingChatRequest(" );

    BOOST_CHECK( source.find( "CHAT_START_DEFER_MS" ) != std::string::npos );
    BOOST_CHECK( sendBody.find( "m_ChatStartTimer.StartOnce( CHAT_START_DEFER_MS )" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( sendBody.find( "m_ChatStartTimer.StartOnce( 1 )" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelEmptyTimelineKeepsChatWorkflowNeutral )
{
    wxString html = AiAgentTimelineHtml( {} );

    BOOST_CHECK( html.Contains( wxS( "Ask the Agent about the current board" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "previewed edit" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "route" ) ) );
    BOOST_CHECK( !html.Contains( wxS( "place" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesSuggestionRefreshSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<decltype( &AI_AGENT_PANEL::RefreshSuggestions )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesActionToolCallConfigurationSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::ConfigureActionToolCalls )> ) );

    BOOST_CHECK( ( std::is_invocable_v<
            decltype( &AI_AGENT_PANEL::ConfigureActionToolCalls ),
            AI_AGENT_PANEL*, std::function<AI_BOARD_VIEW_RESULT()>, AI_ACCEPT_APPLY_ADAPTER*, AI_SESSION_PREVIEW_SERVICE*,
            AI_SESSION_SHADOW_BOARD_SEEDER*, AI_SESSION_VALIDATION_SERVICE*,
            AI_AGENT_PANEL::CANVAS_INSPECTOR> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesSuggestionReviewConfigurationSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::ConfigureSuggestionReview )> ) );

    using Preview = AI_AGENT_PANEL::SUGGESTION_PREVIEW_HANDLER;
    using Accept = AI_AGENT_PANEL::SUGGESTION_ACCEPT_HANDLER;
    using Reject = AI_AGENT_PANEL::SUGGESTION_REJECT_HANDLER;

    BOOST_CHECK( ( std::is_invocable_v<
            decltype( &AI_AGENT_PANEL::ConfigureSuggestionReview ),
            AI_AGENT_PANEL*, Preview, Accept, Reject, std::function<void()>> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesSuggestionReviewCommands )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::PreviewLatestSuggestion )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::AcceptLatestSuggestion )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::RejectLatestSuggestion )> ) );
    BOOST_CHECK( !hasPendingChatSessionPreviewMember<AI_AGENT_PANEL>() );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesProviderRecoveryCommand )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::RecoverLatestProviderFailure )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesNextActionAgentToggleSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::SetNextActionAgentEnabled )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::NextActionAgentEnabled )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionUsesEventLoopDispatchWithoutTimer )
{
    const std::string source = readAiAgentPanelSource();
    const std::string enableBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::SetNextActionAgentEnabled( bool aEnabled )",
            "bool AI_AGENT_PANEL::NextActionAgentEnabled() const" );
    const std::string queueBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::QueueNextActionSemanticEvent(",
            "void AI_AGENT_PANEL::finishNextActionSuggestionUpdate(" );

    BOOST_CHECK_EQUAL( source.find( "m_NextActionPulseTimer" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "m_NextActionSemanticTimer" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( enableBody.find( "Start( 1500 )" ),
                       std::string::npos );
    BOOST_CHECK( queueBody.find( "CallAfter" ) != std::string::npos );
    BOOST_CHECK_EQUAL( queueBody.find( "StartOnce" ), std::string::npos );
    BOOST_CHECK_EQUAL( queueBody.find( "wxTimer" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesPreviewShortcutSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::HandlePreviewShortcut )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::HandlePreviewPointer )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesModelSettingsSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::ShowModelSettingsDialog )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelExposesSemanticSelfTestSurface )
{
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::SemanticUiTree )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::SemanticPanelStateRecord )> ) );
    BOOST_CHECK( ( std::is_member_function_pointer_v<
            decltype( &AI_AGENT_PANEL::InvokeSemanticUiAction )> ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelMapsToolStateToWorkspaceContext )
{
    BOOST_CHECK( AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND::RoutingTrack )
                 == AI_AGENT_WORKSPACE_CONTEXT_KIND::Routing );
    BOOST_CHECK( AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND::PlacingVia )
                 == AI_AGENT_WORKSPACE_CONTEXT_KIND::ViaPlacement );
    BOOST_CHECK( AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND::DrawingZone )
                 == AI_AGENT_WORKSPACE_CONTEXT_KIND::ZoneCreation );
    BOOST_CHECK( AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND::MovingSelection )
                 == AI_AGENT_WORKSPACE_CONTEXT_KIND::SelectionEdit );
    BOOST_CHECK( AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND::Idle )
                 == AI_AGENT_WORKSPACE_CONTEXT_KIND::General );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionTickTargetsActiveSemanticStates )
{
    AI_CONTEXT_SNAPSHOT routing;
    routing.m_EditorKind = AI_EDITOR_KIND::Pcb;
    routing.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    routing.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    BOOST_CHECK( !AiAgentSnapshotNeedsNextActionTick( routing ) );
    routing.m_ToolState.m_ModeContextJson = wxS( R"({"start":{"x":1,"y":2}})" );
    BOOST_CHECK( AiAgentSnapshotNeedsNextActionTick( routing ) );

    AI_CONTEXT_SNAPSHOT placing;
    placing.m_EditorKind = AI_EDITOR_KIND::Pcb;
    placing.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    placing.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    BOOST_CHECK( AiAgentSnapshotNeedsNextActionTick( placing ) );

    AI_CONTEXT_SNAPSHOT selectedFootprint;
    selectedFootprint.m_EditorKind = AI_EDITOR_KIND::Pcb;
    selectedFootprint.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    selectedFootprint.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Selecting;
    AI_OBJECT_REF footprint;
    footprint.m_Type = PCB_FOOTPRINT_T;
    selectedFootprint.m_SelectedObjects.push_back( footprint );
    BOOST_CHECK( AiAgentSnapshotNeedsNextActionTick( selectedFootprint ) );

    AI_CONTEXT_SNAPSHOT emptySelection = selectedFootprint;
    emptySelection.m_SelectedObjects.clear();
    BOOST_CHECK( !AiAgentSnapshotNeedsNextActionTick( emptySelection ) );

    AI_CONTEXT_SNAPSHOT panel;
    panel.m_EditorKind = AI_EDITOR_KIND::Pcb;
    panel.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    panel.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    AI_PANEL_STATE_RECORD panelState;
    panelState.m_Id = wxS( "board_setup.layers" );
    panelState.m_Title = wxS( "Board Setup" );
    panelState.m_FocusedControlId = wxS( "board_setup.layers.grid.r0.c1" );
    panelState.m_FocusedControlLabel = wxS( "Layer name" );
    panel.m_PanelStates.push_back( panelState );
    BOOST_CHECK( AiAgentSnapshotNeedsNextActionTick( panel ) );

    AI_CONTEXT_SNAPSHOT agentPanel;
    agentPanel.m_EditorKind = AI_EDITOR_KIND::Pcb;
    agentPanel.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    agentPanel.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    AI_PANEL_STATE_RECORD agentPanelState;
    agentPanelState.m_Id = wxS( "agent.panel" );
    agentPanelState.m_Title = wxS( "Agent" );
    agentPanelState.m_FocusedControlId = wxS( "agent.input" );
    agentPanelState.m_FocusedControlLabel = wxS( "Input" );
    agentPanel.m_PanelStates.push_back( agentPanelState );
    BOOST_CHECK( !AiAgentSnapshotNeedsNextActionTick( agentPanel ) );
    BOOST_CHECK( AiAgentNextActionTickFingerprint( agentPanel ).IsEmpty() );
    BOOST_CHECK( !wouldDispatch( agentPanel, wxEmptyString ) );

    AI_CONTEXT_SNAPSHOT idle;
    idle.m_EditorKind = AI_EDITOR_KIND::Pcb;
    idle.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    idle.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    BOOST_CHECK( !AiAgentSnapshotNeedsNextActionTick( idle ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionTickFingerprintTracksSemanticState )
{
    AI_CONTEXT_SNAPSHOT first;
    first.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_Version.m_DocumentRevision = 10;
    first.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    first.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"net\":\"GND\",\"layer\":\"F.Cu\","
                 "\"start\":{\"x\":1,\"y\":2},\"current_end\":{\"x\":9,\"y\":9},"
                 "\"cursor\":{\"x\":9,\"y\":9},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":100,\"height\":100}}" );

    AI_CONTEXT_SNAPSHOT second = first;
    second.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"net\":\"GND\",\"layer\":\"F.Cu\","
                 "\"start\":{\"x\":3,\"y\":4},\"current_end\":{\"x\":9,\"y\":9},"
                 "\"cursor\":{\"x\":9,\"y\":9},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":100,\"height\":100}}" );

    BOOST_CHECK( !AiAgentNextActionTickFingerprint( first ).IsEmpty() );
    BOOST_CHECK( AiAgentNextActionTickFingerprint( first )
                 != AiAgentNextActionTickFingerprint( second ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionTickFingerprintIgnoresCursorEndAndViewport )
{
    AI_CONTEXT_SNAPSHOT first;
    first.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_Version.m_DocumentRevision = 10;
    first.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    first.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"net\":\"GND\",\"layer\":\"F.Cu\","
                 "\"start\":{\"x\":1,\"y\":2},\"current_end\":{\"x\":9,\"y\":9},"
                 "\"cursor\":{\"x\":9,\"y\":9},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":100,\"height\":100}}" );

    AI_CONTEXT_SNAPSHOT second = first;
    second.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"net\":\"GND\",\"layer\":\"F.Cu\","
                 "\"start\":{\"x\":1,\"y\":2},\"current_end\":{\"x\":99,\"y\":99},"
                 "\"cursor\":{\"x\":99,\"y\":99},"
                 "\"viewport\":{\"x\":10,\"y\":20,\"width\":300,\"height\":400}}" );

    BOOST_REQUIRE( !AiAgentNextActionTickFingerprint( first ).IsEmpty() );
    BOOST_CHECK_EQUAL( AiAgentNextActionTickFingerprint( first ),
                       AiAgentNextActionTickFingerprint( second ) );
    BOOST_CHECK( !wouldDispatch(
            second, AiAgentNextActionTickFingerprint( first ) ) );
}


BOOST_AUTO_TEST_CASE( FootprintSelectionFingerprintIgnoresPointerAndUsesObjectIdentity )
{
    AI_CONTEXT_SNAPSHOT first;
    first.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Selecting;
    first.m_ToolState.m_ActiveActionName = wxS( "common.Interactive.selected" );
    first.m_SelectedObjects.emplace_back( KIID(), PCB_FOOTPRINT_T, wxS( "U3" ) );
    first.m_ToolState.m_ModeContextJson = wxS( R"({"mode":"selecting","cursor":{"x":1}})" );
    auto same = first;
    same.m_ToolState.m_ActiveActionName = wxS( "pcbnew.InteractiveRouter.SingleTrack" );
    same.m_ToolState.m_ModeContextJson = wxS( R"({"mode":"selecting","cursor_region":{"x":2}})" );
    const wxString original = AiAgentNextActionTickFingerprint( first );
    BOOST_REQUIRE( !original.empty() );
    BOOST_CHECK_EQUAL( original, AiAgentNextActionTickFingerprint( same ) );
    same.m_SelectedObjects.front().m_Uuid = KIID();
    BOOST_CHECK( original != AiAgentNextActionTickFingerprint( same ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionTickFingerprintIgnoresViewRevision )
{
    AI_CONTEXT_SNAPSHOT first;
    first.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_Version.m_DocumentRevision = 10;
    first.m_Version.m_SelectionRevision = 4;
    first.m_Version.m_ViewRevision = 20;
    first.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    first.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"start\":{\"x\":1,\"y\":2}}" );

    AI_CONTEXT_SNAPSHOT viewChanged = first;
    viewChanged.m_Version.m_ViewRevision = 21;

    const wxString fingerprint = AiAgentNextActionTickFingerprint( first );
    BOOST_REQUIRE( !fingerprint.IsEmpty() );
    BOOST_CHECK_EQUAL( AiAgentNextActionTickFingerprint( viewChanged ),
                       fingerprint );
    BOOST_CHECK( !wouldDispatch( viewChanged, fingerprint ) );

    AI_CONTEXT_SNAPSHOT boardChanged = first;
    ++boardChanged.m_Version.m_DocumentRevision;
    BOOST_CHECK( AiAgentNextActionTickFingerprint( boardChanged ) != fingerprint );

    AI_CONTEXT_SNAPSHOT selectionChanged = first;
    ++selectionChanged.m_Version.m_SelectionRevision;
    BOOST_CHECK( AiAgentNextActionTickFingerprint( selectionChanged ) != fingerprint );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionActivityUsesSemanticBoundariesOnly )
{
    AI_ACTIVITY_RECORD activity;

    for( const wxString& action :
         { wxS( "mouse.move" ), wxS( "cursor.move" ),
           wxS( "common.Control.zoomIn" ), wxS( "common.Control.zoomFitScreen" ),
           wxS( "common.Control.undoZoom" ), wxS( "common.Control.redoZoom" ),
           wxS( "common.Control.panLeft" ) } )
    {
        activity.m_ActionName = action;
        BOOST_TEST_CONTEXT( action.ToStdString() )
        {
            BOOST_CHECK( !AiAgentActivityIsNextActionSemanticBoundary( activity ) );
        }
    }

    for( const wxString& action :
         { wxS( "mouse.click" ), wxS( "pcbnew.Route.routeSingleTrack" ),
           wxS( "pcbnew.InteractiveDrawing.via" ),
           wxS( "common.Interactive.selected" ),
           wxS( "common.Interactive.moved" ) } )
    {
        activity.m_ActionName = action;
        BOOST_TEST_CONTEXT( action.ToStdString() )
        {
            BOOST_CHECK( AiAgentActivityIsNextActionSemanticBoundary( activity ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionTickFingerprintIgnoresPlacementCursorRegion )
{
    AI_CONTEXT_SNAPSHOT first;
    first.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_Version.m_DocumentRevision = 10;
    first.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    first.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    first.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"placing_via\",\"layer\":\"F.Cu\","
                 "\"cursor\":{\"x\":10,\"y\":20},"
                 "\"cursor_region\":{\"x\":0,\"y\":0,\"width\":100,\"height\":100},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":500,\"height\":300}}" );

    AI_CONTEXT_SNAPSHOT second = first;
    second.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"placing_via\",\"layer\":\"F.Cu\","
                 "\"cursor\":{\"x\":200,\"y\":300},"
                 "\"cursor_region\":{\"x\":200,\"y\":300,\"width\":100,\"height\":100},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":500,\"height\":300}}" );

    const wxString firstFingerprint = AiAgentNextActionTickFingerprint( first );
    BOOST_REQUIRE( !firstFingerprint.IsEmpty() );
    BOOST_CHECK_EQUAL( AiAgentNextActionTickFingerprint( second ),
                       firstFingerprint );
    BOOST_CHECK( !wouldDispatch( second, firstFingerprint ) );

    AI_CONTEXT_SNAPSHOT zone = first;
    zone.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::DrawingZone;
    zone.m_ToolState.m_ActiveActionName = wxS( "pcbnew.InteractiveDrawing.drawZone" );
    zone.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"drawing_zone\",\"layer\":\"F.Cu\","
                 "\"cursor\":{\"x\":10,\"y\":20},"
                 "\"cursor_region\":{\"x\":0,\"y\":0,\"width\":100,\"height\":100},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":500,\"height\":300}}" );

    AI_CONTEXT_SNAPSHOT movedZone = zone;
    movedZone.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"drawing_zone\",\"layer\":\"F.Cu\","
                 "\"cursor\":{\"x\":200,\"y\":300},"
                 "\"cursor_region\":{\"x\":200,\"y\":300,\"width\":100,\"height\":100},"
                 "\"viewport\":{\"x\":0,\"y\":0,\"width\":500,\"height\":300}}" );

    BOOST_CHECK_EQUAL( AiAgentNextActionTickFingerprint( movedZone ),
                       AiAgentNextActionTickFingerprint( zone ) );
}


BOOST_AUTO_TEST_CASE( RoutingSlotRejectsPreviousAttemptAtTheSamePadButSurvivesHover )
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    auto keys = [&]( int slot, int hoverX )
    {
        nlohmann::json mode = { { "routing_slot", slot }, { "net", "GND" }, { "layer", "F.Cu" },
                                { "start", { { "x", 50 }, { "y", 100 } } },
                                { "current_end", { { "x", hoverX }, { "y", 100 } } } };
        snapshot.m_ToolState.m_ModeContextJson = wxString::FromUTF8( mode.dump() );
        return std::make_pair( AiAgentNextActionTickFingerprint( snapshot ),
                AiNextActionContextVersionFromSnapshot( snapshot, 7 ).DependencyFingerprint() );
    };
    const auto first = keys( 1, 10 ), moved = keys( 1, 20 ), restarted = keys( 3, 20 );
    BOOST_CHECK( first == moved );
    BOOST_CHECK( first.first != restarted.first );
    BOOST_CHECK( first.second != restarted.second );
    BOOST_CHECK( AiAgentNextActionSlotChange( first.first, restarted.first, true )
                 == AI_NEXT_ACTION_SLOT_CHANGE::Supersede );
}


BOOST_AUTO_TEST_CASE( DrawingGestureBindsSchedulingAndAcceptanceToFixedPointsNotMotion )
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_Version.m_DocumentRevision = 17;
    snapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::DrawingShape;
    auto keys = [&]( const wxString& mode )
    {
        snapshot.m_ToolState.m_ModeContextJson = mode;
        return std::make_pair( AiAgentNextActionTickFingerprint( snapshot ),
                AiNextActionContextVersionFromSnapshot( snapshot, 11 ).DependencyFingerprint() );
    };
    auto armed = keys( wxS( R"({"gesture":8,"shape_type":"rectangle","width":100,"layer":"F.SilkS"})" ) );
    BOOST_REQUIRE( !armed.first.empty() );
    BOOST_CHECK( keys( wxS( R"({"gesture":8,"shape_type":"rectangle","width":100,"layer":"F.SilkS","cursor_region":{"x":94}})" ) ) == armed );
    auto fixed = keys( wxS( R"({"gesture":8,"shape_type":"rectangle","width":100,"layer":"F.SilkS","fixed_start":{"x":10,"y":20}})" ) );
    BOOST_CHECK( fixed.first != armed.first && fixed.second != armed.second );
    auto next = keys( wxS( R"({"gesture":9,"shape_type":"rectangle","width":100,"layer":"F.SilkS","fixed_start":{"x":10,"y":20}})" ) );
    BOOST_CHECK( next.first != fixed.first && next.second != fixed.second );
}


BOOST_AUTO_TEST_CASE( PendingFootprintPoseBindsSchedulingAndAcceptanceNotPointerMotion )
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingFootprint;
    auto keys = [&]( const char* uuid, const char* layer, int angle, int cursor )
    {
        nlohmann::json mode = { { "pending_footprint", { { "uuid", uuid },
                    { "layer", layer }, { "orientation_degrees", angle } } },
                { "cursor", { { "x", cursor }, { "y", cursor } } } };
        snapshot.m_ToolState.m_ModeContextJson = wxString::FromUTF8( mode.dump() );
        return std::make_pair( AiAgentNextActionTickFingerprint( snapshot ),
                AiNextActionContextVersionFromSnapshot( snapshot, 7 ).DependencyFingerprint() );
    };
    const auto attached = keys( "a", "F.Cu", 0, 0 );
    BOOST_REQUIRE( !attached.first.empty() );
    BOOST_CHECK( keys( "a", "F.Cu", 0, 10 ) == attached );
    for( const auto& changed : { keys( "b", "F.Cu", 0, 0 ), keys( "a", "B.Cu", 0, 0 ),
                                 keys( "a", "F.Cu", 90, 0 ) } )
        BOOST_CHECK( changed.first != attached.first && changed.second != attached.second );
    snapshot.m_ToolState.m_ModeContextJson = wxS( "{}" );
    BOOST_CHECK( AiAgentNextActionTickFingerprint( snapshot ).empty() );
    BOOST_CHECK( AiNextActionContextVersionFromSnapshot( snapshot, 7 ).DependencyFingerprint()
                 != attached.second );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotRepeatUnchangedActiveToolFingerprints )
{
    AI_CONTEXT_SNAPSHOT routing;
    routing.m_EditorKind = AI_EDITOR_KIND::Pcb;
    routing.m_Version.m_DocumentRevision = 10;
    routing.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    routing.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    routing.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"routing_track\",\"start\":{\"x\":1,\"y\":2}}" );

    const wxString routingFingerprint =
            AiAgentNextActionTickFingerprint( routing );
    BOOST_REQUIRE( !routingFingerprint.IsEmpty() );
    BOOST_CHECK( !wouldDispatch( routing,
                                                    routingFingerprint ) );

    AI_CONTEXT_SNAPSHOT placing = routing;
    placing.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    placing.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"placing_via\",\"position\":{\"x\":1,\"y\":2}}" );

    const wxString placingFingerprint =
            AiAgentNextActionTickFingerprint( placing );
    BOOST_REQUIRE( !placingFingerprint.IsEmpty() );
    BOOST_CHECK( !wouldDispatch( placing,
                                                    placingFingerprint ) );

    AI_CONTEXT_SNAPSHOT panel;
    panel.m_EditorKind = AI_EDITOR_KIND::Pcb;
    panel.m_Version.m_DocumentRevision = 10;
    panel.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    panel.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    AI_PANEL_STATE_RECORD panelState;
    panelState.m_Id = wxS( "board_setup.layers" );
    panelState.m_Title = wxS( "Board Setup" );
    panelState.m_FocusedControlId = wxS( "board_setup.layers.grid.r0.c1" );
    panelState.m_FocusedControlLabel = wxS( "Layer name" );
    panel.m_PanelStates.push_back( panelState );

    const wxString panelFingerprint = AiAgentNextActionTickFingerprint( panel );
    BOOST_REQUIRE( !panelFingerprint.IsEmpty() );
    BOOST_CHECK( !wouldDispatch( panel,
                                                    panelFingerprint ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotPollAfterEmptyNextActionResult )
{
    const std::string source = readAiAgentPanelSource();
    const std::string finishBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::finishNextActionSuggestionUpdate(",
            "bool AI_AGENT_PANEL::nextActionSuggestionUpdateInFlight() const" );

    BOOST_CHECK_EQUAL( source.find( "NEXT_ACTION_RETRY_AFTER_EMPTY_MS" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "scheduleNextActionRetryAfterEmptyResult" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "m_LastNextActionEmptyRetryFingerprint" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "agent.next_action.empty_retry" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( finishBody.find( "StartOnce" ), std::string::npos );
    BOOST_CHECK_EQUAL( finishBody.find( "scheduleNextAction" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsWorkspaceContextTitlesAndSuggestionSummary )
{
    BOOST_CHECK_EQUAL( AiAgentWorkspaceContextTitle( AI_AGENT_WORKSPACE_CONTEXT_KIND::Routing ),
                       wxString( wxS( "Routing" ) ) );
    BOOST_CHECK_EQUAL( AiAgentWorkspaceContextTitle( AI_AGENT_WORKSPACE_CONTEXT_KIND::ViaPlacement ),
                       wxString( wxS( "Via placement" ) ) );

    AI_SUGGESTION_RECORD suggestion;
    suggestion.m_Id = 7;
    suggestion.m_Status = AI_SUGGESTION_STATUS::Previewing;
    suggestion.m_Title = wxS( "Preview next via" );
    suggestion.m_ContextKind = wxS( "routing" );

    wxString summary = AiAgentSuggestionSummary( suggestion );
    BOOST_CHECK( summary.Contains( wxS( "#7" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "Previewing" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "[routing]" ) ) );
    BOOST_CHECK( summary.Contains( wxS( "Preview next via" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsComposerStatusLifecycle )
{
    AI_AGENT_COMPOSER_STATUS_VIEW view;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Ask about the current board" ) ) );

    view.m_InputHasText = true;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Ready to send" ) ) );

    view.m_ChatAgentBusy = true;
    view.m_LatestRequestId = 7;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Agent thinking" ) ) );

    view.m_ChatAgentBusy = false;
    view.m_LatestRequestId = 0;
    view.m_InputHasText = false;
    view.m_NextActionAgentEnabled = true;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Next Action Agent on" ) ) );

    view.m_NextActionAgentBusy = true;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Next Action Agent thinking" ) ) );

    view.m_NextActionAgentBusy = false;
    view.m_HasActiveSuggestion = true;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Preview ready" ) ) );

    view.m_LatestRequestId = 7;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Last response #7" ) ) );

    view.m_LastRequestCancelled = true;
    BOOST_CHECK_EQUAL( AiAgentComposerStatusText( view ),
                       wxString( wxS( "Stopped request #7" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelQueuesNextActionUpdatesAsAsyncWork )
{
    AI_AGENT_NEXT_ACTION_UPDATE_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasContextProvider = true;

    BOOST_CHECK( AiAgentNextActionUpdateAction( view )
                 == AI_AGENT_NEXT_ACTION_UPDATE_ACTION::QueueAsync );

    view.m_UpdateInFlight = true;
    BOOST_CHECK( AiAgentNextActionUpdateAction( view )
                 == AI_AGENT_NEXT_ACTION_UPDATE_ACTION::DropWhileBusy );

    view.m_UpdateInFlight = false;
    view.m_NextActionAgentEnabled = false;
    BOOST_CHECK( AiAgentNextActionUpdateAction( view )
                 == AI_AGENT_NEXT_ACTION_UPDATE_ACTION::Ignore );

    view.m_NextActionAgentEnabled = true;
    view.m_HasContextProvider = false;
    BOOST_CHECK( AiAgentNextActionUpdateAction( view )
                 == AI_AGENT_NEXT_ACTION_UPDATE_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionQueueUsesConfiguredModelRuntime )
{
    const std::string source = readAiAgentPanelSource();

    BOOST_CHECK_EQUAL( source.find( "AI_AGENT_PANEL_MODEL workerModel" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "immediateNextActionCandidate(" ),
                       std::string::npos );
    BOOST_CHECK( source.find( "model->UpdateNextActionSuggestionsIfEnabled" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelWrapsNextActionNativeServicesForMainThread )
{
    const std::string source = readAiAgentPanelSource();
    const std::string header =
            readRepoRelativeFile( "include/kisurf/ai/ai_agent_panel.h" );
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK( configureBody.find(
            "AI_MARSHALLED_SESSION_PREVIEW_SERVICE" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find(
            "AI_MARSHALLED_SESSION_VALIDATION_SERVICE" )
                 != std::string::npos );
    BOOST_CHECK( header.find(
            "m_MarshalledNextActionShadowBoardSeeder" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find(
            "AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find(
            "nextActionShadowBoardSeeder" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find(
            "m_Model->ConfigureNextActionServices( nextActionPreviewService,"
            )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find( "wxThread::IsMain()" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotInstallRequestExecutionBoundary )
{
    const std::string source = readAiAgentPanelSource();
    const std::string header =
            readRepoRelativeFile( "include/kisurf/ai/ai_agent_panel.h" );
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK_EQUAL( header.find( "m_MarshalledChatExecutionBoundary" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "SetExecutionBoundary" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "AI_EXECUTION_REVERT_SERVICE" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( PcbEditFrameForwardsWorkspacePreviewShortcutEventsToAgentPanel )
{
    const std::string source = readRepoRelativeFile( "pcbnew/pcb_edit_frame.cpp" );
    const std::string body = sourceFunctionBody(
            source,
            "bool PCB_EDIT_FRAME::TryBefore( wxEvent& aEvent )",
            "void PCB_EDIT_FRAME::detachTextVarTracker()" );

    BOOST_CHECK( body.find( "wxEVT_CHAR || eventType == wxEVT_CHAR_HOOK" )
                 != std::string::npos );
    BOOST_CHECK( body.find( "keyEvent.GetModifiers() != wxMOD_NONE" )
                 != std::string::npos );
    BOOST_CHECK( body.find(
            "aiWindowIsOrContains( m_agentPanel, wxWindow::FindFocus() )" )
                 != std::string::npos );
    BOOST_CHECK( body.find(
            "m_agentPanel->HandlePreviewShortcut( keyEvent.GetKeyCode(), hasModifier," )
                 != std::string::npos );
    BOOST_CHECK( body.find( "isAiPreviewPointerDownEvent( eventType )" )
                 != std::string::npos );
    BOOST_CHECK( body.find( "m_agentPanel->HandlePreviewPointer(" )
                 != std::string::npos );
    BOOST_CHECK( body.find( "return PCB_BASE_EDIT_FRAME::TryBefore( aEvent );" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelInstallsRegistryExecutorForRuntimeTools )
{
    const std::string source = readAiAgentPanelSource();
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK( configureBody.find( "std::make_unique<AI_TOOL_REGISTRY>" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find( "std::make_unique<AI_TOOL_EXECUTOR>" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "SetExecutionBoundary" ),
                       std::string::npos );
    BOOST_CHECK( configureBody.find( "m_Model->SetToolExecutor( m_ToolExecutor.get() )" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelRegistersRuntimeToolsWithParameterSchemas )
{
    const std::string source = readAiAgentPanelSource();
    const std::string sessionToolSource = readAiSessionToolCallHandlerSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );

    BOOST_CHECK( sessionToolSource.find( "expectedSessionArgumentsJson( const wxString& aToolName )" )
                 != std::string::npos );
    BOOST_CHECK( sessionToolSource.find( "KISURF_AI_SCRIPT_TOOL_CONTRACT::RunScriptParametersJson" )
                 != std::string::npos );
    BOOST_CHECK( sessionToolSource.find( "\"current_board\", true, DEFAULT_SCRIPT_OPERATION_LIMIT" )
                 != std::string::npos );
    BOOST_CHECK( sessionToolSource.find( "kisurf_run_atomic_operation" )
                 == std::string::npos );
    BOOST_CHECK( sessionToolSource.find( "AI_SESSION_RUNTIME_TOOL" )
                 != std::string::npos );
    BOOST_CHECK( registerBody.find( "RegisterChatSessionRuntimeTools" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotExposeBroadEditorActionTools )
{
    const std::string source = readAiAgentPanelSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );

    BOOST_CHECK_EQUAL( registerBody.find( "std::make_unique<AI_EDITOR_ACTION_TOOL>" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find( "AI_EDITOR_ACTION_TOOL_MODE::Run" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find( "AI_EDITOR_ACTION_TOOL_MODE::Check" ),
                       std::string::npos );
    BOOST_CHECK( registerBody.find( "std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find(
                               "registerHandlerBackedTool(\n"
                               "                aRegistry, aHandler, wxS( \"kisurf_run_action\" )" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find(
                               "registerHandlerBackedTool(\n"
                               "                aRegistry, aHandler, wxS( \"kisurf_check_action\" )" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelRegistersSemanticToolsAsNativeToolClasses )
{
    const std::string source = readAiAgentPanelSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );

    BOOST_CHECK( registerBody.find( "std::make_unique<AI_BOARD_VIEW_TOOL>" ) != std::string::npos );
    BOOST_CHECK( registerBody.find( "std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find( "registerHandlerBackedTool(\n"
                                          "            aRegistry, aHandler, wxS( \"kisurf_get_board_view\" )" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find(
                               "registerHandlerBackedTool(\n"
                               "            aRegistry, aHandler, wxS( \"kisurf_invoke_semantic_ui_action\" )" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( SchematicWorkspaceSnapshotsDoNotCaptureTheCanvas )
{
    const auto frame = readRepoRelativeFile( "eeschema/sch_edit_frame.cpp" );
    const auto workspace = sourceFunctionBody( frame, "new AI_AGENT_PANEL(", "ConfigureActionToolCalls(" );
    BOOST_REQUIRE( workspace.find( "BuildSnapshot()" ) != std::string::npos );
    BOOST_CHECK( workspace.find( "VisualSnapshot" ) == std::string::npos );
    BOOST_CHECK( workspace.find( "GetCanvas(" ) == std::string::npos );
    const auto tools = sourceFunctionBody( frame, "ConfigureActionToolCalls(", "ConfigureSuggestionReview(" );
    BOOST_CHECK( tools.find( "CaptureAiVisualSnapshotFromCanvas(" ) != std::string::npos );
}

BOOST_AUTO_TEST_CASE( AgentPanelRegistersExecutionInspectionTool )
{
    const std::string source = readAiAgentPanelSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK( registerBody.find( "std::make_unique<AI_EXECUTION_INSPECT_TOOL>" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find( "m_ToolActivityLog" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotRegisterExecutionRevertTool )
{
    const std::string source = readAiAgentPanelSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK_EQUAL(
            registerBody.find( "std::make_unique<AI_EXECUTION_REVERT_TOOL>" ),
            std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "AI_EXECUTION_REVERT_SERVICE" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelRegistersSessionToolsAsNativeToolClasses )
{
    const std::string source = readAiAgentPanelSource();
    const std::string registerBody = sourceFunctionBody(
            source,
            "void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry,",
            "wxString suggestionStatusText(" );

    BOOST_CHECK( registerBody.find( "RegisterChatSessionRuntimeTools" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find( "AI_HANDLER_BACKED_TOOL" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( registerBody.find( "registerHandlerBackedTool" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotRouteActionToolsThroughLegacyHandler )
{
    const std::string source = readAiAgentPanelSource();
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK_EQUAL( configureBody.find( "AI_ACTION_TOOL_CALL_HANDLER" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "actionHandler->SetFallbackActions" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "dispatcher->AddHandler( std::move( actionHandler ) )" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotRouteSessionToolsThroughLegacyDispatcher )
{
    const std::string source = readAiAgentPanelSource();
    const std::string configureBody = sourceFunctionBody(
            source,
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(",
            "void AI_AGENT_PANEL::ConfigureSuggestionReview(" );

    BOOST_CHECK_EQUAL( configureBody.find(
                               "std::make_unique<AI_TOOL_CALL_DISPATCHER>" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "dispatcher->AddHandler" ),
                       std::string::npos );
    BOOST_CHECK( configureBody.find(
                         "std::make_unique<AI_SESSION_TOOL_CALL_HANDLER>" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find( "m_ToolCallHandler = std::move( sessionHandler )" )
                 != std::string::npos );
    BOOST_CHECK( configureBody.find( "*m_ToolCallHandler" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( configureBody.find( "m_Model->SetToolCallHandler" ),
                       std::string::npos );
    BOOST_CHECK( configureBody.find( "m_Model->SetToolExecutor" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSemanticStatusReflectsNextActionWorkInFlight )
{
    const std::string source = readAiAgentPanelSource();
    const std::string semanticBody = sourceFunctionBody(
            source, "AI_SEMANTIC_UI_TREE AI_AGENT_PANEL::SemanticUiTree() const",
            "AI_PANEL_STATE_RECORD AI_AGENT_PANEL::SemanticPanelStateRecord() const" );

    BOOST_CHECK( semanticBody.find(
            "view.m_NextActionBusy = nextActionSuggestionUpdateInFlight()" )
                 != std::string::npos );
    BOOST_CHECK( semanticBody.find(
            "status.m_NextActionAgentBusy = view.m_NextActionBusy" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSemanticUiTreeDoesNotRequestPanelStateSnapshot )
{
    const std::string source = readAiAgentPanelSource();
    const std::string semanticBody = sourceFunctionBody(
            source, "AI_SEMANTIC_UI_TREE AI_AGENT_PANEL::SemanticUiTree() const",
            "AI_PANEL_STATE_RECORD AI_AGENT_PANEL::SemanticPanelStateRecord() const" );

    BOOST_CHECK_EQUAL( semanticBody.find( "contextSnapshotWithPanelState()" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelRecordActivityOnlyQueuesSemanticBoundaryWork )
{
    const std::string source = readAiAgentPanelSource();
    const std::string body = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::RecordActivity( AI_ACTIVITY_RECORD aRecord )",
            "void AI_AGENT_PANEL::updateModeControls()" );

    BOOST_CHECK_EQUAL( body.find( "contextSnapshotWithPanelState" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( body.find( "AiAgentSnapshotNeedsNextActionTick" ),
                       std::string::npos );
    BOOST_CHECK( body.find( "AiAgentActivityIsNextActionSemanticBoundary" )
                 != std::string::npos );
    BOOST_CHECK( body.find( "QueueNextActionSemanticEvent" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( body.find( "ExpireActiveSuggestions" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSamplesContextOnlyAfterSemanticEventDispatch )
{
    const std::string source = readAiAgentPanelSource();
    const std::string queueBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::QueueNextActionSemanticEvent(",
            "void AI_AGENT_PANEL::resumeDeferredNextActionSemanticEvent()" );
    const std::string eventBody = sourceFunctionBody(
            source, "bool AI_AGENT_PANEL::HandleNextActionSemanticEvent( const wxString& aReason )",
            "void AI_AGENT_PANEL::RefreshTimeline()" );

    BOOST_CHECK_EQUAL( queueBody.find( "contextSnapshotWithPanelState" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( queueBody.find( "m_Generation.fetch_add" ), std::string::npos );
    BOOST_CHECK( eventBody.find( "baseContextSnapshot( AI_WORKSPACE_CAPTURE::Event" ) != std::string::npos );
    BOOST_CHECK( eventBody.find( "AiAgentNextActionSlotChange" ) < eventBody.find( "m_Generation.fetch_add" ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelNextActionAgentIsSemanticEventDriven )
{
    const std::string source = readAiAgentPanelSource();
    const std::string enableBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::SetNextActionAgentEnabled( bool aEnabled )",
            "bool AI_AGENT_PANEL::NextActionAgentEnabled() const" );
    const std::string recordBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::RecordActivity( AI_ACTIVITY_RECORD aRecord )",
            "void AI_AGENT_PANEL::updateModeControls()" );

    BOOST_CHECK_EQUAL( enableBody.find( "Start( 1500" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "m_NextActionSemanticTimer" ),
                       std::string::npos );
    BOOST_CHECK( recordBody.find( "QueueNextActionSemanticEvent" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( recordBody.find( "queueNextActionSuggestionUpdate" ),
                       std::string::npos );

    const std::string queueBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::QueueNextActionSemanticEvent(",
            "void AI_AGENT_PANEL::finishNextActionSuggestionUpdate(" );

    BOOST_CHECK( queueBody.find( "CallAfter" ) != std::string::npos );
    BOOST_CHECK_EQUAL( queueBody.find( "StartOnce" ), std::string::npos );
    BOOST_CHECK_EQUAL( queueBody.find( "empty_retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "ShouldContinueNextActionIdlePulse" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "PulseNextActionAgent" ),
                       std::string::npos );
    BOOST_CHECK( source.find( "HandleNextActionSemanticEvent" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSemanticEventQueuesRuntimeUpdate )
{
    const std::string source = readAiAgentPanelSource();
    const std::string eventBody = sourceFunctionBody(
            source, "bool AI_AGENT_PANEL::HandleNextActionSemanticEvent( const wxString& aReason )",
            "void AI_AGENT_PANEL::RefreshTimeline()" );

    BOOST_CHECK( eventBody.find( "queueNextActionSuggestionUpdate" )
                 != std::string::npos );
    BOOST_CHECK( eventBody.find( "m_Model->RecordActivity" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( eventBody.find( "\n    RecordActivity( std::move( record ) );" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSemanticEventWithdrawsPreviousSuggestionBeforeDispatch )
{
    const std::string source = readAiAgentPanelSource();
    const std::string eventBody = sourceFunctionBody(
            source, "bool AI_AGENT_PANEL::HandleNextActionSemanticEvent( const wxString& aReason )",
            "void AI_AGENT_PANEL::RefreshTimeline()" );

    const std::string withdraw = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::expireWorkspaceSuggestions()",
            "void AI_AGENT_PANEL::SetNextActionAgentEnabled(" );
    BOOST_REQUIRE_NE( withdraw.find( "m_Model->ExpireActiveSuggestions()" ), std::string::npos );
    BOOST_REQUIRE_NE( withdraw.find( "m_WithdrawPreview()" ), std::string::npos );
    const size_t expirePos = eventBody.find( "expireWorkspaceSuggestions()",
                                             eventBody.find( "case AI_NEXT_ACTION_SLOT_CHANGE::Dispatch" ) );
    const size_t dispatchPos = eventBody.find( "queueNextActionSuggestionUpdate" );
    const std::string queue = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::QueueNextActionSemanticEvent(",
            "void AI_AGENT_PANEL::resumeDeferredNextActionSemanticEvent(" );
    BOOST_CHECK_EQUAL( queue.find( "LatestActiveSuggestionId" ), std::string::npos );

    BOOST_REQUIRE( expirePos != std::string::npos );
    BOOST_REQUIRE( dispatchPos != std::string::npos );
    BOOST_CHECK_LT( expirePos, dispatchPos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotReopenARejectedSlot )
{
    const std::string source = readAiAgentPanelSource();
    const std::string acceptBody = sourceFunctionBody(
            source, "bool AI_AGENT_PANEL::AcceptLatestSuggestion()",
            "bool AI_AGENT_PANEL::RejectLatestSuggestion()" );
    const std::string rejectBody = sourceFunctionBody(
            source, "bool AI_AGENT_PANEL::RejectLatestSuggestion()",
            "bool AI_AGENT_PANEL::HandlePreviewShortcut" );

    BOOST_CHECK( acceptBody.find( "m_LastNextActionTickFingerprint.Clear()" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( rejectBody.find( "m_LastNextActionTickFingerprint.Clear()" ), std::string::npos );
    BOOST_CHECK_EQUAL( acceptBody.find( "QueueNextActionSemanticEvent" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( rejectBody.find( "QueueNextActionSemanticEvent" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDoesNotAutoAcceptPendingChatSessionWhenResponseFinishes )
{
    const std::string source = readAiAgentPanelSource();
    const std::string finishBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::runPreparedChatRequest(",
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(" );

    BOOST_CHECK( finishBody.find(
            "autoAcceptCompletedChatSession()" ) == std::string::npos );
    BOOST_CHECK( finishBody.find(
            "AI_RUNTIME_STREAM_EVENT finalEvent" ) == std::string::npos );
    BOOST_CHECK( finishBody.find(
            "model->FinishPreparedChatRequest( std::move( state )," )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelStopInvalidatesInFlightChatGeneration )
{
    const std::string source = readAiAgentPanelSource();
    const std::string stopBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::OnStop( wxCommandEvent& aEvent )",
            "void AI_AGENT_PANEL::OnChatStartTimer(" );

    BOOST_CHECK( stopBody.find( "m_ChatStartTimer.Stop()" ) != std::string::npos );
    BOOST_CHECK( stopBody.find( "m_ChatSendState->m_Generation.fetch_add( 1 )" )
                 != std::string::npos );
    BOOST_CHECK( stopBody.find( "m_ChatSendInFlight = false" )
                 != std::string::npos );
    BOOST_CHECK( stopBody.find( "m_StreamingTimelineItems.push_back" )
                 != std::string::npos );
    BOOST_CHECK( stopBody.find( "commitStreamingTimeline()" )
                 != std::string::npos );
    BOOST_CHECK( stopBody.find( "m_DeferredChatText.clear()" )
                 != std::string::npos );
    BOOST_CHECK( stopBody.find( "m_Model->CancelActiveChatRequest()" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelDropsStaleChatThreadResultWithoutRecordingMessages )
{
    const std::string source = readAiAgentPanelSource();
    const std::string finishBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::runPreparedChatRequest(",
            "void AI_AGENT_PANEL::ConfigureActionToolCalls(" );

    const size_t staleGate = finishBody.find(
            "if( !panelAlive || !generationCurrent )" );
    const size_t discard = finishBody.find(
            "model->DiscardPreparedChatRequest( std::move( state )" );
    const size_t finish = finishBody.find(
            "model->FinishPreparedChatRequest( std::move( state )," );

    BOOST_REQUIRE( staleGate != std::string::npos );
    BOOST_REQUIRE( discard != std::string::npos );
    BOOST_REQUIRE( finish != std::string::npos );
    BOOST_CHECK_LT( staleGate, finish );
    BOOST_CHECK_LT( discard, finish );
}


BOOST_AUTO_TEST_CASE( AgentPanelStartNewChatDoesNotRejectChatSessionPreview )
{
    const std::string source = readAiAgentPanelSource();
    const std::string startBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::StartNewChat()",
            "void AI_AGENT_PANEL::SendCurrentText()" );

    BOOST_CHECK_EQUAL( startBody.find( "rejectActiveChatSession" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( startBody.find( "HasPendingChatSessionPreview" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelSemanticViewDoesNotExposeChatSessionReview )
{
    const std::string source = readAiAgentPanelSource();
    const std::string semanticBody = sourceFunctionBody(
            source, "AI_SEMANTIC_UI_TREE AI_AGENT_PANEL::SemanticUiTree() const",
            "AI_PANEL_STATE_RECORD AI_AGENT_PANEL::SemanticPanelStateRecord() const" );
    const std::string modeBody = sourceFunctionBody(
            source, "void AI_AGENT_PANEL::updateModeControls()",
            "void AI_AGENT_PANEL::updateComposerStatus()" );

    BOOST_CHECK_EQUAL( semanticBody.find( "pendingChatSessionPreview" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( modeBody.find( "pendingChatSessionPreview" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( modeBody.find( "m_PreviewButton" ), std::string::npos );
    BOOST_CHECK_EQUAL( modeBody.find( "m_AcceptButton" ), std::string::npos );
    BOOST_CHECK_EQUAL( modeBody.find( "m_RejectButton" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( AgentPanelMapsNextActionPreviewShortcuts )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = true;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_TAB )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_RETURN )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_NUMPAD_ENTER )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_ESCAPE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject );
}


BOOST_AUTO_TEST_CASE( AgentPanelIgnoresPreviewShortcutsWithoutNextActionSuggestion )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = false;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_TAB )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_ESCAPE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );

    view.m_NextActionAgentEnabled = false;
    view.m_HasActiveSuggestion = true;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_TAB )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_ESCAPE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelIgnoresUnrelatedPreviewShortcutKeys )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = true;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, 'A' )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_SPACE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelIgnoresPreviewShortcutsInsideChatPanel )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = true;
    view.m_FocusInsideAgentPanel = true;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_TAB )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_ESCAPE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelIgnoresPreviewShortcutsWithModifiers )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = true;
    view.m_HasModifier = true;

    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_TAB )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_RETURN )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
    BOOST_CHECK( AiAgentPreviewShortcutAction( view, WXK_ESCAPE )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelRejectsWorkspaceClickForNextActionPreview )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = true;

    BOOST_CHECK( AiAgentPreviewPointerAction( view )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject );
}


BOOST_AUTO_TEST_CASE( AgentPanelIgnoresWorkspaceClickWithoutNextActionPreview )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasActiveSuggestion = false;

    BOOST_CHECK( AiAgentPreviewPointerAction( view )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );

    view.m_NextActionAgentEnabled = false;
    view.m_HasActiveSuggestion = true;

    BOOST_CHECK( AiAgentPreviewPointerAction( view )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );

    view.m_NextActionAgentEnabled = true;
    view.m_FocusInsideAgentPanel = true;

    BOOST_CHECK( AiAgentPreviewPointerAction( view )
                 == AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore );
}


BOOST_AUTO_TEST_CASE( AgentPanelDetectsWorkspacePreviewSuggestions )
{
    AI_SUGGESTION_RECORD objectPreview;
    objectPreview.m_PreviewObjects.push_back(
            AI_OBJECT_REF( KIID(), PCB_VIA_T, wxS( "preview via" ) ) );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( objectPreview ) );

    AI_SUGGESTION_RECORD anchorPreview;
    anchorPreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"anchor_focus_preview\","
                 "\"anchor_id\":\"tool.routing.orthogonal.horizontal\","
                 "\"position\":{\"x\":100,\"y\":200}}" );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( anchorPreview ) );

    AI_SUGGESTION_RECORD routePreview;
    routePreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"route_segment_preview\","
                 "\"net\":\"GND\",\"layer\":\"F.Cu\",\"width\":200000,"
                 "\"start\":{\"x\":1000000,\"y\":2000000},"
                 "\"end\":{\"x\":3000000,\"y\":2000000}}" );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( routePreview ) );
    BOOST_CHECK( AiAgentSuggestionTargetsAutomaticPreview( routePreview ) );

    AI_SUGGESTION_RECORD viaPreview;
    viaPreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"place_via_preview\","
                 "\"net\":\"GND\",\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":3000000,\"y\":2000000}}" );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( viaPreview ) );
    BOOST_CHECK( AiAgentSuggestionTargetsAutomaticPreview( viaPreview ) );

    AI_SUGGESTION_RECORD shapePreview;
    shapePreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"create_shape_preview\","
                 "\"shape\":\"segment\",\"layer\":\"Dwgs.User\",\"width\":100000,"
                 "\"start\":{\"x\":1000000,\"y\":1000000},"
                 "\"end\":{\"x\":2000000,\"y\":1000000}}" );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( shapePreview ) );
    BOOST_CHECK( AiAgentSuggestionTargetsAutomaticPreview( shapePreview ) );

    AI_SUGGESTION_RECORD zonePreview;
    zonePreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"create_copper_zone_preview\","
                 "\"net\":\"GND\",\"layer\":\"F.Cu\","
                 "\"points\":[{\"x\":1000000,\"y\":1000000},"
                 "{\"x\":3000000,\"y\":1000000},"
                 "{\"x\":3000000,\"y\":3000000},"
                 "{\"x\":1000000,\"y\":3000000}]}" );
    BOOST_CHECK( AiAgentSuggestionTargetsWorkspacePreview( zonePreview ) );
    BOOST_CHECK( AiAgentSuggestionTargetsAutomaticPreview( zonePreview ) );

    AI_SUGGESTION_RECORD panelPreview;
    panelPreview.m_ArgumentsJson =
            wxS( "{\"operation\":\"panel_fill_column_preview\","
                 "\"panel_id\":\"board_setup.clearance\","
                 "\"table_id\":\"clearance.rules\","
                 "\"column_id\":\"clearance\","
                 "\"value\":\"0.20 mm\","
                 "\"source_row_id\":\"row.default\","
                 "\"target_row_ids\":[\"row.power\"]}" );
    BOOST_CHECK( !AiAgentSuggestionTargetsWorkspacePreview( panelPreview ) );
    BOOST_CHECK( AiAgentSuggestionTargetsAutomaticPreview( panelPreview ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelAutoPreviewsOnlyNewPreviewableSuggestions )
{
    AI_AGENT_NEXT_ACTION_PREVIEW_VIEW view;
    view.m_NextActionAgentEnabled = true;
    view.m_HasNewSuggestion = true;
    view.m_HasPreviewHandler = true;
    view.m_CanPreviewSuggestion = true;
    view.m_TargetsWorkspacePreview = true;
    view.m_TargetsAutomaticPreview = true;

    BOOST_CHECK( AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_TargetsWorkspacePreview = false;
    BOOST_CHECK( AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_TargetsWorkspacePreview = true;
    view.m_TargetsAutomaticPreview = false;
    BOOST_CHECK( AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_TargetsAutomaticPreview = true;
    view.m_HasPreviewHandler = false;
    BOOST_CHECK( !AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_HasPreviewHandler = true;
    view.m_CanPreviewSuggestion = false;
    BOOST_CHECK( !AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_CanPreviewSuggestion = true;
    view.m_HasNewSuggestion = false;
    BOOST_CHECK( !AiAgentShouldAutoPreviewNextActionSuggestion( view ) );

    view.m_HasNewSuggestion = true;
    view.m_NextActionAgentEnabled = false;
    BOOST_CHECK( !AiAgentShouldAutoPreviewNextActionSuggestion( view ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsObservabilityEntryText )
{
    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 4;
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::ModelToolCall;
    entry.m_Title = wxS( "Tool call" );
    entry.m_Summary = wxS( "test.panel_tool" );
    entry.m_ToolCallId = wxS( "call_7" );
    entry.m_Allowed = true;
    entry.m_Executed = false;

    wxString text = AiAgentObservabilityEntryText( entry );

    BOOST_CHECK( text.Contains( wxS( "#4" ) ) );
    BOOST_CHECK( text.Contains( wxS( "Tool call" ) ) );
    BOOST_CHECK( text.Contains( wxS( "call_7" ) ) );
    BOOST_CHECK( text.Contains( wxS( "allowed" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsToolCallObservabilityPayloadsForDebugging )
{
    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 7;
    entry.m_RequestId = 42;
    entry.m_ToolCallId = wxS( "call_7" );
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::ModelToolCall;
    entry.m_Title = wxS( "Tool call" );
    entry.m_Summary = wxS( "test.panel_tool" );
    entry.m_DetailsJson = wxString::FromUTF8(
            nlohmann::json{
                    { "request_id", 42 },
                    { "kind", "model_tool_request" },
                    { "action", "test.panel_tool" },
                    { "arguments_json",
                      "{\"action\":\"common.Control.zoomFitScreen\","
                      "\"dry_run\":true}" },
                    { "allowed", true },
                    { "executed", false },
                    { "message", "preview requested" }
            }.dump().c_str() );

    wxString text = AiAgentObservabilityEntryText( entry );

    BOOST_CHECK( text.Contains( wxS( "details:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "request=42" ) ) );
    BOOST_CHECK( text.Contains( wxS( "kind=model_tool_request" ) ) );
    BOOST_CHECK( text.Contains( wxS( "action=test.panel_tool" ) ) );
    BOOST_CHECK( text.Contains( wxS( "allowed=true" ) ) );
    BOOST_CHECK( text.Contains( wxS( "executed=false" ) ) );
    BOOST_CHECK( text.Contains( wxS( "arguments:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "common.Control.zoomFitScreen" ) ) );
    BOOST_CHECK( text.Contains( wxS( "\"dry_run\":true" ) ) );
    BOOST_CHECK( text.Contains( wxS( "message: preview requested" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsToolResultObservabilityPayloadsForDebugging )
{
    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 8;
    entry.m_RequestId = 42;
    entry.m_ToolCallId = wxS( "call_7" );
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::ToolResult;
    entry.m_Title = wxS( "Tool result" );
    entry.m_Summary = wxS( "common.Control.zoomFitScreen" );
    entry.m_DetailsJson = wxString::FromUTF8(
            nlohmann::json{
                    { "request_id", 42 },
                    { "kind", "tool_result" },
                    { "action", "common.Control.zoomFitScreen" },
                    { "result_json", "{\"status\":\"preview_ready\"}" },
                    { "allowed", true },
                    { "executed", true }
            }.dump().c_str() );

    wxString text = AiAgentObservabilityEntryText( entry );

    BOOST_CHECK( text.Contains( wxS( "details:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "request=42" ) ) );
    BOOST_CHECK( text.Contains( wxS( "kind=tool_result" ) ) );
    BOOST_CHECK( text.Contains( wxS( "action=common.Control.zoomFitScreen" ) ) );
    BOOST_CHECK( text.Contains( wxS( "allowed=true" ) ) );
    BOOST_CHECK( text.Contains( wxS( "executed=true" ) ) );
    BOOST_CHECK( text.Contains( wxS( "result:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "\"status\":\"preview_ready\"" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsModelInputObservabilityDetails )
{
    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 5;
    entry.m_RequestId = 42;
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::ModelInput;
    entry.m_Title = wxS( "Model input" );
    entry.m_Summary = wxS( "route selected net" );
    entry.m_DetailsJson = wxString::FromUTF8(
            nlohmann::json{
                    { "request_id", 42 },
                    { "editor", "pcb" },
                    { "tool_results_count", 1 },
                    { "context",
                      {
                              { "selected_count", 2 },
                              { "visible_count", 5 },
                              { "anchor_count", 3 },
                              { "panel_state_count", 1 },
                              { "tool_state_kind", "routing_track" },
                              { "visual",
                                {
                                        { "source", "pcbnew.canvas" },
                                        { "width_px", 1280 },
                                        { "height_px", 720 },
                                        { "has_pixels", true }
                                } }
                      } }
            }.dump().c_str() );

    wxString text = AiAgentObservabilityEntryText( entry );

    BOOST_CHECK( text.Contains( wxS( "details:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "request=42" ) ) );
    BOOST_CHECK( text.Contains( wxS( "editor=pcb" ) ) );
    BOOST_CHECK( text.Contains( wxS( "selected=2" ) ) );
    BOOST_CHECK( text.Contains( wxS( "visible=5" ) ) );
    BOOST_CHECK( text.Contains( wxS( "anchors=3" ) ) );
    BOOST_CHECK( text.Contains( wxS( "panels=1" ) ) );
    BOOST_CHECK( text.Contains( wxS( "tool_state=routing_track" ) ) );
    BOOST_CHECK( text.Contains( wxS( "visual=pcbnew.canvas 1280x720" ) ) );
    BOOST_CHECK( text.Contains( wxS( "tool_results=1" ) ) );
}


BOOST_AUTO_TEST_CASE( AgentPanelFormatsModelOutputObservabilityDetails )
{
    AI_AGENT_OBSERVABILITY_ENTRY entry;
    entry.m_Sequence = 6;
    entry.m_RequestId = 42;
    entry.m_Kind = AI_AGENT_OBSERVABILITY_KIND::ModelOutput;
    entry.m_Title = wxS( "Routing assistant" );
    entry.m_Summary = wxS( "I can preview the next segment." );
    entry.m_DetailsJson = wxString::FromUTF8( nlohmann::json{
            { "request_id", 42 },
            { "body", "I can preview the next segment." },
            { "body_length", 31 },
            { "tool_call_count", 2 },
            { "cancelled", false },
            { "tool_calls", nlohmann::json::array( { { { "id", "call_1" },
                                                       { "name", "kisurf_get_board_view" },
                                                       { "arguments_json", "{\"views\":[\"visual\",\"panels\"]}" },
                                                       { "allowed", true },
                                                       { "executed", false },
                                                       { "message", "workspace view requested" } } } ) } }
                                                      .dump()
                                                      .c_str() );

    wxString text = AiAgentObservabilityEntryText( entry );

    BOOST_CHECK( text.Contains( wxS( "details:" ) ) );
    BOOST_CHECK( text.Contains( wxS( "request=42" ) ) );
    BOOST_CHECK( text.Contains( wxS( "body_length=31" ) ) );
    BOOST_CHECK( text.Contains( wxS( "tool_calls=2" ) ) );
    BOOST_CHECK( text.Contains( wxS( "cancelled=false" ) ) );
    BOOST_CHECK( text.Contains( wxS( "body: I can preview the next segment." ) ) );
    BOOST_CHECK( text.Contains( wxS( "tool call: call_1 kisurf_get_board_view" ) ) );
    BOOST_CHECK( text.Contains( wxS( "\"views\":[\"visual\",\"panels\"]" ) ) );
    BOOST_CHECK( text.Contains( wxS( "message: workspace view requested" ) ) );
}


BOOST_AUTO_TEST_SUITE_END()
