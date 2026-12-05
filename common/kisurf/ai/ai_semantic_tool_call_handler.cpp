#include <kisurf/ai/ai_semantic_tool_call_handler.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromJson( const nlohmann::json& aJson )
{
    return wxString::FromUTF8( aJson.dump().c_str() );
}


AI_EDITOR_KIND effectiveEditorKind( const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_EditorKind != AI_EDITOR_KIND::Unknown )
        return aRequest.m_EditorKind;

    return aRequest.m_ContextSnapshot.m_EditorKind;
}


AI_TOOL_INVOCATION_RESULT makeResult( const AI_PROVIDER_REQUEST& aRequest,
                                      const AI_TOOL_CALL_RECORD& aToolCall )
{
    AI_TOOL_INVOCATION_RESULT result;
    result.m_RequestId = aRequest.m_RequestId;
    result.m_ToolCallId = aToolCall.m_ToolCallId;
    result.m_ActionName = aToolCall.m_ToolName;
    return result;
}


wxString deniedResultJson( const AI_TOOL_INVOCATION_RESULT& aResult )
{
    nlohmann::json payload = { { "status", "denied" },
                               { "valid_tools", nlohmann::json::array( { "kisurf_invoke_semantic_ui_action" } ) } };

    const std::string tool = toUtf8String( aResult.m_ActionName );
    const std::string code = toUtf8String( aResult.m_ErrorCode );

    if( tool == "kisurf_invoke_semantic_ui_action" )
    {
        payload["expected_arguments"] = { { "type", "object" },
                                          { "required", nlohmann::json::array( { "node_id", "action" } ) },
                                          { "properties",
                                            { { "node_id", { { "type", "string" } } },
                                              { "action", { { "type", "string" } } },
                                              { "text", { { "type", "string" } } },
                                              { "checked", { { "type", "boolean" } } } } } };
    }

    wxString status = wxS( "failed" );

    if( aResult.m_ErrorCode == wxS( "malformed_arguments" ) || aResult.m_ErrorCode == wxS( "unknown_tool" )
        || aResult.m_ErrorCode == wxS( "unsupported_action" ) )
    {
        status = wxS( "invalid" );
    }
    else if( aResult.m_ErrorCode == wxS( "disabled_node" ) || aResult.m_ErrorCode == wxS( "confirmation_required" )
             || aResult.m_ErrorCode == wxS( "handler_not_configured" ) )
    {
        status = wxS( "blocked" );
    }
    else if( aResult.m_ErrorCode == wxS( "unknown_node" ) )
    {
        status = wxS( "conflict" );
    }

    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aResult.m_ActionName;
    envelope.m_Ok = false;
    envelope.m_Status = status;
    envelope.m_EffectClass = aResult.m_ActionName == wxS( "kisurf_invoke_semantic_ui_action" )
                                     ? AI_TOOL_EFFECT_CLASS::LiveMutation
                                     : AI_TOOL_EFFECT_CLASS::ReadOnly;
    envelope.m_ErrorCode = aResult.m_ErrorCode;
    envelope.m_Message = aResult.m_Message;
    envelope.m_PayloadJson = fromJson( payload );
    envelope.m_StateChanged = false;
    envelope.m_BoardChanged = false;
    return envelope.ToJsonString();
}


AI_TOOL_INVOCATION_RESULT deniedResult( const AI_PROVIDER_REQUEST& aRequest, const AI_TOOL_CALL_RECORD& aToolCall,
                                        const wxString& aCode, const wxString& aMessage )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson = deniedResultJson( result );
    return result;
}


bool supportedTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_invoke_semantic_ui_action" );
}


std::optional<nlohmann::json> parseObjectArguments( const AI_TOOL_CALL_RECORD& aToolCall, wxString& aError )
{
    try
    {
        nlohmann::json args = nlohmann::json::parse( toUtf8String( aToolCall.m_ArgumentsJson ) );

        if( !args.is_object() )
        {
            aError = wxS( "Tool call arguments must be a JSON object." );
            return std::nullopt;
        }

        return args;
    }
    catch( const std::exception& e )
    {
        aError = wxString::FromUTF8( e.what() );
        return std::nullopt;
    }
}


