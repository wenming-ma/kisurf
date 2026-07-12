#pragma once

#include <kisurf/ai/ai_openai_compat_adapter.h>
#include <kisurf/ai/ai_provider_input_compiler.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <nlohmann/json.hpp>

#include <string>

inline std::string AiTestUtf8( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


inline wxString AiTestFromUtf8( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


inline std::vector<AI_MODEL_TOOL_DEFINITION> AiTestModelToolsFromOpenAiCatalog( const wxString& aCatalogJson )
{
    std::vector<AI_MODEL_TOOL_DEFINITION> tools;
    nlohmann::json                        catalog = nlohmann::json::parse( AiTestUtf8( aCatalogJson ), nullptr, false );

    if( catalog.is_object() && catalog.contains( "tools" ) )
        catalog = catalog["tools"];

    if( !catalog.is_array() )
        return tools;

    for( const nlohmann::json& item : catalog )
    {
        if( !item.is_object() || !item.contains( "function" ) || !item["function"].is_object() )
        {
            continue;
        }

        const nlohmann::json&    function = item["function"];
        AI_MODEL_TOOL_DEFINITION tool;
        tool.m_Name = AiTestFromUtf8( function.value( "name", std::string() ) );
        tool.m_Description = AiTestFromUtf8( function.value( "description", std::string() ) );
        tool.m_ParametersSchemaJson = AiTestFromUtf8( function.value( "parameters", nlohmann::json::object() ).dump() );
        tools.push_back( std::move( tool ) );
    }

    return tools;
}


inline AI_MODEL_RESPONSE_FORMAT AiTestResponseFormatFromOpenAiJson( const wxString& aFormatJson )
{
    AI_MODEL_RESPONSE_FORMAT result;
    nlohmann::json           format = nlohmann::json::parse( AiTestUtf8( aFormatJson ), nullptr, false );

    if( !format.is_object() )
        return result;

    const std::string type = format.value( "type", std::string() );

    if( type == "json_object" )
    {
        result.m_Kind = AI_MODEL_RESPONSE_FORMAT_KIND::JsonObject;
    }
    else if( type == "json_schema" && format.contains( "json_schema" ) && format["json_schema"].is_object() )
    {
        const nlohmann::json& schema = format["json_schema"];
        result.m_Kind = AI_MODEL_RESPONSE_FORMAT_KIND::JsonSchema;
        result.m_Name = AiTestFromUtf8( schema.value( "name", std::string() ) );
        result.m_Strict = schema.value( "strict", false );
        result.m_SchemaJson = AiTestFromUtf8( schema.value( "schema", nlohmann::json::object() ).dump() );
    }

    return result;
}


inline wxString AiTestCompiledCurrentUserText( const AI_PROVIDER_REQUEST& aRequest )
{
    const AI_MODEL_MESSAGE* lastUserMessage = nullptr;

    for( auto it = aRequest.m_Context.m_Messages.rbegin(); it != aRequest.m_Context.m_Messages.rend(); ++it )
    {
        if( it->m_Role != wxS( "user" ) )
            continue;

        if( it->m_Text.StartsWith( wxS( "User request:\n" ) ) )
            return it->m_Text;

        if( !lastUserMessage )
            lastUserMessage = &*it;
    }

    return lastUserMessage ? lastUserMessage->m_Text : wxString();
}


inline wxString AiTestOpenAiRequestBodyJson( AI_PROVIDER_REQUEST aRequest,
                                             const wxString& aDefaultSystemPrompt = wxS( "Default system prompt." ) )
{
    if( aRequest.m_Context.m_SystemPrompt.IsEmpty() )
        aRequest.m_Context.m_SystemPrompt = aDefaultSystemPrompt;

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( aRequest );
    return AI_OPENAI_COMPAT_CONTEXT_ADAPTER::BuildRequestBody( compiled.m_Context, wxS( "test-model" ), false );
}


inline wxString AiTestOpenAiMessagesJson( AI_PROVIDER_REQUEST aRequest,
                                          const wxString&     aDefaultSystemPrompt = wxS( "Default system prompt." ) )
{
    nlohmann::json body = nlohmann::json::parse(
            AiTestUtf8( AiTestOpenAiRequestBodyJson( std::move( aRequest ), aDefaultSystemPrompt ) ) );
    return AiTestFromUtf8( body["messages"].dump() );
}


inline wxString AiTestOpenAiToolsJson( const std::vector<AI_MODEL_TOOL_DEFINITION>& aTools )
{
    AI_PROVIDER_CONTEXT context;
    context.m_Tools = aTools;
    nlohmann::json body = nlohmann::json::parse(
            AiTestUtf8( AI_OPENAI_COMPAT_CONTEXT_ADAPTER::BuildRequestBody( context, wxS( "test-model" ), false ) ) );
    return AiTestFromUtf8( body.value( "tools", nlohmann::json::array() ).dump() );
}


inline wxString AiTestProjectToolCatalogJson( const AI_TOOL_REGISTRY& aRegistry, AI_AGENT_PROFILE_KIND aProfile )
{
    return AiTestOpenAiToolsJson( aRegistry.ProjectModelTools( aProfile ) );
}


inline size_t AiTestModelToolsChars( const std::vector<AI_MODEL_TOOL_DEFINITION>& aTools )
{
    size_t chars = 0;

    for( const AI_MODEL_TOOL_DEFINITION& tool : aTools )
    {
        chars += tool.m_Name.length() + tool.m_Description.length() + tool.m_ParametersSchemaJson.length();
    }

    return chars;
}
