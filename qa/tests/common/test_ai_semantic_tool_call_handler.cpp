#include <boost/test/unit_test.hpp>

#include <json_common.h>
#include <kisurf/ai/ai_agent_panel_semantic.h>
#include <kisurf/ai/ai_semantic_tool_call_handler.h>
#include <kisurf/ai/ai_suggestion_operations.h>

namespace
{
AI_PROVIDER_REQUEST requestWithSelection()
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 41;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Version.m_DocumentRevision = 3;
    request.m_ContextSnapshot.m_Version.m_SelectionRevision = 2;
    request.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Selecting;
    request.m_ContextSnapshot.m_SelectedObjects.push_back(
            AI_OBJECT_REF( KIID(), PCB_PAD_T, wxS( "U1.1" ) ) );
    request.m_ContextSnapshot.m_SelectedObjects.push_back(
            AI_OBJECT_REF( KIID(), PCB_PAD_T, wxS( "U1.2" ) ) );
    return request;
}


AI_TOOL_CALL_RECORD toolCall( const wxString& aToolName, const wxString& aArguments )
{
    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = 41;
    call.m_ToolCallId = wxS( "call_semantic" );
    call.m_ToolName = aToolName;
    call.m_ArgumentsJson = aArguments;
    return call;
}


class TEST_BOARD_VIEW_SERVICE : public AI_BOARD_VIEW_SERVICE
{
public:
    AI_BOARD_VIEW_RESULT CaptureBoardView(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_EXECUTION_SESSION* aHiddenSession ) override
    {
        m_RequestId = aRequest.m_RequestId;
        m_HiddenSession = aHiddenSession;

        AI_BOARD_VIEW_RESULT result;
        result.m_Ok = true;
        result.m_Message = wxS( "Board view captured." );
        result.m_ResultJson = wxS( "{\"status\":\"board_view_captured\",\"target\":\"live_board\"}" );
        result.m_Visual.m_Source = wxS( "test.board_view" );
        result.m_Visual.m_MimeType = wxS( "image/png" );
        result.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
        result.m_Visual.m_WidthPx = 16;
        result.m_Visual.m_HeightPx = 8;
        result.m_Visual.m_ByteSize = 64;
        return result;
    }

    uint64_t                    m_RequestId = 0;
    const AI_EXECUTION_SESSION* m_HiddenSession = nullptr;
};


class TEST_BOARD_VIEW_CONTROL_SERVICE : public AI_BOARD_VIEW_CONTROL_SERVICE
{
public:
    AI_BOARD_VIEW_CONTROL_RESULT SetLayerVisibility(
            const wxString& aArgumentsJson ) override
    {
        m_LayerArguments = aArgumentsJson;
        AI_BOARD_VIEW_CONTROL_RESULT result;
        result.m_Ok = true;
        result.m_Message = wxS( "layers updated" );
        result.m_ResultJson = wxS( "{\"status\":\"layer_visibility_updated\","
                                   "\"visible_layers\":[\"F.Cu\"]}" );
        return result;
    }

    AI_BOARD_VIEW_CONTROL_RESULT NavigateBoardView(
            const AI_PROVIDER_REQUEST& aRequest,
            const wxString& aArgumentsJson ) override
    {
        m_RequestId = aRequest.m_RequestId;
        m_ViewportArguments = aArgumentsJson;
        AI_BOARD_VIEW_CONTROL_RESULT result;
        result.m_Ok = true;
        result.m_Message = wxS( "viewport updated" );
        result.m_ResultJson = wxS( "{\"status\":\"board_view_navigated\","
                                   "\"scale\":2.0}" );
        return result;
    }

    uint64_t m_RequestId = 0;
    wxString m_LayerArguments;
    wxString m_ViewportArguments;
};