bool jsonStringValue( const nlohmann::json& aValue, wxString& aOut )
{
    if( !aValue.is_string() )
        return false;

    aOut = wxString::FromUTF8( aValue.get_ref<const std::string&>().c_str() );
    aOut.Trim( true ).Trim( false );
    return !aOut.IsEmpty();
}


bool jsonStringField( const nlohmann::json& aArgs, const char* aField, wxString& aOut )
{
    if( !aArgs.contains( aField ) )
        return false;

    return jsonStringValue( aArgs[aField], aOut );
}


bool jsonBooleanField( const nlohmann::json& aArgs, const char* aField, bool& aOut )
{
    if( !aArgs.contains( aField ) )
        return true;

    if( !aArgs[aField].is_boolean() )
        return false;

    aOut = aArgs[aField].get<bool>();
    return true;
}


bool isSemanticUiActionField( const std::string& aField )
{
    return aField == "node_id" || aField == "action" || aField == "text"
           || aField == "checked";
}


std::optional<AI_SEMANTIC_UI_ACTION_REQUEST> parseSemanticUiActionRequest(
        const nlohmann::json& aArgs, wxString& aError )
{
    AI_SEMANTIC_UI_ACTION_REQUEST request;

    for( auto it = aArgs.begin(); it != aArgs.end(); ++it )
    {
        if( !isSemanticUiActionField( it.key() ) )
        {
            aError = wxS( "semantic_ui_action received an unknown argument." );
            return std::nullopt;
        }
    }

    if( !jsonStringField( aArgs, "node_id", request.m_NodeId )
        || !jsonStringField( aArgs, "action", request.m_Action ) )
    {
        aError = wxS( "semantic_ui_action requires non-empty node_id and action." );
        return std::nullopt;
    }

    if( aArgs.contains( "text" ) )
    {
        if( !aArgs["text"].is_string() )
        {
            aError = wxS( "semantic_ui_action text must be a string." );
            return std::nullopt;
        }

        request.m_HasText = true;
        request.m_Text = wxString::FromUTF8(
                aArgs["text"].get_ref<const std::string&>().c_str() );
    }

    bool checked = false;

    if( !jsonBooleanField( aArgs, "checked", checked ) )
    {
        aError = wxS( "semantic_ui_action checked must be a boolean." );
        return std::nullopt;
    }

    if( aArgs.contains( "checked" ) )
        request.m_Checked = checked;

    request.m_UserConfirmed = false;
    return request;
}


wxString semanticUiActionResultJson(
        const AI_TOOL_INVOCATION_RESULT& aResult,
        const AI_SEMANTIC_UI_ACTION_REQUEST& aActionRequest,
        const AI_SEMANTIC_UI_ACTION_RESULT& aActionResult,
        const char* aStatus )
{
    nlohmann::json payload = {
        { "tool", toUtf8String( aResult.m_ActionName ) },
        { "allowed", aResult.m_Allowed },
        { "executed", aResult.m_Executed },
        { "ok", aResult.m_Allowed && aResult.m_Executed
                  && aResult.m_ErrorCode.IsEmpty() },
        { "status", aStatus },
        { "node_id", toUtf8String( aActionRequest.m_NodeId ) },
        { "action", toUtf8String( aActionRequest.m_Action ) },
        { "error_code", toUtf8String( aResult.m_ErrorCode ) },
        { "message", toUtf8String( aResult.m_Message ) }
    };

    if( !aActionResult.m_FocusedNodeId.IsEmpty() )
        payload["focused_node_id"] = toUtf8String( aActionResult.m_FocusedNodeId );

    return fromJson( payload );
}


