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
    const nlohmann::json pointSchema = { { "type", "object" },
                                         { "additionalProperties", false },
                                         { "properties",
                                           { { "x", { { "type", "number" } } }, { "y", { { "type", "number" } } } } },
                                         { "required", nlohmann::json::array( { "x", "y" } ) } };

    const nlohmann::json regionSchema = { { "type", "object" },
                                          { "additionalProperties", false },
                                          { "properties",
                                            { { "x", { { "type", "number" } } },
                                              { "y", { { "type", "number" } } },
                                              { "width", { { "type", "number" }, { "exclusiveMinimum", 0 } } },
                                              { "height", { { "type", "number" }, { "exclusiveMinimum", 0 } } } } },
                                          { "required", nlohmann::json::array( { "x", "y", "width", "height" } ) } };

    nlohmann::json centerSchema = pointSchema;
    centerSchema["description"] = "Optional world-coordinate center override.";

    nlohmann::json schema = {
        { "type", "object" },
        { "additionalProperties", false },
        { "properties",
          { { "scope",
              { { "type", "string" },
                { "enum", nlohmann::json::array( { "current_view", "board", "selection", "region" } ) },
                { "description", "Choose the area to frame. region requires region; selection uses the current editor "
                                 "selection." } } },
            { "region", regionSchema },
            { "center", centerSchema },
            { "zoom",
              { { "type", "number" },
                { "minimum", 0.05 },
                { "maximum", 20.0 },
                { "description", "Zoom multiplier applied after scope framing; 1 keeps the framed scale." } } },
            { "visible_layers",
              { { "type", "array" },
                { "maxItems", 64 },
                { "items", { { "type", "string" }, { "minLength", 1 } } },
                { "description", "If present, show only these named board layers before capture." } } },
            { "hidden_layers",
              { { "type", "array" },
                { "maxItems", 64 },
                { "items", { { "type", "string" }, { "minLength", 1 } } },
                { "description", "Named board layers to hide before capture." } } },
            { "include_item_types",
              { { "type", "array" },
                { "uniqueItems", true },
                { "items",
                  { { "type", "string" },
                    { "enum", nlohmann::json::array( { "tracks", "vias", "pads", "zones", "footprints" } ) } } },
                { "description", "If present, show only these supported PCB item categories." } } },
            { "exclude_item_types",
              { { "type", "array" },
                { "uniqueItems", true },
                { "items",
                  { { "type", "string" },
                    { "enum", nlohmann::json::array( { "tracks", "vias", "pads", "zones", "footprints" } ) } } },
                { "description", "Supported PCB item categories to hide." } } },
            { "include_overlays",
              { { "type", "boolean" },
                { "description", "Include current selection, cursor, ratsnest, and editor overlays." } } },
            { "max_edge_pixels",
              { { "type", "integer" },
                { "minimum", 256 },
                { "maximum", 2048 },
                { "description", "Maximum width or height of the returned image." } } } } }
    };

    return fromJson( schema );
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


AI_BOARD_VIEW_TOOL::AI_BOARD_VIEW_TOOL( AI_BOARD_VIEW_SERVICE*         aService,
                                        AI_BOARD_VIEW_SESSION_RESOLVER aSessionResolver ) :
        m_Service( aService ),
        m_SessionResolver( std::move( aSessionResolver ) )
{
}


wxString AI_BOARD_VIEW_TOOL::Name() const
{
    return wxS( "kisurf_get_board_view" );
}


wxString AI_BOARD_VIEW_TOOL::Description() const
{
    return wxS( "Capture one current editor image on demand. Choose the area, "
                "center, zoom, board-layer visibility, supported PCB item "
                "categories, overlays, and output size. In Chat this captures "
                "the live board; in Next Action it includes the active hidden "
                "attempt when one exists. The runtime selects that target, not "
                "the model." );
}


wxString AI_BOARD_VIEW_TOOL::ParametersSchemaJson() const
{
    return boardViewParametersSchemaJson();
}


wxString AI_BOARD_VIEW_TOOL::ResultSchemaJson() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "status", { { "type", "string" } } },
            { "image", { { "type", "object" }, { "description", "Metadata for the attached model image." } } },
            { "effective_view",
              { { "type", "object" }, { "description", "Area, layers, filters, and scale used." } } } } }
    };

    return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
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

    if( !m_Service )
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

    const AI_EXECUTION_SESSION* hiddenSession = m_SessionResolver ? m_SessionResolver( aContext ) : nullptr;
    AI_BOARD_VIEW_RESULT        result =
            m_Service->CaptureBoardView( aContext.m_Request, fromJson( aArguments ), hiddenSession );

    output.m_Allowed = result.m_Ok;
    output.m_Succeeded = result.m_Ok;
    output.m_Status = result.m_Ok ? wxString( wxS( "board_view_captured" ) ) : wxString( wxS( "failed" ) );
    output.m_ErrorCode = result.m_ErrorCode;
    output.m_Message = result.m_Message;
    output.m_PayloadJson = result.m_ResultJson;
    output.m_Visual = std::move( result.m_Visual );
    return output;
}


AI_SEMANTIC_UI_ACTION_TOOL::AI_SEMANTIC_UI_ACTION_TOOL(
        AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
        AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker ) :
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


wxString AI_SEMANTIC_UI_ACTION_TOOL::ResultSchemaJson() const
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

    return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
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

    AI_TOOL_INVOCATION_RESULT result = semanticUiActionResultFromArgs(
            aContext.m_Request, toolCall, aArguments, m_SemanticUiTreeProvider,
            m_SemanticUiActionInvoker );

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