void checkToolFailureFactContract( const AI_TOOL_INVOCATION_RESULT& aResult )
{
    nlohmann::json envelope =
            nlohmann::json::parse( aResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["status"].is_string() );
    BOOST_CHECK( envelope["effect"].is_string() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK( envelope["error_code"].is_string() );
    BOOST_CHECK( envelope["message"].is_string() );
    BOOST_CHECK( envelope["details"].is_object() );
    BOOST_CHECK( envelope["diagnostics"].is_array() );
    BOOST_CHECK( envelope["payload"].is_object() );
    BOOST_CHECK( envelope["payload"]["valid_tools"].is_array() );
    BOOST_CHECK( !envelope.contains( "retryable" ) );
    BOOST_CHECK( !envelope.contains( "retry_hint" ) );
    BOOST_CHECK( !envelope["payload"].contains( "retryable" ) );
    BOOST_CHECK( !envelope["payload"].contains( "retry_hint" ) );
}


AI_SEMANTIC_UI_NODE semanticUiNode( const wxString& aNodeId,
                                    const wxString& aAction,
                                    bool aEnabled = true,
                                    bool aRequiresConfirmation = false )
{
    AI_SEMANTIC_UI_NODE node;
    node.m_NodeId = aNodeId;
    node.m_Role = wxS( "button" );
    node.m_Label = aNodeId;
    node.m_ActionName = aAction;
    node.m_Enabled = aEnabled;
    node.m_RequiresUserConfirmation = aRequiresConfirmation;
    return node;
}


AI_SEMANTIC_UI_TREE semanticUiActionTree()
{
    AI_SEMANTIC_UI_TREE tree;
    tree.m_FrameId = wxS( "agent" );
    tree.m_Title = wxS( "Agent" );
    tree.m_Nodes.push_back( semanticUiNode( wxS( "agent.input" ),
                                            wxS( "set_text" ) ) );
    tree.m_Nodes.back().m_Role = wxS( "textbox" );
    tree.m_Nodes.push_back( semanticUiNode( wxS( "agent.send" ),
                                            wxS( "invoke" ) ) );
    tree.m_Nodes.push_back( semanticUiNode( wxS( "agent.accept" ),
                                            wxS( "invoke" ), true, true ) );
    tree.m_Nodes.push_back( semanticUiNode( wxS( "agent.disabled" ),
                                            wxS( "invoke" ), false ) );
    return tree;
}
} // namespace


BOOST_AUTO_TEST_SUITE( AiSemanticToolCallHandler )