AI_TOOL_INVOCATION_RESULT semanticUiActionResult(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        const AI_SEMANTIC_UI_ACTION_REQUEST& aActionRequest,
        const AI_SEMANTIC_UI_ACTION_RESULT& aActionResult )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = true;
    result.m_Executed = aActionResult.m_Success;
    result.m_ErrorCode = aActionResult.m_Success
                                 ? wxString()
                                 : ( aActionResult.m_ErrorCode.IsEmpty()
                                             ? wxString( wxS( "action_failed" ) )
                                             : aActionResult.m_ErrorCode );

    if( aActionResult.m_Message.IsEmpty() )
    {
        result.m_Message = aActionResult.m_Success
                                   ? wxString( wxS( "Semantic UI action executed." ) )
                                   : wxString( wxS( "Semantic UI action failed." ) );
    }
    else
    {
        result.m_Message = RedactSemanticUiText( aActionResult.m_Message );
    }

    result.m_ResultJson = semanticUiActionResultJson(
            result, aActionRequest, aActionResult,
            aActionResult.m_Success ? "ui_action_executed" : "ui_action_failed" );
    return result;
}


wxString semanticToolStatus( const wxString& aPayloadJson,
                             const wxString& aFallbackStatus )
{
    nlohmann::json payload = nlohmann::json::parse(
            toUtf8String( aPayloadJson ), nullptr, false );

    if( payload.is_object() && payload.contains( "status" )
        && payload["status"].is_string() )
    {
        return wxString::FromUTF8(
                payload["status"].get_ref<const std::string&>().c_str() );
    }

    return aFallbackStatus;
}


AI_TOOL_EXECUTION_OUTPUT outputFromToolInvocationResult(
        const AI_TOOL_INVOCATION_RESULT& aResult,
        bool aStateChanged )
{
    nlohmann::json payload = nlohmann::json::parse(
            toUtf8String( aResult.m_ResultJson ), nullptr, false );
    const bool inputAlreadyEnvelope =
            payload.is_object() && payload.contains( "ok" )
            && payload.contains( "status" ) && payload.contains( "effect" )
            && payload.contains( "payload" );

    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_Succeeded = aResult.m_Allowed && aResult.m_ErrorCode.IsEmpty();
    output.m_Status =
            inputAlreadyEnvelope
                    ? wxString::FromUTF8(
                              payload["status"].get<std::string>().c_str() )
                    : semanticToolStatus(
                              aResult.m_ResultJson,
                              output.m_Succeeded
                                      ? wxString( wxS( "success" ) )
                                      : wxString( wxS( "failed" ) ) );
    output.m_Message = aResult.m_Message;
    output.m_ErrorCode = aResult.m_ErrorCode;
    output.m_PayloadJson =
            inputAlreadyEnvelope ? fromJson( payload["payload"] )
                                 : aResult.m_ResultJson;
    output.m_StateChanged = aStateChanged;
    return output;
}


AI_TOOL_INVOCATION_RESULT semanticUiActionResultFromArgs(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        const nlohmann::json& aArgs,
        const AI_SEMANTIC_UI_TREE_PROVIDER& aSemanticUiTreeProvider,
        const AI_SEMANTIC_UI_ACTION_INVOKER& aSemanticUiActionInvoker )
{
    if( !aSemanticUiTreeProvider || !aSemanticUiActionInvoker )
    {
        return deniedResult( aRequest, aToolCall, wxS( "handler_not_configured" ),
                             wxS( "No semantic UI action bridge is installed." ) );
    }

    wxString parseError;
    std::optional<AI_SEMANTIC_UI_ACTION_REQUEST> actionRequest =
            parseSemanticUiActionRequest( aArgs, parseError );

    if( !actionRequest )
        return deniedResult( aRequest, aToolCall, wxS( "malformed_arguments" ), parseError );

    const AI_SEMANTIC_UI_TREE tree = aSemanticUiTreeProvider();
    const AI_SEMANTIC_UI_NODE* node = tree.FindNode( actionRequest->m_NodeId );

    if( !node )
    {
        return deniedResult( aRequest, aToolCall, wxS( "unknown_node" ),
                             wxS( "semantic_ui_action node_id was not present in "
                                  "the current semantic UI tree." ) );
    }

    if( !node->m_Enabled )
    {
        return deniedResult( aRequest, aToolCall, wxS( "disabled_node" ),
                             wxS( "semantic_ui_action target node is disabled." ) );
    }

    if( node->m_RequiresUserConfirmation )
    {
        return deniedResult( aRequest, aToolCall,
                             wxS( "confirmation_required" ),
                             wxS( "semantic_ui_action target node requires direct "
                                  "user confirmation." ) );
    }

    if( !node->m_ActionName.IsEmpty()
        && node->m_ActionName != actionRequest->m_Action )
    {
        return deniedResult( aRequest, aToolCall, wxS( "unsupported_action" ),
                             wxS( "semantic_ui_action action does not match the "
                                  "current node action." ) );
    }

    actionRequest->m_UserConfirmed = false;
    AI_SEMANTIC_UI_ACTION_RESULT actionResult =
            aSemanticUiActionInvoker( *actionRequest );

    return semanticUiActionResult( aRequest, aToolCall, *actionRequest,
                                   actionResult );
}


