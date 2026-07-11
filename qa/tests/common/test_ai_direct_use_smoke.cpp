#include <boost/test/unit_test.hpp>

#include <json_common.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_agent_panel_semantic.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_semantic_tool_call_handler.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include <wx/arrstr.h> // for MSVC to see std::vector<wxString> is exported from wx

namespace
{
AI_TOOL_CALL_RECORD toolCall( const wxString& aToolName, const wxString& aArguments )
{
    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = 901;
    call.m_ToolCallId = wxS( "call_direct_use" );
    call.m_ToolName = aToolName;
    call.m_ArgumentsJson = aArguments;
    return call;
}


class DIRECT_USE_BOARD_VIEW_SERVICE : public AI_BOARD_VIEW_SERVICE
{
public:
    AI_BOARD_VIEW_RESULT CaptureBoardView( const AI_PROVIDER_REQUEST& aRequest, const wxString& aArgumentsJson,
                                           const AI_EXECUTION_SESSION* aHiddenSession ) override
    {
        m_RequestId = aRequest.m_RequestId;
        m_ArgumentsJson = aArgumentsJson;
        m_HiddenSession = aHiddenSession;

        AI_BOARD_VIEW_RESULT result;
        result.m_Ok = true;
        result.m_Message = wxS( "Board view captured." );
        result.m_ResultJson = wxS( "{\"status\":\"board_view_captured\","
                                   "\"image\":{\"mime_type\":\"image/png\",\"width_px\":1280,\"height_px\":720},"
                                   "\"effective_view\":{\"scope\":\"region\",\"visible_layers\":[\"F.Cu\"]}}" );
        result.m_Visual.m_Source = wxS( "pcbnew.canvas" );
        result.m_Visual.m_MimeType = wxS( "image/png" );
        result.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
        result.m_Visual.m_WidthPx = 1280;
        result.m_Visual.m_HeightPx = 720;
        result.m_Visual.m_ByteSize = 2048;
        return result;
    }

    uint64_t                    m_RequestId = 0;
    wxString                    m_ArgumentsJson;
    const AI_EXECUTION_SESSION* m_HiddenSession = nullptr;
};


AI_PROVIDER_REQUEST directUseBoardRequest()
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 901;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "show the selected board region" );
    return request;
}


AI_SUGGESTION_RECORD operationOnlyPanelFillSuggestion()
{
    AI_SUGGESTION_RECORD suggestion;
    suggestion.m_EditorKind = AI_EDITOR_KIND::Pcb;
    suggestion.m_Kind = AI_SUGGESTION_KIND::Preview;
    suggestion.m_Title = wxS( "Fill clearance column" );
    suggestion.m_Body = wxS( "Preview panel table fill before committing it." );
    suggestion.m_ContextKind = wxS( "panel" );
    suggestion.m_ArgumentsJson = wxS(
            "{\"operation\":\"panel_fill_column_preview\","
            "\"panel_id\":\"board_setup.clearance\","
            "\"table_id\":\"clearance.rules\","
            "\"column_id\":\"clearance\","
            "\"value\":\"0.20 mm\","
            "\"target_row_ids\":[\"row.power\",\"row.signal\"]}" );
    return suggestion;
}
} // namespace


BOOST_AUTO_TEST_SUITE( AiDirectUseSmoke )


BOOST_AUTO_TEST_CASE( ProviderDoesNotInventDirectUseToolSurface )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                BOOST_CHECK( !body.contains( "tools" ) );
                BOOST_CHECK( !body.contains( "tool_choice" ) );

                BOOST_REQUIRE( body.contains( "parallel_tool_calls" ) );
                BOOST_CHECK( !body["parallel_tool_calls"].get<bool>() );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 902;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "inspect current workspace" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 902 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ready" ) ) );
}


BOOST_AUTO_TEST_CASE( BoardViewToolReturnsDirectUseImage )
{
    DIRECT_USE_BOARD_VIEW_SERVICE service;
    AI_TOOL_REGISTRY              registry;
    BOOST_REQUIRE( registry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>( &service ) ) );
    AI_ACTIVITY_LOG  activityLog;
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            directUseBoardRequest(), toolCall( wxS( "kisurf_get_board_view" ),
                                               wxS( "{\"scope\":\"region\","
                                                    "\"region\":{\"x\":100,\"y\":200,\"width\":300,\"height\":400},"
                                                    "\"zoom\":1.5,\"visible_layers\":[\"F.Cu\"],"
                                                    "\"include_item_types\":[\"footprints\",\"tracks\"],"
                                                    "\"include_overlays\":false,\"max_edge_pixels\":1280}" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString() );
    BOOST_CHECK_EQUAL( service.m_RequestId, 901 );
    BOOST_CHECK( !service.m_HiddenSession );
    BOOST_CHECK( service.m_ArgumentsJson.Contains( wxS( "\"scope\":\"region\"" ) ) );
    BOOST_CHECK( service.m_ArgumentsJson.Contains( wxS( "\"visible_layers\":[\"F.Cu\"]" ) ) );
    BOOST_REQUIRE( result.m_Visual.HasPixels() );
    BOOST_CHECK_EQUAL( result.m_Visual.m_Source, wxString( wxS( "pcbnew.canvas" ) ) );
    BOOST_CHECK_EQUAL( result.m_Visual.m_DataUri, wxString( wxS( "data:image/png;base64,dW5pdA==" ) ) );

    nlohmann::json payload = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( payload["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["tool"].get<std::string>(), "kisurf_get_board_view" );
    BOOST_CHECK_EQUAL( payload["payload"]["status"].get<std::string>(), "board_view_captured" );
    BOOST_CHECK_EQUAL( payload["payload"]["effective_view"]["scope"].get<std::string>(), "region" );
}


BOOST_AUTO_TEST_CASE( OperationOnlySuggestionCannotBypassRuntimePublishGate )
{
    AI_AGENT_PANEL_MODEL model( std::make_unique<AI_STUB_PROVIDER>() );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            model.AddSuggestion( operationOnlyPanelFillSuggestion() );
    BOOST_CHECK( !suggestion.has_value() );
}


BOOST_AUTO_TEST_SUITE_END()