BOOST_AUTO_TEST_CASE( LegacyPreviewCompositeToolsAreRejected )
{
    AI_SEMANTIC_TOOL_CALL_HANDLER handler;

    const wxString legacyTools[] = {
        wxS( "kisurf_preview_move_selected" ),
        wxS( "kisurf_preview_create_copper_zone" ),
        wxS( "kisurf_preview_anchor_focus" ),
        wxS( "kisurf_preview_panel_fill_column" ),
        wxS( "kisurf_preview_route_to_anchor" ),
    };

    for( const wxString& toolName : legacyTools )
    {
        AI_TOOL_INVOCATION_RESULT result =
                handler.HandleToolCall( requestWithSelection(), toolCall( toolName, wxS( "{}" ) ) );

        BOOST_TEST_CONTEXT( toolName )
        {
            BOOST_CHECK( !result.m_Allowed );
            BOOST_CHECK( !result.m_Executed );
            BOOST_CHECK_EQUAL( result.m_ErrorCode,
                               wxString( wxS( "unknown_tool" ) ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( LegacyObservationToolsAreRejected )
{
    AI_SEMANTIC_TOOL_CALL_HANDLER handler;

    const wxString legacyTools[] = {
        wxS( "kisurf_get_context_snapshot" ),          wxS( "kisurf_get_visual_frame" ),
        wxS( "kisurf_get_activity_timeline" ),         wxS( "kisurf_get_workspace_view" ),
        wxS( "observation_resolve_visual_reference" ), wxS( "render_hidden_attempt" ),
    };

    for( const wxString& toolName : legacyTools )
    {
        AI_TOOL_INVOCATION_RESULT result =
                handler.HandleToolCall( requestWithSelection(), toolCall( toolName, wxS( "{}" ) ) );

        BOOST_TEST_CONTEXT( toolName )
        {
            BOOST_CHECK( !result.m_Allowed );
            BOOST_CHECK( !result.m_Executed );
            BOOST_CHECK_EQUAL( result.m_ErrorCode,
                               wxString( wxS( "unknown_tool" ) ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( SemanticToolFailuresExposeFactContract )
{
    AI_SEMANTIC_TOOL_CALL_HANDLER handler;

    AI_TOOL_INVOCATION_RESULT unknown =
            handler.HandleToolCall( requestWithSelection(), toolCall( wxS( "kisurf_get_visual_frame" ), wxS( "{}" ) ) );

    BOOST_CHECK_EQUAL( unknown.m_ErrorCode, wxString( wxS( "unknown_tool" ) ) );
    checkToolFailureFactContract( unknown );

    AI_SEMANTIC_TOOL_CALL_HANDLER configuredHandler( semanticUiActionTree,
                                                     []( const AI_SEMANTIC_UI_ACTION_REQUEST& )
                                                     {
                                                         return AI_SEMANTIC_UI_ACTION_RESULT();
                                                     } );
    AI_TOOL_INVOCATION_RESULT     malformed = configuredHandler.HandleToolCall(
            requestWithSelection(), toolCall( wxS( "kisurf_invoke_semantic_ui_action" ), wxS( "{\"node_id\":7}" ) ) );

    BOOST_CHECK_EQUAL( malformed.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    checkToolFailureFactContract( malformed );
}


BOOST_AUTO_TEST_CASE( BoardViewToolCapturesCurrentCanvasWithoutControlParameters )
{
    TEST_BOARD_VIEW_SERVICE service;
    AI_TOOL_REGISTRY        registry;
    registry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>( &service ) );

    const AI_TOOL_BASE* tool = registry.Find( wxS( "kisurf_get_board_view" ) );
    BOOST_REQUIRE( tool );
    BOOST_CHECK( tool->SupportsProfile( AI_AGENT_PROFILE_KIND::Chat ) );
    BOOST_CHECK( tool->SupportsProfile( AI_AGENT_PROFILE_KIND::NextAction ) );

    nlohmann::json        parameters = nlohmann::json::parse( tool->ParametersSchemaJson().ToStdString() );
    BOOST_CHECK( parameters["properties"].empty() );
    BOOST_CHECK( !parameters["additionalProperties"].get<bool>() );

    AI_ACTIVITY_LOG     activityLog;
    AI_TOOL_EXECUTOR    executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );
    AI_PROVIDER_REQUEST request = requestWithSelection();
    AI_TOOL_CALL_RECORD call =
            toolCall( wxS( "kisurf_get_board_view" ), wxS( "{}" ) );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call, nullptr );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ErrorCode.IsEmpty() );
    BOOST_CHECK_EQUAL( service.m_RequestId, request.m_RequestId );
    BOOST_CHECK( result.m_Visual.HasPixels() );
    BOOST_CHECK_EQUAL( result.m_Visual.m_DataUri, wxString( wxS( "data:image/png;base64,dW5pdA==" ) ) );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "kisurf_get_board_view" );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(), "board_view_captured" );

    AI_TOOL_INVOCATION_RESULT rejected = executor.HandleToolCall(
            request, toolCall( wxS( "kisurf_get_board_view" ),
                               wxS( "{\"zoom\":2}" ) ), nullptr );
    BOOST_CHECK( !rejected.m_Allowed );
    BOOST_CHECK_EQUAL( service.m_RequestId, request.m_RequestId );
}


BOOST_AUTO_TEST_CASE( LiveSheetViewCapturesOnlyOnExecutionAndDoesNotReuseOldPixels )
{
    int captures = 0;
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>( [&]
    {
        AI_VISUAL_SNAPSHOT visual;
        if( ++captures == 1 )
        {
            visual.m_MimeType = wxS( "image/png" );
            visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
            visual.m_WidthPx = 16;
            visual.m_HeightPx = 8;
            visual.m_ByteSize = 4;
        }
        else
            visual.m_UnavailableReason = wxS( "Sheet closed." );
        return AI_BOARD_VIEW_RESULT::FromSnapshot( std::move( visual ), wxS( "live_schematic" ), 2, 3, 4 );
    } ) );
    BOOST_CHECK_EQUAL( registry.ProjectModelTools( AI_AGENT_PROFILE_KIND::Chat ).size(), 1 );
    BOOST_CHECK_EQUAL( captures, 0 );
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    auto request = requestWithSelection();
    request.m_EditorKind = AI_EDITOR_KIND::Schematic;
    const auto call = toolCall( wxS( "kisurf_get_board_view" ), wxS( "{}" ) );
    auto result = executor.HandleToolCall( request, call, nullptr );
    BOOST_REQUIRE( result.m_Executed );
    BOOST_CHECK( result.m_Visual.HasPixels() );
    const auto payload = nlohmann::json::parse( result.m_ResultJson.ToStdString() ).at( "payload" );
    BOOST_CHECK( payload.at( "target" ) == "live_schematic" );
    BOOST_CHECK( payload.at( "effective_view" ).at( "scale" ) == 4 );
    BOOST_CHECK( payload.at( "image" ).at( "width_px" ) == 16 );
    BOOST_CHECK( !result.m_ResultJson.Contains( wxS( "base64," ) ) );
    result = executor.HandleToolCall( request, call, nullptr );
    BOOST_CHECK_EQUAL( captures, 2 );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( "board_view_capture_failed" ) );
    BOOST_CHECK_EQUAL( result.m_Message, wxString( "Sheet closed." ) );
    BOOST_CHECK( !result.m_Visual.HasPixels() );
}


BOOST_AUTO_TEST_CASE( BoardViewControlResponsibilitiesUseDedicatedTools )
{
    TEST_BOARD_VIEW_CONTROL_SERVICE service;
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<AI_BOARD_LAYER_VISIBILITY_TOOL>( &service ) );
    registry.Register( std::make_unique<AI_BOARD_VIEWPORT_NAVIGATION_TOOL>( &service ) );
    AI_ACTIVITY_LOG activityLog;
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );
    AI_PROVIDER_REQUEST request = requestWithSelection();

    AI_TOOL_INVOCATION_RESULT layers = executor.HandleToolCall(
            request,
            toolCall( wxS( "kisurf_set_board_layer_visibility" ),
                      wxS( "{\"mode\":\"only\",\"layers\":[\"F.Cu\"]}" ) ) );
    BOOST_CHECK( layers.m_Allowed );
    BOOST_CHECK( layers.m_Executed );
    BOOST_CHECK( service.m_LayerArguments.Contains( wxS( "\"mode\":\"only\"" ) ) );
    BOOST_CHECK( layers.m_ResultJson.Contains(
            wxS( "\"effect\":\"editor_view_mutation\"" ) ) );
    BOOST_CHECK( !layers.m_ResultJson.Contains(
            wxS( "\"board_changed\":true" ) ) );

    AI_TOOL_INVOCATION_RESULT viewport = executor.HandleToolCall(
            request,
            toolCall( wxS( "kisurf_navigate_board_view" ),
                      wxS( "{\"operation\":\"zoom_in\",\"factor\":2}" ) ) );
    BOOST_CHECK( viewport.m_Allowed );
    BOOST_CHECK( viewport.m_Executed );
    BOOST_CHECK_EQUAL( service.m_RequestId, request.m_RequestId );
    BOOST_CHECK( service.m_ViewportArguments.Contains( wxS( "\"operation\":\"zoom_in\"" ) ) );
}


BOOST_AUTO_TEST_CASE( BoardViewToolReturnsFactualServiceFailure )
{
    AI_TOOL_REGISTRY registry;
    registry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>() );
    AI_ACTIVITY_LOG  activityLog;
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            requestWithSelection(), toolCall( wxS( "kisurf_get_board_view" ), wxS( "{}" ) ), nullptr );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "board_view_service_unavailable" ) ) );
    BOOST_CHECK( !result.m_Visual.HasPixels() );
    BOOST_CHECK( !result.m_ResultJson.Contains( wxS( "retry" ) ) );
}