wxString boardViewParametersSchemaJson()
{
    return fromJson( { { "type", "object" },
                       { "properties", nlohmann::json::object() },
                       { "additionalProperties", false } } );
}


wxString boardLayerVisibilityParametersSchemaJson()
{
    return fromJson( {
        { "type", "object" },
        { "additionalProperties", false },
        { "required", nlohmann::json::array( { "mode", "layers" } ) },
        { "properties",
          { { "mode",
              { { "type", "string" },
                { "enum", nlohmann::json::array( { "show", "hide", "only" } ) },
                { "description", "show and hide update named layers; only replaces the visible board-layer set." } } },
            { "layers",
              { { "type", "array" },
                { "minItems", 1 },
                { "maxItems", 64 },
                { "uniqueItems", true },
                { "items", { { "type", "string" }, { "minLength", 1 } } },
                { "description", "KiCad board-layer names such as F.Cu, B.Cu, or Edge.Cuts." } } } } }
    } );
}


wxString boardViewportNavigationParametersSchemaJson()
{
    const nlohmann::json pointSchema = {
        { "type", "object" },
        { "additionalProperties", false },
        { "properties",
          { { "x", { { "type", "number" } } },
            { "y", { { "type", "number" } } } } },
        { "required", nlohmann::json::array( { "x", "y" } ) }
    };
    const nlohmann::json regionSchema = {
        { "type", "object" },
        { "additionalProperties", false },
        { "properties",
          { { "x", { { "type", "number" } } },
            { "y", { { "type", "number" } } },
            { "width", { { "type", "number" }, { "exclusiveMinimum", 0 } } },
            { "height", { { "type", "number" }, { "exclusiveMinimum", 0 } } } } },
        { "required", nlohmann::json::array( { "x", "y", "width", "height" } ) }
    };

    return fromJson( {
        { "type", "object" },
        { "additionalProperties", false },
        { "required", nlohmann::json::array( { "operation" } ) },
        { "properties",
          { { "operation",
              { { "type", "string" },
                { "enum", nlohmann::json::array( { "zoom_in", "zoom_out", "fit_board",
                                                    "fit_selection", "fit_region", "center_on" } ) } } },
            { "factor",
              { { "type", "number" },
                { "exclusiveMinimum", 1.0 },
                { "maximum", 20.0 },
                { "description", "Optional zoom multiplier for zoom_in or zoom_out; defaults to 1.5." } } },
            { "center", pointSchema },
            { "region", regionSchema } } }
    } );
}


wxString semanticUiActionParametersSchemaJson()
{
    nlohmann::json schema = {
        { "type", "object" },
        { "required", nlohmann::json::array( { "node_id", "action" } ) },
        { "properties",
          { { "node_id", { { "type", "string" } } },
            { "action", { { "type", "string" } } },
            { "text", { { "type", "string" } } },
            { "checked", { { "type", "boolean" } } } } },
        { "additionalProperties", false }
    };

    return fromJson( schema );
}


} // namespace


