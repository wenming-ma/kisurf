#include <kisurf/ai/ai_openai_compat_adapter.h>

#include <nlohmann/json.hpp>

#include <string>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


nlohmann::json parseObjectOrEmpty( const wxString& aJson )
{
    nlohmann::json parsed = nlohmann::json::parse( toUtf8String( aJson ), nullptr, false );
    return parsed.is_object() ? std::move( parsed ) : nlohmann::json::object();
}


nlohmann::json messageContent( const AI_MODEL_MESSAGE& aMessage )
{
    if( !aMessage.m_Visual.HasPixels() )
        return toUtf8String( aMessage.m_Text );

    nlohmann::json content = nlohmann::json::array();

    if( !aMessage.m_Text.IsEmpty() )
    {
        content.push_back( { { "type", "text" }, { "text", toUtf8String( aMessage.m_Text ) } } );
    }

    content.push_back(
            { { "type", "image_url" }, { "image_url", { { "url", toUtf8String( aMessage.m_Visual.m_DataUri ) } } } } );
    return content;
}


nlohmann::json toolCallJson( const AI_TOOL_CALL_RECORD& aToolCall )
{
    const wxString arguments =
            aToolCall.m_ArgumentsJson.IsEmpty() ? wxString( wxS( "{}" ) ) : aToolCall.m_ArgumentsJson;

    return { { "id", toUtf8String( aToolCall.m_ToolCallId ) },
             { "type", "function" },
             { "function",
               { { "name", toUtf8String( aToolCall.m_ToolName ) }, { "arguments", toUtf8String( arguments ) } } } };
}


nlohmann::json modelMessageJson( const AI_MODEL_MESSAGE& aMessage )
{
    nlohmann::json message = { { "role", toUtf8String( aMessage.m_Role ) } };

    if( aMessage.m_Role == wxS( "tool" ) && aMessage.m_ToolResult )
    {
        message["tool_call_id"] = toUtf8String( aMessage.m_ToolResult->m_ToolCallId );
        message["content"] = toUtf8String( aMessage.m_Text );
        return message;
    }

    if( !aMessage.m_Text.IsEmpty() || aMessage.m_Visual.HasPixels() )
        message["content"] = messageContent( aMessage );
    else if( aMessage.m_Role == wxS( "assistant" ) )
        message["content"] = nullptr;
    else
        message["content"] = "";

    if( !aMessage.m_ToolCalls.empty() )
    {
        message["tool_calls"] = nlohmann::json::array();

        for( const AI_TOOL_CALL_RECORD& toolCall : aMessage.m_ToolCalls )
            message["tool_calls"].push_back( toolCallJson( toolCall ) );
    }

    return message;
}


nlohmann::json responseFormatJson( const AI_MODEL_RESPONSE_FORMAT& aFormat )
{
    switch( aFormat.m_Kind )
    {
    case AI_MODEL_RESPONSE_FORMAT_KIND::JsonObject: return { { "type", "json_object" } };

    case AI_MODEL_RESPONSE_FORMAT_KIND::JsonSchema:
        return { { "type", "json_schema" },
                 { "json_schema",
                   { { "name", toUtf8String( aFormat.m_Name ) },
                     { "strict", aFormat.m_Strict },
                     { "schema", parseObjectOrEmpty( aFormat.m_SchemaJson ) } } } };

    case AI_MODEL_RESPONSE_FORMAT_KIND::Text:
    default: return nlohmann::json();
    }
}
} // namespace


wxString AI_OPENAI_COMPAT_CONTEXT_ADAPTER::BuildRequestBody( const AI_PROVIDER_CONTEXT& aContext,
                                                             const wxString& aModel, bool aStream )
{
    nlohmann::json body = { { "model", toUtf8String( aModel ) }, { "temperature", 0.2 } };
    nlohmann::json messages = nlohmann::json::array();

    if( !aContext.m_SystemPrompt.IsEmpty() )
    {
        messages.push_back( { { "role", "system" }, { "content", toUtf8String( aContext.m_SystemPrompt ) } } );
    }

    if( !aContext.m_HistorySummary.IsEmpty() )
    {
        messages.push_back( { { "role", "system" },
                              { "content", toUtf8String( wxS( "Earlier conversation summary:\n" )
                                                         + aContext.m_HistorySummary ) } } );
    }

    for( const AI_MODEL_MESSAGE& message : aContext.m_Messages )
        messages.push_back( modelMessageJson( message ) );

    body["messages"] = std::move( messages );

    if( !aContext.m_Tools.empty() )
    {
        nlohmann::json tools = nlohmann::json::array();

        for( const AI_MODEL_TOOL_DEFINITION& tool : aContext.m_Tools )
        {
            tools.push_back( { { "type", "function" },
                               { "function",
                                 { { "name", toUtf8String( tool.m_Name ) },
                                   { "description", toUtf8String( tool.m_Description ) },
                                   { "parameters", parseObjectOrEmpty( tool.m_ParametersSchemaJson ) } } } } );
        }

        body["tools"] = std::move( tools );
        body["parallel_tool_calls"] = aContext.m_AllowToolCallBatch;

        switch( aContext.m_ToolChoice )
        {
        case AI_MODEL_TOOL_CHOICE::None: body["tool_choice"] = "none"; break;

        case AI_MODEL_TOOL_CHOICE::Required: body["tool_choice"] = "required"; break;

        case AI_MODEL_TOOL_CHOICE::Auto:
        default: body["tool_choice"] = "auto"; break;
        }
    }

    nlohmann::json responseFormat = responseFormatJson( aContext.m_ResponseFormat );

    if( responseFormat.is_object() )
        body["response_format"] = std::move( responseFormat );

    if( aStream )
        body["stream"] = true;

    return wxString::FromUTF8( body.dump().c_str() );
}