BOOST_AUTO_TEST_CASE( NativeSemanticToolsProjectEnvelopeResultSchema )
{
    TEST_BOARD_VIEW_SERVICE service;
    AI_TOOL_REGISTRY        registry;
    registry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>( &service ) );
    registry.Register( std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>() );

    for( const wxString& toolName :
         { wxString( wxS( "kisurf_get_board_view" ) ), wxString( wxS( "kisurf_invoke_semantic_ui_action" ) ) } )
    {
        const AI_TOOL_BASE* tool = registry.Find( toolName );
        BOOST_REQUIRE( tool );

        nlohmann::json schema = nlohmann::json::parse( tool->ResultSchemaJson().ToStdString() );
        BOOST_CHECK_EQUAL( schema["type"].get<std::string>(), "object" );
        BOOST_CHECK( schema["properties"].contains( "ok" ) );
        BOOST_CHECK( schema["properties"].contains( "status" ) );
        BOOST_CHECK( schema["properties"].contains( "payload" ) );
        BOOST_CHECK( schema["properties"].contains( "execution_id" ) );
    }
}


BOOST_AUTO_TEST_CASE( NativeSemanticUiActionToolRunsThroughRegistryExecutor )
{
    int                           invokeCount = 0;
    AI_SEMANTIC_UI_ACTION_REQUEST captured;

    AI_ACTIVITY_LOG  log( 8 );
    AI_TOOL_REGISTRY registry;
    BOOST_REQUIRE( registry.Register( std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>(
            []()
            {
                return semanticUiActionTree();
            },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& aRequest )
            {
                ++invokeCount;
                captured = aRequest;

                AI_SEMANTIC_UI_ACTION_RESULT actionResult;
                actionResult.m_Success = true;
                actionResult.m_Message = wxS( "ok" );
                actionResult.m_FocusedNodeId = wxS( "agent.input" );
                return actionResult;
            } ) ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\","
                           "\"action\":\"set_text\","
                           "\"text\":\"hello\"}" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK_EQUAL( invokeCount, 1 );
    BOOST_CHECK_EQUAL( captured.m_NodeId, wxString( wxS( "agent.input" ) ) );
    BOOST_CHECK_EQUAL( captured.m_Action, wxString( wxS( "set_text" ) ) );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_invoke_semantic_ui_action" );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "live_mutation" );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "ui_action_executed" );
    BOOST_CHECK_EQUAL( envelope["payload"]["focused_node_id"].get<std::string>(),
                       "agent.input" );
}


BOOST_AUTO_TEST_CASE( StopDuringUiDispatchSkipsBothTreeReadAndAction )
{
    AI_ACTIVITY_LOG log( 8 );
    AI_TOOL_REGISTRY registry;
    bool cancelled = false;
    bool touched = false;
    BOOST_REQUIRE( registry.Register( std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>(
            [&] { touched = true; return semanticUiActionTree(); },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                touched = true;
                return AI_SEMANTIC_UI_ACTION_RESULT{};
            },
            [&]( std::function<void()> invoke )
            {
                cancelled = true;
                invoke();
                return true;
            } ) ) );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );
    auto request = requestWithSelection();
    request.m_CancelCheck = [&] { return cancelled; };
    auto result = executor.HandleToolCall( request, toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
            wxS( R"({"node_id":"agent.input","action":"set_text","text":"draft"})" ) ) );
    BOOST_CHECK( !touched );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "request_cancelled" ) ) );
    BOOST_CHECK( !nlohmann::json::parse( result.m_ResultJson.ToStdString() )["state_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( NativeSemanticUiActionToolFailureHasNoStateChangeEnvelope )
{
    int invokeCount = 0;

    AI_ACTIVITY_LOG  log( 8 );
    AI_TOOL_REGISTRY registry;
    BOOST_REQUIRE( registry.Register( std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>(
            []()
            {
                return semanticUiActionTree();
            },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                ++invokeCount;
                return AI_SEMANTIC_UI_ACTION_RESULT();
            } ) ) );

    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, log );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.disabled\","
                           "\"action\":\"invoke\"}" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "disabled_node" ) ) );
    BOOST_CHECK_EQUAL( invokeCount, 0 );

    nlohmann::json envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "blocked" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK( !envelope["state_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(), "disabled_node" );
    BOOST_CHECK( !envelope["payload"].contains( "payload" ) );
    BOOST_CHECK( !envelope["payload"].contains( "effect" ) );
    BOOST_CHECK( !envelope["payload"].contains( "diagnostics" ) );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(), "denied" );
}