AI_BOARD_VIEW_RESULT AI_BOARD_VIEW_RESULT::FromSnapshot( AI_VISUAL_SNAPSHOT aSnapshot, const wxString& aTarget,
                                                         double aCenterX, double aCenterY, double aScale,
                                                         size_t aHiddenItems )
{
    AI_BOARD_VIEW_RESULT result;
    if( !aSnapshot.HasPixels() )
    {
        result.m_ErrorCode = wxS( "board_view_capture_failed" );
        result.m_Message = aSnapshot.m_UnavailableReason.empty()
                ? wxString( wxS( "The canvas did not return image pixels." ) ) : aSnapshot.m_UnavailableReason;
        result.m_ResultJson = fromJson( { { "status", "board_view_capture_failed" },
                                          { "unavailable_reason", toUtf8String( result.m_Message ) } } );
        return result;
    }

    result.m_ResultJson = fromJson( {
        { "status", "board_view_captured" }, { "target", toUtf8String( aTarget ) },
        { "image", { { "attached_to_tool_result", true }, { "source", toUtf8String( aSnapshot.m_Source ) },
                     { "frame_id", toUtf8String( aSnapshot.m_FrameId ) },
                     { "frame_kind", toUtf8String( aSnapshot.m_FrameKind ) },
                     { "mime_type", toUtf8String( aSnapshot.m_MimeType ) },
                     { "width_px", aSnapshot.m_WidthPx }, { "height_px", aSnapshot.m_HeightPx },
                     { "byte_size", aSnapshot.m_ByteSize }, { "sidecar_json", toUtf8String( aSnapshot.m_SidecarJson ) } } },
        { "effective_view", { { "scope", "current_view" }, { "center", { { "x", aCenterX }, { "y", aCenterY } } },
                              { "scale", aScale }, { "rendered_hidden_item_count", aHiddenItems } } }
    } );
    result.m_Ok = true;
    result.m_Message = wxS( "Editor view captured." );
    result.m_Visual = std::move( aSnapshot );
    return result;
}


AI_BOARD_VIEW_TOOL::AI_BOARD_VIEW_TOOL( LIVE_CAPTURE aCapture )
{
    if( aCapture )
        m_Capture = [capture = std::move( aCapture )]( const auto& ) { return capture(); };
}


AI_BOARD_VIEW_TOOL::AI_BOARD_VIEW_TOOL( AI_BOARD_VIEW_SERVICE* aService, AI_BOARD_VIEW_SESSION_RESOLVER aResolver )
{
    if( aService )
        m_Capture = [aService, resolve = std::move( aResolver )]( const auto& ctx )
        {
            return aService->CaptureBoardView( ctx.m_Request, resolve ? resolve( ctx ) : nullptr );
        };
}


wxString AI_BOARD_VIEW_TOOL::Name() const
{
    return wxS( "kisurf_get_board_view" );
}


wxString AI_BOARD_VIEW_TOOL::Description() const
{
    return wxS( "Capture the currently visible PCB or schematic canvas as an image. "
                "This tool does not change layers, zoom, center, filters, or overlays. "
                "On PCB, use the dedicated layer-visibility or viewport-navigation tool first "
                "when a different live view is needed. In PCB Next Action, the runtime "
                "also renders the active hidden attempt into this current viewport." );
}


wxString AI_BOARD_VIEW_TOOL::ParametersSchemaJson() const
{
    return boardViewParametersSchemaJson();
}


nlohmann::json AI_BOARD_VIEW_TOOL::ResultPayloadSchema() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "status", { { "type", "string" } } },
            { "image", { { "type", "object" }, { "description", "Metadata for the attached model image." } } },
            { "effective_view",
              { { "type", "object" }, { "description", "The current editor center and scale that were captured." } } } } }
    };

    return payloadSchema;
}


AI_TOOL_EFFECT_CLASS AI_BOARD_VIEW_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::ReadOnly;
}


bool AI_BOARD_VIEW_TOOL::SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const
{
    return aProfile == AI_AGENT_PROFILE_KIND::Chat || aProfile == AI_AGENT_PROFILE_KIND::NextAction;
}


AI_TOOL_EXECUTION_OUTPUT AI_BOARD_VIEW_TOOL::Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                                      const nlohmann::json&            aArguments )
{
    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_StateChanged = false;

    if( !m_Capture )
    {
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "unavailable" );
        output.m_ErrorCode = wxS( "board_view_service_unavailable" );
        output.m_Message = wxS( "The active editor does not provide board-view capture." );
        output.m_PayloadJson =
                fromJson( { { "status", "board_view_service_unavailable" }, { "requested_view", aArguments } } );
        return output;
    }

    AI_BOARD_VIEW_RESULT result = m_Capture( aContext );

    output.m_Allowed = result.m_Ok;
    output.m_Succeeded = result.m_Ok;
    output.m_Status = result.m_Ok ? wxString( wxS( "board_view_captured" ) ) : wxString( wxS( "failed" ) );
    output.m_ErrorCode = result.m_ErrorCode;
    output.m_Message = result.m_Message;
    output.m_PayloadJson = result.m_ResultJson;
    output.m_Visual = std::move( result.m_Visual );
    return output;
}


AI_BOARD_LAYER_VISIBILITY_TOOL::AI_BOARD_LAYER_VISIBILITY_TOOL(
        AI_BOARD_VIEW_CONTROL_SERVICE* aService ) :
        m_Service( aService )
{
}


wxString AI_BOARD_LAYER_VISIBILITY_TOOL::Name() const
{
    return wxS( "kisurf_set_board_layer_visibility" );
}


wxString AI_BOARD_LAYER_VISIBILITY_TOOL::Description() const
{
    return wxS( "Change which named PCB board layers are visible in the current editor. "
                "The change is applied to the user's live canvas and remains active. "
                "This tool does not capture an image or change the viewport." );
}


wxString AI_BOARD_LAYER_VISIBILITY_TOOL::ParametersSchemaJson() const
{
    return boardLayerVisibilityParametersSchemaJson();
}


nlohmann::json AI_BOARD_LAYER_VISIBILITY_TOOL::ResultPayloadSchema() const
{
    return {
        { "type", "object" },
        { "properties",
          { { "status", { { "type", "string" } } },
            { "visible_layers",
              { { "type", "array" }, { "items", { { "type", "string" } } } } } } }
    };
}


AI_TOOL_EFFECT_CLASS AI_BOARD_LAYER_VISIBILITY_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::EditorViewMutation;
}


bool AI_BOARD_LAYER_VISIBILITY_TOOL::SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const
{
    return aProfile == AI_AGENT_PROFILE_KIND::Chat
           || aProfile == AI_AGENT_PROFILE_KIND::NextAction;
}


AI_TOOL_EXECUTION_OUTPUT AI_BOARD_LAYER_VISIBILITY_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT&, const nlohmann::json& aArguments )
{
    AI_TOOL_EXECUTION_OUTPUT output;

    if( !m_Service )
    {
        output.m_Allowed = false;
        output.m_Status = wxS( "unavailable" );
        output.m_ErrorCode = wxS( "board_view_control_service_unavailable" );
        output.m_Message = wxS( "The active editor does not provide board-layer visibility control." );
        output.m_PayloadJson = fromJson( { { "status", "board_view_control_service_unavailable" } } );
        return output;
    }

    AI_BOARD_VIEW_CONTROL_RESULT result =
            m_Service->SetLayerVisibility( fromJson( aArguments ) );
    output.m_Allowed = result.m_Ok;
    output.m_Succeeded = result.m_Ok;
    output.m_Status = result.m_Ok ? wxString( wxS( "layer_visibility_updated" ) )
                                 : wxString( wxS( "failed" ) );
    output.m_ErrorCode = result.m_ErrorCode;
    output.m_Message = result.m_Message;
    output.m_PayloadJson = result.m_ResultJson;
    output.m_StateChanged = result.m_Ok;
    return output;
}


AI_BOARD_VIEWPORT_NAVIGATION_TOOL::AI_BOARD_VIEWPORT_NAVIGATION_TOOL(
        AI_BOARD_VIEW_CONTROL_SERVICE* aService ) :
        m_Service( aService )
{
}


wxString AI_BOARD_VIEWPORT_NAVIGATION_TOOL::Name() const
{
    return wxS( "kisurf_navigate_board_view" );
}


wxString AI_BOARD_VIEWPORT_NAVIGATION_TOOL::Description() const
{
    return wxS( "Navigate the user's current PCB viewport by zooming, fitting, or "
                "centering. The new viewport remains visible in the editor. This "
                "tool does not change layer visibility or capture an image." );
}