BOOST_AUTO_TEST_CASE( SemanticUiActionToolInvokesAllowedNode )
{
    int                           invokeCount = 0;
    AI_SEMANTIC_UI_ACTION_REQUEST captured;

    AI_SEMANTIC_TOOL_CALL_HANDLER handler(
            []()
            {
                return semanticUiActionTree();
            },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& aRequest )
            {
                ++invokeCount;
                captured = aRequest;

                AI_SEMANTIC_UI_ACTION_RESULT actionResult;
                actionResult.m_Success = true;
                actionResult.m_Message = wxS( "ok" );
                actionResult.m_FocusedNodeId = wxS( "agent.input" );
                return actionResult;
            } );

    AI_TOOL_INVOCATION_RESULT result = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\","
                           "\"action\":\"set_text\","
                           "\"text\":\"hello\"}" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString() );
    BOOST_CHECK_EQUAL( invokeCount, 1 );
    BOOST_CHECK_EQUAL( captured.m_NodeId, wxString( wxS( "agent.input" ) ) );
    BOOST_CHECK_EQUAL( captured.m_Action, wxString( wxS( "set_text" ) ) );
    BOOST_CHECK( captured.m_HasText );
    BOOST_CHECK_EQUAL( captured.m_Text, wxString( wxS( "hello" ) ) );
    BOOST_CHECK( !captured.m_Checked.has_value() );
    BOOST_CHECK( !captured.m_UserConfirmed );

    nlohmann::json payload = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(), "ui_action_executed" );
    BOOST_CHECK_EQUAL( payload["node_id"].get<std::string>(), "agent.input" );
    BOOST_CHECK_EQUAL( payload["action"].get<std::string>(), "set_text" );
    BOOST_CHECK_EQUAL( payload["focused_node_id"].get<std::string>(), "agent.input" );
}