wxString AI_BOARD_VIEWPORT_NAVIGATION_TOOL::ParametersSchemaJson() const
{
    return boardViewportNavigationParametersSchemaJson();
}


nlohmann::json AI_BOARD_VIEWPORT_NAVIGATION_TOOL::ResultPayloadSchema() const
{
    return {
        { "type", "object" },
        { "properties",
          { { "status", { { "type", "string" } } },
            { "operation", { { "type", "string" } } },
            { "center", { { "type", "object" } } },
            { "scale", { { "type", "number" } } } } }
    };
}


AI_TOOL_EFFECT_CLASS AI_BOARD_VIEWPORT_NAVIGATION_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::EditorViewMutation;
}


bool AI_BOARD_VIEWPORT_NAVIGATION_TOOL::SupportsProfile(
        AI_AGENT_PROFILE_KIND aProfile ) const
{
    return aProfile == AI_AGENT_PROFILE_KIND::Chat
           || aProfile == AI_AGENT_PROFILE_KIND::NextAction;
}


AI_TOOL_EXECUTION_OUTPUT AI_BOARD_VIEWPORT_NAVIGATION_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    AI_TOOL_EXECUTION_OUTPUT output;

    if( !m_Service )
    {
        output.m_Allowed = false;
        output.m_Status = wxS( "unavailable" );
        output.m_ErrorCode = wxS( "board_view_control_service_unavailable" );
        output.m_Message = wxS( "The active editor does not provide board viewport navigation." );
        output.m_PayloadJson = fromJson( { { "status", "board_view_control_service_unavailable" } } );
        return output;
    }

    AI_BOARD_VIEW_CONTROL_RESULT result =
            m_Service->NavigateBoardView( aContext.m_Request, fromJson( aArguments ) );
    output.m_Allowed = result.m_Ok;
    output.m_Succeeded = result.m_Ok;
    output.m_Status = result.m_Ok ? wxString( wxS( "board_view_navigated" ) )
                                 : wxString( wxS( "failed" ) );
    output.m_ErrorCode = result.m_ErrorCode;
    output.m_Message = result.m_Message;
    output.m_PayloadJson = result.m_ResultJson;
    output.m_StateChanged = result.m_Ok;
    return output;
}


AI_SEMANTIC_UI_ACTION_TOOL::AI_SEMANTIC_UI_ACTION_TOOL(
        AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
        AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker,
        RUN_ON_UI_THREAD aRunOnUiThread ) :
        m_RunOnUiThread( std::move( aRunOnUiThread ) ),
        m_SemanticUiTreeProvider( std::move( aSemanticUiTreeProvider ) ),
        m_SemanticUiActionInvoker( std::move( aSemanticUiActionInvoker ) )
{
}


wxString AI_SEMANTIC_UI_ACTION_TOOL::Name() const
{
    return wxS( "kisurf_invoke_semantic_ui_action" );
}


wxString AI_SEMANTIC_UI_ACTION_TOOL::Description() const
{
    return wxS( "Invoke a safe semantic UI action." );
}


wxString AI_SEMANTIC_UI_ACTION_TOOL::ParametersSchemaJson() const
{
    return semanticUiActionParametersSchemaJson();
}


nlohmann::json AI_SEMANTIC_UI_ACTION_TOOL::ResultPayloadSchema() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "status", { { "type", "string" } } },
            { "focused_node_id", { { "type", "string" } } },
            { "result",
              { { "type", "object" },
                { "description",
                  "Runtime-specific semantic UI action result facts." } } } } }
    };

    return payloadSchema;
}


AI_TOOL_EFFECT_CLASS AI_SEMANTIC_UI_ACTION_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::LiveMutation;
}


bool AI_SEMANTIC_UI_ACTION_TOOL::SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const
{
    return aProfile == AI_AGENT_PROFILE_KIND::Chat;
}