BOOST_AUTO_TEST_CASE( SemanticUiActionToolRefusesConfirmationRequiredNode )
{
    bool invokerCalled = false;

    AI_SEMANTIC_TOOL_CALL_HANDLER handler(
            []()
            {
                return semanticUiActionTree();
            },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                invokerCalled = true;
                return AI_SEMANTIC_UI_ACTION_RESULT();
            } );

    AI_TOOL_INVOCATION_RESULT result = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.accept\","
                           "\"action\":\"invoke\"}" ) ) );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "confirmation_required" ) ) );
    BOOST_CHECK( !invokerCalled );
}


BOOST_AUTO_TEST_CASE( SemanticUiActionToolRefusesDisabledAndUnknownNodes )
{
    int invokeCount = 0;

    AI_SEMANTIC_TOOL_CALL_HANDLER handler(
            []()
            {
                return semanticUiActionTree();
            },
            [&]( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                ++invokeCount;
                return AI_SEMANTIC_UI_ACTION_RESULT();
            } );

    AI_TOOL_INVOCATION_RESULT disabled = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.disabled\","
                           "\"action\":\"invoke\"}" ) ) );

    BOOST_CHECK( !disabled.m_Allowed );
    BOOST_CHECK_EQUAL( disabled.m_ErrorCode,
                       wxString( wxS( "disabled_node" ) ) );

    AI_TOOL_INVOCATION_RESULT unknown = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.missing\","
                           "\"action\":\"invoke\"}" ) ) );

    BOOST_CHECK( !unknown.m_Allowed );
    BOOST_CHECK_EQUAL( unknown.m_ErrorCode,
                       wxString( wxS( "unknown_node" ) ) );
    BOOST_CHECK_EQUAL( invokeCount, 0 );
}


BOOST_AUTO_TEST_CASE( SemanticUiActionToolRejectsMalformedArgumentsAndMissingCallbacks )
{
    AI_SEMANTIC_TOOL_CALL_HANDLER handler(
            []()
            {
                return semanticUiActionTree();
            },
            []( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                return AI_SEMANTIC_UI_ACTION_RESULT();
            } );

    AI_TOOL_INVOCATION_RESULT missingAction = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\"}" ) ) );

    BOOST_CHECK( !missingAction.m_Allowed );
    BOOST_CHECK_EQUAL( missingAction.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );

    AI_TOOL_INVOCATION_RESULT unknownField = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\","
                           "\"action\":\"set_text\","
                           "\"user_confirmed\":true}" ) ) );

    BOOST_CHECK( !unknownField.m_Allowed );
    BOOST_CHECK_EQUAL( unknownField.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );

    AI_SEMANTIC_TOOL_CALL_HANDLER missingCallbacks;

    AI_TOOL_INVOCATION_RESULT unconfigured = missingCallbacks.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\","
                           "\"action\":\"set_text\","
                           "\"text\":\"hello\"}" ) ) );

    BOOST_CHECK( !unconfigured.m_Allowed );
    BOOST_CHECK_EQUAL( unconfigured.m_ErrorCode,
                       wxString( wxS( "handler_not_configured" ) ) );
}


BOOST_AUTO_TEST_CASE( SemanticUiActionToolRedactsFailureMessages )
{
    AI_SEMANTIC_TOOL_CALL_HANDLER handler(
            []()
            {
                return semanticUiActionTree();
            },
            []( const AI_SEMANTIC_UI_ACTION_REQUEST& )
            {
                AI_SEMANTIC_UI_ACTION_RESULT actionResult;
                actionResult.m_Success = false;
                actionResult.m_ErrorCode = wxS( "action_failed" );
                actionResult.m_Message =
                        wxS( "failed with OPENAI_API_KEY=unit-secret-value" );
                return actionResult;
            } );

    AI_TOOL_INVOCATION_RESULT result = handler.HandleToolCall(
            requestWithSelection(),
            toolCall( wxS( "kisurf_invoke_semantic_ui_action" ),
                      wxS( "{\"node_id\":\"agent.input\","
                           "\"action\":\"set_text\","
                           "\"text\":\"hello\"}" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "action_failed" ) ) );

    nlohmann::json payload = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(), "ui_action_failed" );
    BOOST_CHECK( payload["message"].get<std::string>().find( "unit-secret-value" )
                 == std::string::npos );
    BOOST_CHECK( payload["message"].get<std::string>().find( "[redacted]" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_SUITE_END()