AI_TOOL_EXECUTION_OUTPUT AI_SEMANTIC_UI_ACTION_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    AI_TOOL_CALL_RECORD toolCall = aContext.m_ToolCall;
    toolCall.m_ToolName = Name();
    toolCall.m_ArgumentsJson = fromJson( aArguments );

    AI_TOOL_INVOCATION_RESULT result;
    auto invoke = [&]
    {
        const auto& request = aContext.m_Request;
        if( request.m_CancelCheck && request.m_CancelCheck() )
            result = deniedResult( request, toolCall, wxS( "request_cancelled" ),
                                   wxS( "Request stopped before UI action." ) );
        else
            result = semanticUiActionResultFromArgs( request, toolCall, aArguments,
                                                     m_SemanticUiTreeProvider, m_SemanticUiActionInvoker );
    };
    if( !m_RunOnUiThread )
        invoke();
    else if( !m_RunOnUiThread( invoke ) )
        result = deniedResult( aContext.m_Request, toolCall, wxS( "editor_unavailable" ),
                               wxS( "Editor is no longer available." ) );

    return outputFromToolInvocationResult( result, result.m_Executed );
}


AI_SEMANTIC_TOOL_CALL_HANDLER::AI_SEMANTIC_TOOL_CALL_HANDLER(
        AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
        AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker ) :
        m_SemanticUiTreeProvider( std::move( aSemanticUiTreeProvider ) ),
        m_SemanticUiActionInvoker( std::move( aSemanticUiActionInvoker ) )
{
}


AI_TOOL_INVOCATION_RESULT AI_SEMANTIC_TOOL_CALL_HANDLER::HandleToolCall(
        const AI_PROVIDER_REQUEST& aRequest, const AI_TOOL_CALL_RECORD& aToolCall )
{
    if( !supportedTool( aToolCall.m_ToolName ) )
    {
        return deniedResult( aRequest, aToolCall, wxS( "unknown_tool" ),
                             wxS( "Unsupported KiSurf semantic tool call." ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_invoke_semantic_ui_action" ) )
    {
        if( !m_SemanticUiTreeProvider || !m_SemanticUiActionInvoker )
        {
            return deniedResult( aRequest, aToolCall, wxS( "handler_not_configured" ),
                                 wxS( "No semantic UI action bridge is installed." ) );
        }

        wxString parseError;
        std::optional<nlohmann::json> args = parseObjectArguments( aToolCall, parseError );

        if( !args )
        {
            return deniedResult( aRequest, aToolCall, wxS( "malformed_arguments" ),
                                 parseError );
        }

        std::optional<AI_SEMANTIC_UI_ACTION_REQUEST> actionRequest =
                parseSemanticUiActionRequest( *args, parseError );

        if( !actionRequest )
        {
            return deniedResult( aRequest, aToolCall, wxS( "malformed_arguments" ),
                                 parseError );
        }

        const AI_SEMANTIC_UI_TREE tree = m_SemanticUiTreeProvider();
        const AI_SEMANTIC_UI_NODE* node = tree.FindNode( actionRequest->m_NodeId );

        if( !node )
        {
            return deniedResult( aRequest, aToolCall, wxS( "unknown_node" ),
                                 wxS( "semantic_ui_action node_id was not present in "
                                      "the current semantic UI tree." ) );
        }

        if( !node->m_Enabled )
        {
            return deniedResult( aRequest, aToolCall, wxS( "disabled_node" ),
                                 wxS( "semantic_ui_action target node is disabled." ) );
        }

        if( node->m_RequiresUserConfirmation )
        {
            return deniedResult( aRequest, aToolCall,
                                 wxS( "confirmation_required" ),
                                 wxS( "semantic_ui_action target node requires direct "
                                      "user confirmation." ) );
        }

        if( !node->m_ActionName.IsEmpty()
            && node->m_ActionName != actionRequest->m_Action )
        {
            return deniedResult( aRequest, aToolCall, wxS( "unsupported_action" ),
                                 wxS( "semantic_ui_action action does not match the "
                                      "current node action." ) );
        }

        actionRequest->m_UserConfirmed = false;
        AI_SEMANTIC_UI_ACTION_RESULT actionResult =
                m_SemanticUiActionInvoker( *actionRequest );

        return semanticUiActionResult( aRequest, aToolCall, *actionRequest,
                                       actionResult );
    }

    return deniedResult( aRequest, aToolCall, wxS( "unknown_tool" ),
                         wxS( "Unsupported KiSurf semantic tool call." ) );
}
