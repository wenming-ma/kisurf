#include <boost/test/unit_test.hpp>
#include <json_common.h>
#include <kisurf/ai/ai_provider_input_compiler.h>
#include <kisurf/ai/ai_next_action_runtime.h>
#include <kisurf/ai/ai_provider.h>
#include <thread_pool.h>

#include "ai_test_provider_context.h"

#include <wx/utils.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <wx/filename.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace
{
static std::string readAiProviderSource()
{
    std::filesystem::path dir = std::filesystem::current_path();
    const std::filesystem::path relative =
            std::filesystem::path( "common" ) / "kisurf" / "ai" / "ai_provider.cpp";

    for( int depth = 0; depth < 8; ++depth )
    {
        const std::filesystem::path path = dir / relative;
        std::ifstream               in( path, std::ios::binary );

        if( in.good() )
        {
            std::ostringstream buffer;
            buffer << in.rdbuf();
            return buffer.str();
        }

        if( !dir.has_parent_path() || dir.parent_path() == dir )
            break;

        dir = dir.parent_path();
    }

    BOOST_FAIL( "Unable to read source file: " << relative.string() );
    return std::string();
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


#ifdef _WIN32
class LOOPBACK_SSE_SERVER
{
public:
    LOOPBACK_SSE_SERVER()
    {
        m_WsaStarted = WSAStartup( MAKEWORD( 2, 2 ), &m_WsaData ) == 0;
    }

    ~LOOPBACK_SSE_SERVER()
    {
        Join();

        if( m_Server != INVALID_SOCKET )
            closesocket( m_Server );

        if( m_WsaStarted )
            WSACleanup();
    }

    bool Start( const std::string& aSseBody, const std::string& aContentType = "text/event-stream" )
    {
        if( !m_WsaStarted )
            return false;

        m_Response = "HTTP/1.1 200 OK\r\n"
                     "Content-Type: " + aContentType + "\r\n"
                     "Connection: close\r\n"
                     "Content-Length: "
                     + std::to_string( aSseBody.size() )
                     + "\r\n\r\n"
                     + aSseBody;

        m_Server = socket( AF_INET, SOCK_STREAM, IPPROTO_TCP );

        if( m_Server == INVALID_SOCKET )
            return false;

        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
        address.sin_port = 0;

        if( bind( m_Server, reinterpret_cast<sockaddr*>( &address ), sizeof( address ) )
            == SOCKET_ERROR )
        {
            return false;
        }

        int addressLength = sizeof( address );

        if( getsockname( m_Server, reinterpret_cast<sockaddr*>( &address ),
                         &addressLength ) == SOCKET_ERROR )
        {
            return false;
        }

        m_Port = ntohs( address.sin_port );

        if( listen( m_Server, 1 ) == SOCKET_ERROR )
            return false;

        m_Thread = std::thread(
                [this]()
                {
                    run();
                } );
        return true;
    }

    uint16_t Port() const
    {
        return m_Port;
    }

    void Join()
    {
        if( m_Thread.joinable() )
            m_Thread.join();
    }

    const std::string& RequestText() const
    {
        return m_RequestText;
    }

private:
    static size_t contentLengthFromHeaders( const std::string& aRequest )
    {
        std::string lower = aRequest;
        std::transform( lower.begin(), lower.end(), lower.begin(),
                        []( unsigned char aChar )
                        {
                            return static_cast<char>( std::tolower( aChar ) );
                        } );

        constexpr char key[] = "content-length:";
        size_t keyPos = lower.find( key );

        if( keyPos == std::string::npos )
            return 0;

        keyPos += sizeof( key ) - 1;
        size_t endPos = lower.find( "\r\n", keyPos );
        std::string value = lower.substr( keyPos, endPos - keyPos );
        char* end = nullptr;
        unsigned long long parsed = std::strtoull( value.c_str(), &end, 10 );
        return static_cast<size_t>( parsed );
    }

    void run()
    {
        fd_set readSet;
        FD_ZERO( &readSet );
        FD_SET( m_Server, &readSet );

        timeval acceptTimeout = {};
        acceptTimeout.tv_sec = 5;

        if( select( 0, &readSet, nullptr, nullptr, &acceptTimeout ) <= 0 )
            return;

        SOCKET client = accept( m_Server, nullptr, nullptr );

        if( client == INVALID_SOCKET )
            return;

        const DWORD receiveTimeoutMs = 5000;
        setsockopt( client, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<const char*>( &receiveTimeoutMs ),
                    sizeof( receiveTimeoutMs ) );

        std::string request;
        char        buffer[2048];

        while( true )
        {
            int bytes = recv( client, buffer, sizeof( buffer ), 0 );

            if( bytes <= 0 )
                break;

            request.append( buffer, static_cast<size_t>( bytes ) );

            size_t headerEnd = request.find( "\r\n\r\n" );

            if( headerEnd == std::string::npos )
                continue;

            size_t bodyStart = headerEnd + 4;
            size_t bodyBytes = request.size() - bodyStart;

            if( bodyBytes >= contentLengthFromHeaders( request ) )
                break;
        }

        m_RequestText = std::move( request );

        const char* remaining = m_Response.data();
        size_t      remainingSize = m_Response.size();

        while( remainingSize > 0 )
        {
            int sent = send( client, remaining,
                             static_cast<int>( std::min<size_t>(
                                     remainingSize, 2048 ) ),
                             0 );

            if( sent <= 0 )
                break;

            remaining += sent;
            remainingSize -= static_cast<size_t>( sent );
        }

        shutdown( client, SD_SEND );
        closesocket( client );
    }

    WSADATA     m_WsaData = {};
    bool        m_WsaStarted = false;
    SOCKET      m_Server = INVALID_SOCKET;
    uint16_t    m_Port = 0;
    std::thread m_Thread;
    std::string m_Response;
    std::string m_RequestText;
};
#endif

class ENV_GUARD
{
public:
    explicit ENV_GUARD( wxString aName ) :
            m_Name( std::move( aName ) ),
            m_HadValue( wxGetEnv( m_Name, &m_Value ) )
    {
    }

    ~ENV_GUARD()
    {
        if( m_HadValue )
            wxSetEnv( m_Name, m_Value );
        else
            wxUnsetEnv( m_Name );
    }

private:
    wxString m_Name;
    wxString m_Value;
    bool     m_HadValue = false;
};


wxString missingModelConfigPath()
{
    wxString path = wxFileName::CreateTempFileName( wxS( "kisurf_ai_provider_model" ) );
    wxRemoveFile( path );
    return path;
}


bool pointSchemaRequiresXY( const nlohmann::json& aSchema )
{
    auto requiresFields =
            []( const nlohmann::json& aCandidate, const char* aX, const char* aY )
            {
                return aCandidate.contains( "required" )
                       && std::find( aCandidate["required"].begin(),
                                     aCandidate["required"].end(), aX )
                                  != aCandidate["required"].end()
                       && std::find( aCandidate["required"].begin(),
                                     aCandidate["required"].end(), aY )
                                  != aCandidate["required"].end();
            };

    if( requiresFields( aSchema, "x", "y" ) )
        return true;

    if( !aSchema.contains( "anyOf" ) || !aSchema["anyOf"].is_array() )
        return false;

    return std::any_of( aSchema["anyOf"].begin(), aSchema["anyOf"].end(),
                        [&]( const nlohmann::json& aVariant )
                        {
                            return requiresFields( aVariant, "x", "y" );
                        } );
}


bool pointSchemaSupportsModelFacingShortcuts( const nlohmann::json& aSchema )
{
    if( !pointSchemaRequiresXY( aSchema ) || !aSchema.contains( "anyOf" )
        || !aSchema["anyOf"].is_array() )
    {
        return false;
    }

    bool sawMmObject = false;
    bool sawMmArray = false;

    for( const nlohmann::json& variant : aSchema["anyOf"] )
    {
        if( variant.value( "type", std::string() ) == "array"
            && variant.value( "minItems", 0 ) == 2
            && variant.value( "maxItems", 0 ) == 2 )
        {
            sawMmArray = true;
        }

        if( variant.contains( "required" )
            && std::find( variant["required"].begin(), variant["required"].end(),
                          "x_mm" )
                       != variant["required"].end()
            && std::find( variant["required"].begin(), variant["required"].end(),
                          "y_mm" )
                       != variant["required"].end() )
        {
            sawMmObject = true;
        }
    }

    return sawMmObject && sawMmArray;
}


bool boxSchemaSupportsCanonicalForms( const nlohmann::json& aSchema )
{
    if( !aSchema.is_object() || !aSchema.contains( "anyOf" )
        || !aSchema["anyOf"].is_array() )
    {
        return false;
    }

    bool sawOriginSizeBox = false;
    bool sawMinMaxBox = false;

    for( const nlohmann::json& variant : aSchema["anyOf"] )
    {
        if( !variant.is_object() || !variant.contains( "properties" )
            || !variant["properties"].is_object() )
        {
            continue;
        }

        const nlohmann::json& properties = variant["properties"];

        sawOriginSizeBox = sawOriginSizeBox
                           || ( properties.contains( "x" )
                                && properties.contains( "y" )
                                && properties.contains( "width" )
                                && properties.contains( "height" ) );

        sawMinMaxBox = sawMinMaxBox
                       || ( properties.contains( "min" )
                            && properties.contains( "max" )
                            && pointSchemaRequiresXY( properties["min"] )
                            && pointSchemaRequiresXY( properties["max"] ) );
    }

    return sawOriginSizeBox && sawMinMaxBox;
}


bool stringEnumContainsAll( const nlohmann::json& aSchema,
                            std::initializer_list<const char*> aValues )
{
    if( !aSchema.is_object() || aSchema.value( "type", std::string() ) != "string"
        || !aSchema.contains( "enum" ) || !aSchema["enum"].is_array() )
    {
        return false;
    }

    for( const char* value : aValues )
    {
        if( std::find( aSchema["enum"].begin(), aSchema["enum"].end(), value )
            == aSchema["enum"].end() )
        {
            return false;
        }
    }

    return true;
}


bool queryFilterSchemaSupportsShadowFilters( const nlohmann::json& aSchema )
{
    if( !aSchema.is_object() || aSchema.value( "type", std::string() ) != "object"
        || aSchema.value( "additionalProperties", true ) != false
        || !aSchema.contains( "properties" )
        || !aSchema["properties"].is_object() )
    {
        return false;
    }

    const nlohmann::json& properties = aSchema["properties"];

    return properties.contains( "type" )
           && properties["type"].value( "type", std::string() ) == "string"
           && properties.contains( "net" )
           && properties["net"].value( "type", std::string() ) == "string"
           && properties.contains( "layer" )
           && properties["layer"].value( "type", std::string() ) == "string"
           && properties.contains( "alias" )
           && properties["alias"].value( "type", std::string() ) == "string"
           && properties.contains( "selection" )
           && properties["selection"].value( "type", std::string() ) == "boolean"
           && properties.contains( "live_board" )
           && properties["live_board"].value( "type", std::string() ) == "boolean"
           && properties.contains( "bbox" )
           && boxSchemaSupportsCanonicalForms( properties["bbox"] )
           && properties.contains( "handle" )
           && properties["handle"].contains( "anyOf" );
}


bool queryHandleSchemaSupportsTypedReferences( const nlohmann::json& aSchema )
{
    if( !aSchema.is_object() || !aSchema.contains( "anyOf" )
        || !aSchema["anyOf"].is_array() )
    {
        return false;
    }

    bool sawAlias = false;
    bool sawHandleId = false;
    bool sawHandleObject = false;

    for( const nlohmann::json& variant : aSchema["anyOf"] )
    {
        if( !variant.is_object() )
            continue;

        const std::string type = variant.value( "type", std::string() );

        if( type == "string" )
            sawAlias = true;

        if( type == "integer" )
            sawHandleId = true;

        if( type == "object" && variant.value( "additionalProperties", true ) == false
            && variant.contains( "properties" )
            && variant["properties"].contains( "handle_id" )
            && variant["properties"].contains( "generation" )
            && variant["properties"].contains( "alias" )
            && variant.contains( "required" )
            && std::find( variant["required"].begin(), variant["required"].end(),
                          "handle_id" ) != variant["required"].end() )
        {
            sawHandleObject = true;
        }
    }

    return sawAlias && sawHandleId && sawHandleObject;
}


bool handleArraySchemaSupportsTypedReferences( const nlohmann::json& aSchema )
{
    return aSchema.is_object() && aSchema.value( "type", std::string() ) == "array"
           && aSchema.contains( "items" )
           && queryHandleSchemaSupportsTypedReferences( aSchema["items"] );
}


bool renderPreviewSchemaDeclaresTypedObservationArgs( const nlohmann::json& aSchema )
{
    if( !aSchema.is_object() || !aSchema.contains( "properties" )
        || !aSchema["properties"].is_object() )
    {
        return false;
    }

    const nlohmann::json& properties = aSchema["properties"];

    return properties.contains( "region" )
           && boxSchemaSupportsCanonicalForms( properties["region"] )
           && properties.contains( "layer_mask" )
           && properties["layer_mask"].value( "type", std::string() ) == "array"
           && properties["layer_mask"].contains( "items" )
           && properties["layer_mask"]["items"].value( "type", std::string() ) == "string"
           && properties.contains( "view_mode" )
           && properties["view_mode"].value( "type", std::string() ) == "string";
}


bool validationSchemaDeclaresTypedObservationArgs( const nlohmann::json& aSchema )
{
    if( !aSchema.is_object() || !aSchema.contains( "properties" )
        || !aSchema["properties"].is_object() )
    {
        return false;
    }

    const nlohmann::json& properties = aSchema["properties"];

    return properties.contains( "scope" )
           && stringEnumContainsAll( properties["scope"],
                                     { "affected_area", "selection", "region" } )
           && std::find( properties["scope"]["enum"].begin(),
                         properties["scope"]["enum"].end(), "session" )
                      == properties["scope"]["enum"].end()
           && properties.contains( "level" )
           && stringEnumContainsAll( properties["level"],
                                     { "geometry", "drc_lite", "full_drc" } )
           && properties.contains( "region" )
           && boxSchemaSupportsCanonicalForms( properties["region"] )
           && properties.contains( "handles" )
           && handleArraySchemaSupportsTypedReferences( properties["handles"] )
           && !properties.contains( "gate" );
}


size_t countSubstring( const std::string& aText, const std::string& aNeedle )
{
    if( aNeedle.empty() )
        return 0;

    size_t count = 0;
    size_t pos = 0;

    while( ( pos = aText.find( aNeedle, pos ) ) != std::string::npos )
    {
        ++count;
        pos += aNeedle.length();
    }

    return count;
}
} // namespace

BOOST_AUTO_TEST_SUITE( AiNativeProvider )


BOOST_AUTO_TEST_CASE( ContextDiscoveryIsSharedNonblockingAndBoundToItsProfile )
{
    ENV_GUARD guard( "KISURF_AI_PROVIDER" );
    wxUnsetEnv( "KISURF_AI_PROVIDER" );
    AI_MODEL_PROFILE profile;
    profile.m_BaseUrl = "http://localhost/v1";
    profile.m_ApiKey = "test-key";
    profile.m_Model = "route/model";
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::atomic_int calls = 0;
    AI_HTTP_HANDLER http = [&]( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& r, wxString& )
    {
        ++calls;
        gate.wait_for( std::chrono::seconds( 4 ) );
        r.m_StatusCode = 200;
        r.m_Body = R"({"data":[{"id":"route/model-large","context_length":999},{"id":"route/model","context_length":32000}]})";
        return true;
    };
    auto discovered = AI_MODEL_CONTEXT_WINDOW::ForProfile( profile, http );
    AI_AGENT_SESSION_RUNTIME first, second;
    first.SetModelContextWindow( discovered );
    second.SetModelContextWindow( discovered );
    BOOST_CHECK_EQUAL( first.ContextOutputTokenLimit(), 160000u );
    profile.m_ContextLengthTokens = 10000;
    first.SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW::ForProfile( profile, http ) );
    release.set_value();
    GetKiCadThreadPool().wait();
    BOOST_CHECK_EQUAL( first.ContextOutputTokenLimit(), 8000u );
    BOOST_CHECK_EQUAL( second.ContextOutputTokenLimit(), 25600u );
    BOOST_CHECK_EQUAL( calls.load(), 1 );
}


BOOST_AUTO_TEST_CASE( ContextDiscoveryIgnoresInvalidMetadataAndOutputLimits )
{
    ENV_GUARD guard( "KISURF_AI_PROVIDER" );
    wxUnsetEnv( "KISURF_AI_PROVIDER" );
    AI_MODEL_PROFILE profile;
    profile.m_BaseUrl = "http://localhost/v1";
    profile.m_Model = "x";
    profile.m_ApiKey = "test-key";
    auto check = [&]( int status, const char* body, size_t expected )
    {
        auto window = AI_MODEL_CONTEXT_WINDOW::ForProfile( profile,
                [=]( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& r, wxString& )
                {
                    r.m_StatusCode = status;
                    r.m_Body = body;
                    return true;
                } );
        GetKiCadThreadPool().wait();
        BOOST_CHECK_EQUAL( window.Tokens(), expected );
    };
    check( 502, R"({"data":[{"id":"x","context_length":7000}]})", 200000 );
    check( 200, "<html>", 200000 );
    check( 200, R"({"data":[{"id":"x","max_output_tokens":4000},{"id":"xy","context_length":32000}]})", 200000 );
    check( 200, R"({"data":[{"id":"x","context_length":-2,"max_model_len":"32000"}]})", 200000 );
    check( 200, R"({"data":[{"id":"x","context_length":0,"max_model_len":65536}]})", 65536 );
}


BOOST_AUTO_TEST_CASE( OpenAiAdapterMapsCanonicalContextAtWireBoundary )
{
    AI_PROVIDER_CONTEXT context;
    context.m_SystemPrompt = wxS( "Canonical system prompt." );
    context.m_HistorySummary = wxS( "Earlier placement constraints." );
    context.m_Messages.push_back( { wxS( "user" ), wxS( "Route the selected net." ) } );

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call-context-1" );
    call.m_ToolName = wxS( "kisurf_query_items" );
    call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"track\"}}" );

    AI_MODEL_MESSAGE assistant;
    assistant.m_Role = wxS( "assistant" );
    assistant.m_ToolCalls.push_back( call );
    context.m_Messages.push_back( assistant );

    call.m_ResultJson = wxS( "{\"total_count\":2}" );
    call.m_Allowed = true;
    call.m_Executed = true;
    AI_MODEL_MESSAGE toolResult;
    toolResult.m_Role = wxS( "tool" );
    toolResult.m_Text = AiBuildModelToolResultContent( call );
    toolResult.m_ToolResult = call;
    context.m_Messages.push_back( toolResult );

    AI_MODEL_MESSAGE image;
    image.m_Role = wxS( "user" );
    image.m_Text = wxS( "Current board view." );
    image.m_Visual.m_MimeType = wxS( "image/png" );
    image.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    context.m_Messages.push_back( image );

    context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxS( "[{\"type\":\"function\",\"function\":{"
                                                              "\"name\":\"kisurf_query_items\","
                                                              "\"description\":\"Query board items.\","
                                                              "\"parameters\":{\"type\":\"object\"}}}]" ) );
    context.m_ToolChoice = AI_MODEL_TOOL_CHOICE::Required;
    context.m_ResponseFormat.m_Kind = AI_MODEL_RESPONSE_FORMAT_KIND::JsonObject;

    const nlohmann::json body = nlohmann::json::parse(
            AI_OPENAI_COMPAT_CONTEXT_ADAPTER::BuildRequestBody( context, wxS( "test-model" ), false ).ToStdString() );

    BOOST_REQUIRE_EQUAL( body["messages"].size(), 6 );
    BOOST_CHECK_EQUAL( body["messages"].at( 0 )["role"].get<std::string>(), "system" );
    BOOST_CHECK( body["messages"].at( 1 )["content"].get<std::string>().find( "Earlier placement constraints" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( body["messages"].at( 3 )["tool_calls"].at( 0 )["id"].get<std::string>(), "call-context-1" );
    BOOST_CHECK_EQUAL( body["messages"].at( 4 )["tool_call_id"].get<std::string>(), "call-context-1" );
    BOOST_CHECK_EQUAL( body["messages"].at( 5 )["content"].at( 1 )["type"].get<std::string>(), "image_url" );
    BOOST_REQUIRE_EQUAL( body["tools"].size(), 1 );
    BOOST_CHECK_EQUAL( body["tools"].at( 0 )["function"]["name"].get<std::string>(), "kisurf_query_items" );
    BOOST_CHECK_EQUAL( body["tool_choice"].get<std::string>(), "required" );
    BOOST_CHECK( !body.at( "parallel_tool_calls" ).get<bool>() );
    BOOST_CHECK_EQUAL( body["response_format"]["type"].get<std::string>(), "json_object" );
    BOOST_CHECK_EQUAL( context.m_Messages.size(), 4 );
}


BOOST_AUTO_TEST_CASE( StubProviderReturnsDeterministicChatResponse )
{
    AI_STUB_PROVIDER provider;

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 42;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "route this trace" );

    AI_PROVIDER_RESPONSE first = provider.Generate( request );
    AI_PROVIDER_RESPONSE second = provider.Generate( request );

    BOOST_CHECK_EQUAL( first.m_RequestId, 42 );
    BOOST_CHECK( first.m_Kind == AI_SUGGESTION_KIND::Chat );
    BOOST_CHECK_EQUAL( first.m_Title, second.m_Title );
    BOOST_CHECK_EQUAL( first.m_Body, second.m_Body );
    BOOST_CHECK( first.m_Body.Contains( wxS( "route this trace" ) ) );
}


BOOST_AUTO_TEST_CASE( StubProviderDoesNotInlineEditorContextSnapshot )
{
    AI_STUB_PROVIDER provider;

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 43;
    request.m_EditorKind = AI_EDITOR_KIND::Schematic;
    request.m_UserText = wxS( "inspect selected symbol" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Schematic;
    request.m_ContextSnapshot.m_Summary = wxS( "INLINE_CONTEXT_NEEDLE" );
    request.m_ContextSnapshot.m_SelectedObjects.push_back(
            AI_OBJECT_REF( KIID(), SCH_SYMBOL_T, wxS( "U7" ) ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK( !response.m_Body.Contains( wxS( "INLINE_CONTEXT_NEEDLE" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "selected objects: 1" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "tool" ) ) );
}


BOOST_AUTO_TEST_CASE( DefaultProviderReportsMissingKeyWhenUnconfigured )
{
    ENV_GUARD providerGuard( wxS( "KISURF_AI_PROVIDER" ) );
    ENV_GUARD keyGuard( wxS( "OPENAI_API_KEY" ) );
    ENV_GUARD kisurfBaseGuard( wxS( "KISURF_AI_BASE_URL" ) );
    ENV_GUARD openaiBaseGuard( wxS( "OPENAI_BASE_URL" ) );
    ENV_GUARD lowerBaseGuard( wxS( "base_url" ) );
    ENV_GUARD modelConfigGuard( wxS( "KISURF_AI_MODEL_CONFIG_PATH" ) );

    wxUnsetEnv( wxS( "KISURF_AI_PROVIDER" ) );
    wxUnsetEnv( wxS( "OPENAI_API_KEY" ) );
    wxUnsetEnv( wxS( "KISURF_AI_BASE_URL" ) );
    wxUnsetEnv( wxS( "OPENAI_BASE_URL" ) );
    wxUnsetEnv( wxS( "base_url" ) );
    wxSetEnv( wxS( "KISURF_AI_MODEL_CONFIG_PATH" ), missingModelConfigPath() );

    std::unique_ptr<AI_PROVIDER> provider = MakeDefaultAiProvider();

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 44;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "connect to model" );

    AI_PROVIDER_RESPONSE response = provider->Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 44 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Model Settings" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "Stub response" ) ) );
}


BOOST_AUTO_TEST_CASE( DefaultProviderIgnoresOpenAiEnvironmentVariables )
{
    ENV_GUARD providerGuard( wxS( "KISURF_AI_PROVIDER" ) );
    ENV_GUARD keyGuard( wxS( "OPENAI_API_KEY" ) );
    ENV_GUARD kisurfBaseGuard( wxS( "KISURF_AI_BASE_URL" ) );
    ENV_GUARD openaiBaseGuard( wxS( "OPENAI_BASE_URL" ) );
    ENV_GUARD lowerBaseGuard( wxS( "base_url" ) );
    ENV_GUARD modelGuard( wxS( "OPENAI_MODEL" ) );
    ENV_GUARD kisurfModelGuard( wxS( "KISURF_AI_MODEL" ) );
    ENV_GUARD modelConfigGuard( wxS( "KISURF_AI_MODEL_CONFIG_PATH" ) );

    wxUnsetEnv( wxS( "KISURF_AI_PROVIDER" ) );
    wxSetEnv( wxS( "OPENAI_API_KEY" ), wxS( "unit-env-key" ) );
    wxSetEnv( wxS( "KISURF_AI_BASE_URL" ), wxS( "https://env.example.test/v1" ) );
    wxSetEnv( wxS( "OPENAI_BASE_URL" ), wxS( "https://openai-env.example.test/v1" ) );
    wxSetEnv( wxS( "base_url" ), wxS( "https://lower-env.example.test/v1" ) );
    wxSetEnv( wxS( "OPENAI_MODEL" ), wxS( "env-model" ) );
    wxSetEnv( wxS( "KISURF_AI_MODEL" ), wxS( "kisurf-env-model" ) );
    wxSetEnv( wxS( "KISURF_AI_MODEL_CONFIG_PATH" ), missingModelConfigPath() );

    std::unique_ptr<AI_PROVIDER> provider = MakeDefaultAiProvider();

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 46;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "connect using configured model" );

    AI_PROVIDER_RESPONSE response = provider->Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 46 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Model Settings" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "OPENAI_API_KEY" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "Stub response" ) ) );
}


BOOST_AUTO_TEST_CASE( DefaultProviderCanBeForcedToStub )
{
    ENV_GUARD providerGuard( wxS( "KISURF_AI_PROVIDER" ) );
    ENV_GUARD keyGuard( wxS( "OPENAI_API_KEY" ) );

    wxSetEnv( wxS( "KISURF_AI_PROVIDER" ), wxS( "stub" ) );
    wxUnsetEnv( wxS( "OPENAI_API_KEY" ) );

    std::unique_ptr<AI_PROVIDER> provider = MakeDefaultAiProvider();

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 45;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "offline check" );

    AI_PROVIDER_RESPONSE response = provider->Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 45 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Stub response" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderBuildsChatCompletionRequest )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    bool handlerCalled = false;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                handlerCalled = true;

                BOOST_CHECK_EQUAL( aRequest.m_Method, wxString( wxS( "POST" ) ) );
                BOOST_CHECK_EQUAL( aRequest.m_Url,
                                   wxString( wxS( "https://sub2api.wenming-dev.org/v1/chat/completions" ) ) );
                BOOST_CHECK_EQUAL( aRequest.HeaderValue( wxS( "Authorization" ) ),
                                   wxString( wxS( "Bearer unit-test-key" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "\"model\":\"unit-model\"" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "route selected trace" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "Editor context is not injected into this prompt" ) ) );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                const std::string toolCatalogText =
                        body.contains( "tools" ) ? body["tools"].dump() : std::string();
                BOOST_CHECK_EQUAL( toolCatalogText.find( "retry_hint" ),
                                   std::string::npos );
                BOOST_CHECK_EQUAL( toolCatalogText.find( "retryable" ),
                                   std::string::npos );
                BOOST_CHECK_EQUAL( toolCatalogText.find( "try again" ),
                                   std::string::npos );
                BOOST_CHECK_EQUAL( toolCatalogText.find( "retry" ),
                                   std::string::npos );
                const std::string systemContent =
                        body["messages"].at( 0 )["content"].get<std::string>();
                BOOST_CHECK( systemContent.find( "manual KiCad UI instructions" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find(
                                     "do not present manual KiCad UI steps as a substitute completion" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "kisurf_run_script remains" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "expected_arguments" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "valid_operations" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "retry_hint" )
                             == std::string::npos );
                BOOST_CHECK( systemContent.find( "do not reuse created_handles" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "use aliases or re-query" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "session.delete_items call with filter" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "{\"type\":\"routing\"}" )
                             != std::string::npos );
                BOOST_CHECK_EQUAL( systemContent.find( "{\"type\":\"tracks\"}" ),
                                   std::string::npos );
                BOOST_CHECK( systemContent.find( "returns zero items" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "kisurf_query_board_summary" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "{\"filter\":{\"type\":\"track_segment\"}}" )
                             != std::string::npos );
                BOOST_CHECK_EQUAL(
                        systemContent.find( "{\"filter\":{\"type\":\"route\"}}" ),
                        std::string::npos );
                BOOST_CHECK_EQUAL( systemContent.find(
                                           "kisurf_query_items({\"type\"" ),
                                   std::string::npos );
                BOOST_CHECK( systemContent.find( "batch footprint placement or sorting" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "geometry.area" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "session.move_items" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "kisurf_run_script queries[]" )
                             != std::string::npos );
                BOOST_CHECK( systemContent.find( "runtime prefetches those facts" )
                             != std::string::npos );
                BOOST_CHECK_EQUAL( systemContent.find( "`prefetched_facts`" ),
                                   std::string::npos );
                BOOST_CHECK_EQUAL( systemContent.find( "copy the relevant observation" ),
                                   std::string::npos );
                BOOST_CHECK( systemContent.find( "inside the script" )
                             != std::string::npos );
                BOOST_CHECK_EQUAL( systemContent.find( "inside the cell" ),
                                   std::string::npos );
                BOOST_CHECK_EQUAL(
                        systemContent.find( "script can read raw board objects" ),
                        std::string::npos );
                BOOST_CHECK( systemContent.find( "capability facade" )
                             != std::string::npos );
                const std::string content =
                        body["messages"].at( 1 )["content"].get<std::string>();
                BOOST_CHECK( content.find( "Structured KiSurf context JSON:" )
                             == std::string::npos );
                BOOST_CHECK( content.find( "\"kisurf_context\"" ) == std::string::npos );
                BOOST_CHECK( content.find( "\"selected_objects\"" ) == std::string::npos );
                BOOST_CHECK( content.find( "kisurf_get_board_view" ) != std::string::npos );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"preview ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 12;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "route selected trace" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_SelectedObjects.push_back(
            AI_OBJECT_REF( KIID(), PCB_PAD_T, wxS( "U1.1" ) ) );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_get_board_view\","
                                     "\"description\":\"Read workspace view.\","
                                     "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                                     "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK( handlerCalled );
    BOOST_CHECK_EQUAL( response.m_RequestId, 12 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "preview ready" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderSystemPromptRequiresValidationIssueAccuracy )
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

                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "issue_count" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "warning" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "use the supplied tools" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "For every Chat Agent edit request, call "
                             "kisurf_run_script" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "Do not use preview, accept, reject, checkpoint, "
                             "or rollback workflows" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "When describing Chat Agent capabilities" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "describe direct current-board edits and normal "
                             "KiCad undo" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "do not mention internal staging surfaces, "
                             "preview approval, or Accept buttons" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "Use kisurf_query_board_summary for board counts" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "Do not estimate board item counts" ) ) );
                BOOST_CHECK( aRequest.m_Body.Contains(
                        wxS( "kisurf_run_script remains available" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains(
                        wxS( "session, script, or atomic operation tool path" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "session_only" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "session handles" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "shadow-board" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "preview gate" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "preview-first" ) ) );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"ok\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 16;
    request.m_UserText = wxS( "check drc" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 16 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ok" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderHonorsRequiredToolCallRequest )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    bool handlerCalled = false;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&handlerCalled]( const AI_HTTP_REQUEST& aRequest,
                              AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                handlerCalled = true;

                nlohmann::json body = nlohmann::json::parse(
                        aRequest.m_Body.ToStdString() );

                BOOST_REQUIRE( body.contains( "tools" ) );
                BOOST_REQUIRE( body["tools"].is_array() );
                BOOST_REQUIRE( !body["tools"].empty() );
                BOOST_REQUIRE( body.contains( "tool_choice" ) );
                BOOST_CHECK_EQUAL( body["tool_choice"].get<std::string>(),
                                   "required" );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"ok\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 17;
    request.m_UserText = wxS( "删除所有布线" );
    request.m_Context.m_ToolChoice = AI_MODEL_TOOL_CHOICE::Required;
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_query_items\","
                 "\"description\":\"Query current-board items.\","
                 "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK( handlerCalled );
    BOOST_CHECK_EQUAL( response.m_RequestId, 17 );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotCallNetworkWithoutKey )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE&, wxString& )
            {
                BOOST_FAIL( "network should not be called without an API key" );
                return false;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 13;
    request.m_UserText = wxS( "hello" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 13 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Model Settings" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotStartCancelledRequest )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE&, wxString& )
            {
                BOOST_FAIL( "cancelled provider request must not reach HTTP" );
                return false;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 131;
    request.m_UserText = wxS( "cancel me" );
    request.m_CancelCheck = []() { return true; };

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 131 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "cancelled" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiDefaultHttpHandlerUsesTotalTimeout )
{
    const std::string source = readAiProviderSource();
    const std::string httpBody = sourceFunctionBody(
            source,
            "bool defaultHttpHandler( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,",
            "AI_PROVIDER_RESPONSE providerError(" );

    const size_t connectTimeout = httpBody.find( "curl.SetConnectTimeout(" );
    const size_t totalTimeout = httpBody.find( "curl.SetTimeout(" );
    const size_t perform = httpBody.find( "curl.Perform()" );

    BOOST_REQUIRE( connectTimeout != std::string::npos );
    BOOST_REQUIRE( totalTimeout != std::string::npos );
    BOOST_REQUIRE( perform != std::string::npos );
    BOOST_CHECK_LT( connectTimeout, totalTimeout );
    BOOST_CHECK_LT( totalTimeout, perform );
    BOOST_CHECK( httpBody.find( "CURLOPT_XFERINFOFUNCTION" )
                 != std::string::npos );
    BOOST_CHECK( httpBody.find( "CURLE_ABORTED_BY_CALLBACK" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderIncludesHttpErrorBodyExcerpt )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                aResponse.m_StatusCode = 502;
                aResponse.m_Body =
                        wxS( "{\"error\":{\"message\":\"upstream model overloaded\"}}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 14;
    request.m_UserText = wxS( "hello" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 14 );
    BOOST_CHECK( response.m_Outcome == AI_PROVIDER_OUTCOME::Failed );
    BOOST_CHECK( response.m_Body.Contains( wxS( "HTTP 502" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "upstream model overloaded" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotExposeHtmlGatewayErrorPage )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                aResponse.m_StatusCode = 502;
                aResponse.m_Body =
                        wxS( "<!DOCTYPE html><html><head><title>Bad gateway</title>"
                             "</head><body><p>cloud proxy diagnostic page</p></body></html>" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 15;
    request.m_UserText = wxS( "hello" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 15 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "HTTP 502" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "upstream gateway" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "<html" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "<!doctype" ) ) );
    BOOST_CHECK_LT( response.m_Body.length(), 240 );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderStreamsChatCompletionTextDeltas )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    bool streamHandlerInstalled = false;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                 wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                BOOST_REQUIRE( body.contains( "stream" ) );
                BOOST_CHECK( body["stream"].get<bool>() );
                BOOST_REQUIRE( static_cast<bool>( aRequest.m_StreamHandler ) );
                streamHandlerInstalled = true;

                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}\n\n" );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n" );
                aRequest.m_StreamHandler( "data: [DONE]\n\n" );

                aResponse.m_StatusCode = 200;
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 81;
    request.m_UserText = wxS( "say hello" );

    std::vector<wxString> deltas;
    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            [&]( const AI_PROVIDER_STREAM_EVENT& aEvent )
            {
                if( !aEvent.m_TextDelta.IsEmpty() )
                    deltas.push_back( aEvent.m_TextDelta );
            } );

    BOOST_CHECK( streamHandlerInstalled );
    BOOST_REQUIRE_EQUAL( deltas.size(), 2 );
    BOOST_CHECK_EQUAL( deltas.at( 0 ), wxString( wxS( "Hel" ) ) );
    BOOST_CHECK_EQUAL( deltas.at( 1 ), wxString( wxS( "lo" ) ) );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Hello" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderSeparatesReasoningFromAnswerDeltas )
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
                BOOST_REQUIRE( static_cast<bool>( aRequest.m_StreamHandler ) );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Check \"}}]}\n\n" );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"clearance.\"}}]}\n\n" );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"content\":\"Placement is valid.\"}}]}\n\n" );
                aRequest.m_StreamHandler( "data: [DONE]\n\n" );
                aResponse.m_StatusCode = 200;
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 84;
    request.m_UserText = wxS( "review placement" );

    std::vector<AI_PROVIDER_STREAM_EVENT> events;
    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            [&]( const AI_PROVIDER_STREAM_EVENT& aEvent )
            {
                events.push_back( aEvent );
            } );

    BOOST_REQUIRE_EQUAL( events.size(), 3 );
    BOOST_CHECK( events[0].m_Kind
                 == AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta );
    BOOST_CHECK( events[1].m_Kind
                 == AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta );
    BOOST_CHECK( events[2].m_Kind
                 == AI_PROVIDER_STREAM_EVENT_KIND::TextDelta );
    BOOST_CHECK_EQUAL( response.m_Reasoning,
                       wxString( wxS( "Check clearance." ) ) );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Placement is valid." ) ) );
}


#ifdef _WIN32
BOOST_AUTO_TEST_CASE( ProfileContextDiscoveryReadsCatalogOverRealHttp )
{
    ENV_GUARD guard( "KISURF_AI_PROVIDER" );
    wxUnsetEnv( "KISURF_AI_PROVIDER" );
    LOOPBACK_SSE_SERVER server;
    BOOST_REQUIRE( server.Start( R"({"data":[{"id":"a/b","context_length":96000}]})", "application/json" ) );
    AI_MODEL_PROFILE profile;
    profile.m_BaseUrl = wxString::Format( "http://127.0.0.1:%u/v1/", server.Port() );
    profile.m_Model = "a/b";
    profile.m_ApiKey = "local-test";
    auto window = AI_MODEL_CONTEXT_WINDOW::ForProfile( profile );
    GetKiCadThreadPool().wait();
    server.Join();
    BOOST_CHECK_EQUAL( window.Tokens(), 96000u );
    BOOST_CHECK( server.RequestText().starts_with( "GET /v1/models HTTP/" ) );
    const std::string& wire = server.RequestText();
    const std::string header = "\r\nAuthorization:";
    auto pos = wire.find( header );
    BOOST_REQUIRE_NE( pos, std::string::npos );
    auto value = wire.find_first_not_of( " \t", pos + header.size() );
    BOOST_REQUIRE_NE( value, std::string::npos );
    BOOST_CHECK_EQUAL( wire.substr( value, wire.find( "\r\n", value ) - value ), "Bearer local-test" );
    BOOST_CHECK( server.RequestText().ends_with( "\r\n\r\n" ) );
}

BOOST_AUTO_TEST_CASE( OpenAiProviderDefaultHttpHandlerStreamsFromLoopbackSse )
{
    LOOPBACK_SSE_SERVER server;
    BOOST_REQUIRE( server.Start(
            "data: {\"choices\":[{\"delta\":{\"content\":\"Lo\"}}]}\n\n"
            "data: {\"choices\":[{\"delta\":{\"content\":\"op\"}}]}\n\n"
            "data: [DONE]\n\n" ) );

    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxString::Format( wxS( "http://127.0.0.1:%u/v1" ),
                                           server.Port() );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider( settings );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 83;
    request.m_UserText = wxS( "stream from the real default HTTP handler" );

    std::vector<wxString> deltas;
    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            [&]( const AI_PROVIDER_STREAM_EVENT& aEvent )
            {
                if( !aEvent.m_TextDelta.IsEmpty() )
                    deltas.push_back( aEvent.m_TextDelta );
            } );

    server.Join();

    BOOST_REQUIRE_EQUAL( deltas.size(), 2 );
    BOOST_CHECK_EQUAL( deltas.at( 0 ), wxString( wxS( "Lo" ) ) );
    BOOST_CHECK_EQUAL( deltas.at( 1 ), wxString( wxS( "op" ) ) );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Loop" ) ) );

    const std::string& rawRequest = server.RequestText();
    BOOST_CHECK( rawRequest.find( "POST /v1/chat/completions" )
                 != std::string::npos );
    BOOST_CHECK( rawRequest.find( "\"stream\":true" ) != std::string::npos );
}
#endif


BOOST_AUTO_TEST_CASE( OpenAiProviderStreamsToolCallDeltas )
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
                BOOST_REQUIRE( static_cast<bool>( aRequest.m_StreamHandler ) );

                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{"
                        "\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
                        "\"function\":{\"name\":\"test.provider_tool\","
                        "\"arguments\":\"{\\\"action\\\":\\\"\"}}]}}]}\n\n" );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{"
                        "\"index\":0,\"function\":{\"arguments\":"
                        "\"pcbnew.InteractiveSelectionTool.selectionClear\\\"}\"}}]}}]}\n\n" );
                aRequest.m_StreamHandler( "data: [DONE]\n\n" );

                aResponse.m_StatusCode = 200;
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 82;
    request.m_UserText = wxS( "clear selection" );

    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            []( const AI_PROVIDER_STREAM_EVENT& )
            {
            } );

    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Tool call requested." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolCallId,
                       wxString( wxS( "call_1" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "test.provider_tool" ) ) );
    BOOST_CHECK_EQUAL(
            response.m_ToolCalls.front().m_ArgumentsJson,
            wxString( wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderReportsContextLimitWithoutDroppingToolOrImageResults )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    std::vector<size_t> requestSizes;
    std::vector<bool>   requestHasImage;
    std::vector<std::string> requestBodies;
    int                 callCount = 0;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                ++callCount;

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                requestSizes.push_back( aRequest.m_Body.length() );
                requestBodies.push_back( aRequest.m_Body.ToStdString() );
                requestHasImage.push_back(
                        body["messages"].at( 1 )["content"].is_array() );

                if( callCount == 1 )
                {
                    BOOST_CHECK( aRequest.m_Body.Contains( wxS( "RAW_PAYLOAD_NEEDLE" ) ) );
                    aResponse.m_StatusCode = 400;
                    aResponse.m_Body =
                            wxS( "{\"error\":{\"code\":\"context_length_exceeded\","
                                 "\"message\":\"maximum context length exceeded\"}}" );
                    return true;
                }

                BOOST_FAIL( "context-limit responses must not trigger a payload-shrinking retry" );
                return false;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 71;
    request.m_UserText = wxS( "summarize after long tool result" );
    request.m_IncludeContextSnapshotInPrompt = true;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "canvas" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 8;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 8;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 32;

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 71;
    result.m_ToolCallId = wxS( "call_large" );
    result.m_ToolName = wxS( "kisurf_run_script" );

    wxString rawPayload;
    for( int i = 0; i < 3000; ++i )
        rawPayload << wxS( "x" );

    result.m_ResultJson = wxS( "{\"stdout\":\"" ) + rawPayload
                          + wxS( "RAW_PAYLOAD_NEEDLE\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 71 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "HTTP 400" ) ) );
    BOOST_REQUIRE_EQUAL( callCount, 1 );
    BOOST_REQUIRE_EQUAL( requestSizes.size(), 1 );
    BOOST_REQUIRE_EQUAL( requestBodies.size(), 1 );
    BOOST_CHECK_EQUAL( countSubstring( requestBodies.at( 0 ), "User request:" ), 1 );
    BOOST_CHECK_EQUAL( countSubstring( requestBodies.at( 0 ),
                                       "summarize after long tool result" ),
                       1 );
    BOOST_REQUIRE_EQUAL( requestHasImage.size(), 1 );
    BOOST_CHECK( requestHasImage.at( 0 ) );
    BOOST_CHECK( response.m_ProviderTraceJson.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderRetriesTransient502WithoutChangingContext )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int                   callCount = 0;
    std::vector<wxString> requestBodies;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                ++callCount;
                requestBodies.push_back( aRequest.m_Body );

                if( callCount == 1 )
                {
                    aResponse.m_StatusCode = 502;
                    aResponse.m_Body = wxS( "{\"error\":{\"message\":\"bad gateway\"}}" );
                    return true;
                }

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"retried small\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 72;
    request.m_UserText = wxS( "large request that may overflow upstream proxy" );
    AI_TOOL_CALL_RECORD view;
    view.m_ToolCallId = wxS( "call-image-on-retry" );
    view.m_ToolName = wxS( "kisurf_get_board_view" );
    view.m_Allowed = view.m_Executed = true;
    view.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ToolResults.push_back( view );

    AI_PROVIDER_INPUT_BLOCK largeBlock;
    largeBlock.m_Id = wxS( "test.large_input" );
    largeBlock.m_Kind = wxS( "chat_history" );
    largeBlock.m_Source = wxS( "unit_test" );
    largeBlock.m_Included = true;
    largeBlock.m_Text.Append( wxS( 'z' ), 12000 );
    request.m_ProviderInputBlocks.push_back( largeBlock );

    for( int i = 0; i < 80; ++i )
    {
        AI_ACTIVITY_RECORD activity;
        activity.m_Sequence = static_cast<uint64_t>( i + 1 );
        activity.m_ActionName = wxString::Format( wxS( "activity-%02d" ), i );
        wxString payload = wxS( "long activity payload " );

        for( int j = 0; j < 200; ++j )
            payload << wxS( "z" );

        activity.m_Message = payload;
        request.m_ContextSnapshot.m_RecentActivity.push_back( activity );
    }

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 72 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "retried small" ) ) );
    BOOST_REQUIRE_EQUAL( callCount, 2 );
    BOOST_REQUIRE_EQUAL( requestBodies.size(), 2 );
    BOOST_CHECK( requestBodies[0] == requestBodies[1] );
    BOOST_CHECK( requestBodies[0].Contains( view.m_ToolCallId ) );
    BOOST_CHECK( requestBodies[0].Contains( view.m_Visual.m_DataUri ) );
    BOOST_CHECK( requestBodies[0].Contains( largeBlock.m_Text ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains( wxS( "retry_history" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains( wxS( "transient_gateway" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "same_request_transient_retry" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderRetriesTransientTransportTimeoutBeforeAnyStreamOutput )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int                   callCount = 0;
    std::vector<wxString> requestBodies;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                 wxString& aError )
            {
                ++callCount;
                requestBodies.push_back( aRequest.m_Body );

                if( callCount == 1 )
                {
                    aResponse.m_TransportError = AI_HTTP_TRANSPORT_ERROR::Timeout;
                    aError = wxS( "Timeout was reached" );
                    return false;
                }

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"transport retry ok\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 721;
    request.m_UserText = wxS( "finish after a transient transport timeout" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "transport retry ok" ) ) );
    BOOST_REQUIRE_EQUAL( callCount, 2 );
    BOOST_REQUIRE_EQUAL( requestBodies.size(), 2 );
    BOOST_CHECK_EQUAL( requestBodies.at( 1 ), requestBodies.at( 0 ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "transient_transport_timeout" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "same_request_transient_retry" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotRetryTransportFailureAfterStreamOutput )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int      callCount = 0;
    wxString streamedText;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                 wxString& aError )
            {
                ++callCount;
                BOOST_REQUIRE( static_cast<bool>( aRequest.m_StreamHandler ) );
                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n" );
                aResponse.m_TransportError = AI_HTTP_TRANSPORT_ERROR::Timeout;
                aError = wxS( "Timeout was reached" );
                return false;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 722;
    request.m_UserText = wxS( "do not duplicate partial stream output" );

    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            [&]( const AI_PROVIDER_STREAM_EVENT& aEvent )
            {
                if( aEvent.m_Kind == AI_PROVIDER_STREAM_EVENT_KIND::TextDelta )
                    streamedText += aEvent.m_TextDelta;
            } );

    BOOST_CHECK_EQUAL( callCount, 1 );
    BOOST_CHECK_EQUAL( streamedText, wxString( wxS( "partial" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Timeout was reached" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "transient_transport_timeout" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "return_transport_error" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "\"model_output_started\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderRetriesAfterMetadataOnlyStreamEvent )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int      callCount = 0;
    wxString streamedText;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                 wxString& aError )
            {
                ++callCount;
                BOOST_REQUIRE( static_cast<bool>( aRequest.m_StreamHandler ) );

                if( callCount == 1 )
                {
                    aRequest.m_StreamHandler(
                            "data: {\"choices\":[],\"usage\":{\"completion_tokens\":0}}\n\n" );
                    aResponse.m_TransportError = AI_HTTP_TRANSPORT_ERROR::Timeout;
                    aError = wxS( "Timeout was reached" );
                    return false;
                }

                aRequest.m_StreamHandler(
                        "data: {\"choices\":[{\"delta\":{\"content\":\"after retry\"}}]}\n\n" );
                aRequest.m_StreamHandler( "data: [DONE]\n\n" );
                aResponse.m_StatusCode = 200;
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 723;
    request.m_UserText = wxS( "retry after metadata-only stream event" );

    AI_PROVIDER_RESPONSE response = provider.Generate(
            request,
            [&]( const AI_PROVIDER_STREAM_EVENT& aEvent )
            {
                if( aEvent.m_Kind == AI_PROVIDER_STREAM_EVENT_KIND::TextDelta )
                    streamedText += aEvent.m_TextDelta;
            } );

    BOOST_CHECK_EQUAL( callCount, 2 );
    BOOST_CHECK_EQUAL( streamedText, wxString( wxS( "after retry" ) ) );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "after retry" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "transient_transport_timeout" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "same_request_transient_retry" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderSendsLargeToolResultWithoutSeparatePreflightBudget )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int callCount = 0;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                ++callCount;

                BOOST_CHECK( aRequest.m_Body.Contains( wxS( "RAW_PREFLIGHT_NEEDLE" ) ) );
                BOOST_CHECK( !aRequest.m_Body.Contains( wxS( "compressed_tool_result" ) ) );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"preflight ok\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 73;
    request.m_UserText = wxS( "summarize very large tool output" );

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 73;
    result.m_ToolCallId = wxS( "call_preflight_large" );
    result.m_ToolName = wxS( "kisurf_run_script" );

    wxString rawPayload;
    for( int i = 0; i < 10000; ++i )
        rawPayload << wxS( "p" );

    result.m_ResultJson = wxS( "{\"stdout\":\"" ) + rawPayload
                          + wxS( "RAW_PREFLIGHT_NEEDLE\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 73 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "preflight ok" ) ) );
    BOOST_CHECK_EQUAL( callCount, 1 );
    BOOST_CHECK( response.m_ProviderTraceJson.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderUsesSameContextRuleForNextAction )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int callCount = 0;

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                ++callCount;

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                const std::string content =
                        body["messages"].at( 1 )["content"].get<std::string>();
                const std::string bodyText = aRequest.m_Body.ToStdString();

                BOOST_CHECK( content.find( "Editor context is not injected into this prompt" )
                             == std::string::npos );
                BOOST_CHECK( content.find( "observation_read" ) == std::string::npos );
                BOOST_CHECK_EQUAL( body.at( "tools" ).at( 0 ).at( "function" ).at( "name" ),
                                   "observation_read" );
                BOOST_CHECK( content.find( "kisurf_get_board_view" ) == std::string::npos );
                BOOST_CHECK( content.find( "activity-39" ) == std::string::npos );
                BOOST_CHECK( content.find( "activity-00" ) == std::string::npos );
                BOOST_CHECK( bodyText.find( "NEXT_ACTION_RAW_TOOL_RESULT_NEEDLE" )
                             != std::string::npos );
                BOOST_CHECK( bodyText.find( "compressed_tool_result" )
                             == std::string::npos );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"next action ok\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 74;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::NextActionDecision;
    request.m_UserText = wxS( "next action decision with bounded episode input" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"observation_read\","
                 "\"description\":\"Read observation facts.\","
                 "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"additionalProperties\":false}}}]" ) );

    for( int i = 0; i < 40; ++i )
    {
        AI_ACTIVITY_RECORD activity;
        activity.m_Sequence = static_cast<uint64_t>( i + 1 );
        activity.m_ActionName = wxString::Format( wxS( "activity-%02d" ), i );
        activity.m_Message = wxS( "bounded next action episode activity" );
        request.m_ContextSnapshot.m_RecentActivity.push_back( activity );
    }

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 74;
    result.m_ToolCallId = wxS( "call_next_action_large" );
    result.m_ToolName = wxS( "observation.read" );

    wxString rawPayload;
    for( int i = 0; i < 25000; ++i )
        rawPayload << wxS( "n" );

    result.m_ResultJson = wxS( "{\"observation\":\"" ) + rawPayload
                          + wxS( "NEXT_ACTION_RAW_TOOL_RESULT_NEEDLE\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 74 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "next action ok" ) ) );
    BOOST_CHECK_EQUAL( callCount, 1 );
    BOOST_CHECK( response.m_ProviderTraceJson.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotSendDefaultVisualSnapshotAsImageUrlContent )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    const wxString dataUri = wxS( "data:image/png;base64,dW5pdA==" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                const nlohmann::json& content = body["messages"].at( 1 )["content"];

                BOOST_REQUIRE( content.is_string() );
                BOOST_CHECK( content.get<std::string>().find(
                                     "Editor context is not injected into this prompt" )
                              != std::string::npos );
                BOOST_CHECK( content.get<std::string>().find( dataUri.ToStdString() )
                             == std::string::npos );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"text only\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 31;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "inspect visible routing" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "test.image" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = dataUri;
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 4;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 2;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 8;
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_get_board_view\","
                                     "\"description\":\"Read workspace view.\","
                                     "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                                     "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 31 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "text only" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderSendsVisualSnapshotWhenContextInlineIsExplicit )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    const wxString dataUri = wxS( "data:image/png;base64,dW5pdA==" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                const nlohmann::json& content = body["messages"].at( 1 )["content"];

                BOOST_REQUIRE( content.is_array() );
                BOOST_REQUIRE_EQUAL( content.size(), 2 );
                BOOST_CHECK_EQUAL( content.at( 0 )["type"].get<std::string>(), "text" );
                BOOST_CHECK_EQUAL( content.at( 1 )["type"].get<std::string>(), "image_url" );
                BOOST_CHECK_EQUAL( content.at( 1 )["image_url"]["url"].get<std::string>(),
                                   dataUri.ToStdString() );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"saw image\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 33;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "inspect visible routing" );
    request.m_IncludeContextSnapshotInPrompt = true;
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "test.image" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = dataUri;
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 4;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 2;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 8;
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_get_board_view\","
                                     "\"description\":\"Read workspace view.\","
                                     "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                                     "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 33 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "saw image" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderKeepsStringContentWithoutVisualPixels )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                BOOST_REQUIRE( body["messages"].at( 1 )["content"].is_string() );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"text only\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 32;
    request.m_UserText = wxS( "inspect text context" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 32 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "text only" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotInjectOrBudgetRecentActivity )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 81;
    request.m_UserText = wxS( "inspect latest state" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Version.m_DocumentRevision = 33;

    for( int i = 0; i < 40; ++i )
    {
        AI_ACTIVITY_RECORD activity;
        activity.m_Sequence = static_cast<uint64_t>( i + 1 );
        activity.m_ActionName = wxString::Format( wxS( "activity-%02d" ), i );
        activity.m_Message = wxString::Format( wxS( "activity-message-%02d" ), i );
        activity.m_Executed = true;
        request.m_ContextSnapshot.m_RecentActivity.push_back( activity );
    }

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( compiled.m_ContextCompiled );
    BOOST_CHECK( !compiled.m_Context.m_SystemPrompt.Contains( wxS( "KiSurf tool results:" ) ) );
    BOOST_CHECK( !compiled.m_ProviderInputHasOmissions );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "Editor context is not injected into this prompt" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "activity-39" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "activity-00" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains( wxS( "recent_activity" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerCountsCompleteModelInput )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 810;
    request.m_Context.m_SystemPrompt = wxS( "System policy." );
    request.m_UserText = wxS( "continue routing" );
    request.m_Context.m_Messages.push_back(
            { wxS( "user" ), wxS( "prior constraint" ) } );
    request.m_Context.m_Messages.push_back(
            { wxS( "assistant" ), wxS( "constraint acknowledged" ) } );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"route_check\","
                 "\"description\":\"Check routing.\",\"parameters\":{\"type\":\"object\"}}}]" ) );

    AI_TOOL_CALL_RECORD toolResult;
    toolResult.m_ToolCallId = wxS( "call-complete-input" );
    toolResult.m_ToolName = wxS( "route_check" );
    toolResult.m_ArgumentsJson = wxS( "{\"scope\":\"board\"}" );
    toolResult.m_ResultJson = wxS( "{\"status\":\"checked\"}" );
    toolResult.m_Allowed = true;
    toolResult.m_Executed = true;
    request.m_ToolResults.push_back( toolResult );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );
    nlohmann::json trace = nlohmann::json::parse(
            compiled.m_PromptTraceJson.ToStdString() );

    BOOST_REQUIRE( trace.contains( "input_breakdown" ) );
    const nlohmann::json& breakdown = trace["input_breakdown"];
    BOOST_CHECK( compiled.m_Context.m_SystemPrompt.StartsWith( request.m_Context.m_SystemPrompt ) );
    BOOST_CHECK( compiled.m_Context.m_SystemPrompt.Contains( wxS( "KiSurf tool results:" ) ) );
    BOOST_CHECK_EQUAL( AiCompileProviderInput( compiled ).m_Context.m_SystemPrompt,
                       compiled.m_Context.m_SystemPrompt );
    BOOST_CHECK_EQUAL( breakdown["system_prompt_chars"].get<size_t>(),
                       compiled.m_Context.m_SystemPrompt.length() );
    BOOST_CHECK_EQUAL( breakdown["tool_definition_chars"].get<size_t>(),
                       AiTestModelToolsChars( request.m_Context.m_Tools ) );
    BOOST_CHECK_GT( breakdown["message_chars"].get<size_t>(), AiTestCompiledCurrentUserText( compiled ).length() );
    BOOST_REQUIRE( breakdown["tool_results"].is_object() );
    BOOST_CHECK_GT( breakdown["tool_results"]["chars"].get<size_t>(),
                       compiled.m_ToolResults.front().m_ResultJson.length() );
    BOOST_CHECK( ! breakdown["tool_results"]["counted_toward_context_limit"].get<bool>() );
    BOOST_CHECK_EQUAL( breakdown["total_input_chars"].get<size_t>(),
                    compiled.m_ContextEstimatedChars );
    BOOST_CHECK_EQUAL(breakdown["immutable_input_chars"].get<size_t>(),
            breakdown["system_prompt_chars"].get<size_t>()
                               +
            breakdown["tool_definition_chars"].get<size_t>() );
    BOOST_CHECK_EQUAL( breakdown["dynamic_input_chars"].get<size_t>(),
            breakdown["history_summary_chars"].get<size_t>() +
            breakdown["message_chars"].get<size_t>() );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotShrinkTextUsingToolOrVisualBudgets )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 811;
    request.m_Context.m_SystemPrompt.Append( wxS( 's' ), 240 );
    request.m_UserText = wxS( "keep the current request" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"bounded_tool\","
                 "\"description\":\"" )
            + wxString( 260, wxS( 'd' ) )
            + wxS( "\",\"parameters\":{\"type\":\"object\",\"properties\":{}}}}]" ) );
    request.m_Context.m_Messages.push_back(
            { wxS( "assistant" ), wxString( 700, wxS( 'c' ) ) } );

    AI_PROVIDER_INPUT_BLOCK largeBlock;
    largeBlock.m_Id = wxS( "chat.large_dynamic_block" );
    largeBlock.m_Kind = wxS( "chat_history" );
    largeBlock.m_Source = wxS( "unit_test" );
    largeBlock.m_Text = wxString( 900, wxS( 'b' ) )
                        + wxS( "DYNAMIC_TAIL_MUST_BE_REMOVED" );
    request.m_ProviderInputBlocks.push_back( largeBlock );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( !compiled.m_ProviderInputHasOmissions );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Tools.size(), request.m_Context.m_Tools.size() );
    BOOST_CHECK( AiTestCompiledCurrentUserText( compiled ).Contains(
            wxS( "DYNAMIC_TAIL_MUST_BE_REMOVED" ) ) );
    BOOST_REQUIRE_EQUAL( compiled.m_Context.m_Messages.size(), 2 );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Messages.front().m_Role,
                       request.m_Context.m_Messages.front().m_Role );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Messages.front().m_Text, request.m_Context.m_Messages.front().m_Text );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Messages.back().m_Role, wxString( wxS( "user" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerLeavesSessionProjectedMessagesUntouched )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 813;
    request.m_Context.m_SystemPrompt = wxString( 100, wxS( 's' ) );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxString( 100, wxS( 't' ) ) );
    request.m_UserText = wxS( "x" );
    request.m_Context.m_Messages.push_back(
            { wxS( "assistant" ), wxS( "OLD_MESSAGE_MUST_NOT_SURVIVE" ) } );
    request.m_Context.m_Messages.push_back(
            { wxS( "user" ),
              wxS( "NEWEST_MESSAGE_MUST_SURVIVE:" )
                      + wxString( 700, wxS( 'n' ) ) } );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_Context.m_Messages.size(), 3 );
    BOOST_CHECK( compiled.m_Context.m_Messages.at( 1 ).m_Text.StartsWith(
            wxS( "NEWEST_MESSAGE_MUST_SURVIVE:" ) ) );
    BOOST_CHECK( compiled.m_Context.m_Messages.front().m_Text.Contains(
            wxS( "OLD_MESSAGE_MUST_NOT_SURVIVE" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotApplyASeparateFixedInputBudget )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    int callCount = 0;
    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            [&]( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& aResponse, wxString& )
            {
                ++callCount;
                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":\"sent\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 812;
    request.m_Context.m_SystemPrompt = wxString( 500, wxS( 's' ) );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"fixed_tool\","
                 "\"description\":\"" )
            + wxString( 500, wxS( 't' ) )
            + wxS( "\",\"parameters\":{\"type\":\"object\"}}}]" ) );
    request.m_UserText = wxS( "send the current request" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( callCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "sent" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerKeepsDefaultContextOmissionsOutOfUserMessage )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 88;
    request.m_UserText = wxS( "inspect bounded context" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "canvas.viewport" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri =
            wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "viewport-1" );
    request.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "viewport_raw" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 12;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 8;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 48;

    for( int i = 0; i < 6; ++i )
    {
        AI_ACTIVITY_RECORD activity;
        activity.m_Sequence = static_cast<uint64_t>( i + 1 );
        activity.m_ActionName = wxString::Format( wxS( "activity-%02d" ), i );
        activity.m_Message = wxString::Format( wxS( "activity-message-%02d" ), i );
        request.m_ContextSnapshot.m_RecentActivity.push_back( activity );
    }

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );
    BOOST_CHECK_EQUAL( messages.at( 1 )["role"].get<std::string>(), "user" );

    const std::string userContent =
            messages.at( 1 )["content"].is_string()
                    ? messages.at( 1 )["content"].get<std::string>()
                    : messages.at( 1 )["content"].dump();

    BOOST_CHECK( userContent.find( "Omitted provider input blocks" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "editor.recent_activity" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "older_activity_omitted" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "visual.frame.pixels" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "visual_pixels_disabled" )
                 == std::string::npos );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains( wxS( "editor.recent_activity" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains( wxS( "visual.frame.pixels" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerSummarizesCallerOmittedInputBlocks )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 188;
    request.m_UserText = wxS( "inspect bounded input" );

    AI_PROVIDER_INPUT_BLOCK omitted;
    omitted.m_Id = wxS( "chat.large_tool_result" );
    omitted.m_Kind = wxS( "tool_result" );
    omitted.m_Source = wxS( "chat_session" );
    omitted.m_Included = false;
    omitted.m_OmissionReason = wxS( "caller_omitted" );
    omitted.m_OriginalChars = 4096;
    request.m_ProviderInputBlocks.push_back( omitted );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );

    const std::string userContent =
            messages.at( 1 )["content"].is_string()
                    ? messages.at( 1 )["content"].get<std::string>()
                    : messages.at( 1 )["content"].dump();

    BOOST_CHECK( userContent.find( "Omitted provider input blocks" )
                 != std::string::npos );
    BOOST_CHECK( userContent.find( "chat.large_tool_result" )
                 != std::string::npos );
    BOOST_CHECK( userContent.find( "caller_omitted" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerKeepsProviderContractsOutOfUserMessage )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 89;
    request.m_UserText = wxS( "review next action contract" );
    request.m_Context.m_ResponseFormat = AiTestResponseFormatFromOpenAiJson(
            wxS( "{\"type\":\"json_schema\",\"json_schema\":{\"name\":\"next_action\","
                 "\"schema\":{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\"}},"
                 "\"required\":[\"action\"]}}}" ) );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_test_tool\","
                 "\"description\":\"Test tool\",\"parameters\":{\"type\":\"object\"}}}]" ) );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );
    BOOST_CHECK_EQUAL( messages.at( 1 )["role"].get<std::string>(), "user" );

    const std::string userContent =
            messages.at( 1 )["content"].is_string()
                    ? messages.at( 1 )["content"].get<std::string>()
                    : messages.at( 1 )["content"].dump();

    BOOST_CHECK( userContent.find( "Provider response contract" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "json_schema" ) == std::string::npos );
    BOOST_CHECK( userContent.find( "\"action\"" ) == std::string::npos );
    BOOST_CHECK( userContent.find( "Provider callable tool catalog" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "kisurf_test_tool" ) == std::string::npos );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );
    BOOST_CHECK( compiled.m_Context.m_ResponseFormat.m_Kind == request.m_Context.m_ResponseFormat.m_Kind );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_ResponseFormat.m_SchemaJson,
                       request.m_Context.m_ResponseFormat.m_SchemaJson );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Tools.size(), request.m_Context.m_Tools.size() );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "provider.response_format" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains(
            wxS( "provider.tools" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains( wxS( "response_schema" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "kisurf_test_tool" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotAdvertiseUnavailableObservationTool )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 890;
    request.m_UserText = wxS( "finalize without tools" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Summary = wxS( "UNAVAILABLE_CONTEXT_NEEDLE" );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "UNAVAILABLE_CONTEXT_NEEDLE" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains( wxS( "board_view_tool" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "Editor context is available on demand through tools" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotNameMissingObservationTool )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 8901;
    request.m_UserText = wxS( "continue with unrelated tool catalog" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Summary = wxS( "UNRELATED_CONTEXT_NEEDLE" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_test_tool\","
                 "\"description\":\"Test tool\",\"parameters\":{\"type\":\"object\"}}}]" ) );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "UNRELATED_CONTEXT_NEEDLE" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains( wxS( "board_view_tool" ) ) );
    BOOST_CHECK( AiTestCompiledCurrentUserText( compiled ).Contains(
            wxS( "Editor context is not injected into this prompt" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotRecompactSessionProvidedHistory )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 891;
    request.m_UserText = wxS( "continue the PCB task" );
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Summary =
            wxS( "FIXED_CONTEXT_NEEDLE active PCB board summary" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"FIXED_TOOL_NEEDLE\","
                 "\"description\":\"fixed callable tool\",\"parameters\":{\"type\":\"object\"}}}]" ) );

    AI_PROVIDER_INPUT_BLOCK chatHistory;
    chatHistory.m_Id = wxS( "chat.recent_turns" );
    chatHistory.m_Kind = wxS( "chat_recent_turns" );
    chatHistory.m_Source = wxS( "chat_session" );
    chatHistory.m_Text = wxS( "Previous chat turns:\nassistant: " );

    for( int i = 0; i < 4000; ++i )
        chatHistory.m_Text << wxS( "x" );

    chatHistory.m_Text << wxS( " OLD_CHAT_TAIL_SHOULD_BE_TRUNCATED" );
    request.m_ProviderInputBlocks.push_back( chatHistory );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( AiTestCompiledCurrentUserText( compiled ).Contains(
            wxS( "Editor context is not injected into this prompt" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "FIXED_CONTEXT_NEEDLE" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "FIXED_TOOL_NEEDLE" ) ) );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Tools.size(), request.m_Context.m_Tools.size() );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "chat.recent_turns" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "truncated_budget" ) ) );
    BOOST_CHECK( AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "OLD_CHAT_TAIL_SHOULD_BE_TRUNCATED" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerKeepsConversationMessagesSeparate )
{
    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "continue routing" );
    request.m_Context.m_Messages.push_back(
            { wxS( "user" ), wxS( "prior placement constraint" ) } );
    request.m_Context.m_Messages.push_back(
            { wxS( "assistant" ), wxS( "acknowledged" ) } );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 4 );
    BOOST_CHECK_EQUAL( messages.at( 0 )["role"].get<std::string>(), "system" );
    BOOST_CHECK_EQUAL( messages.at( 1 )["role"].get<std::string>(), "user" );
    BOOST_CHECK_EQUAL( messages.at( 1 )["content"].get<std::string>(),
                       "prior placement constraint" );
    BOOST_CHECK_EQUAL( messages.at( 2 )["role"].get<std::string>(), "assistant" );
    BOOST_CHECK_EQUAL( messages.at( 2 )["content"].get<std::string>(),
                       "acknowledged" );
    BOOST_CHECK_EQUAL( messages.at( 3 )["role"].get<std::string>(), "user" );

    const std::string currentUserContent =
            messages.at( 3 )["content"].is_string()
                    ? messages.at( 3 )["content"].get<std::string>()
                    : messages.at( 3 )["content"].dump();

    BOOST_CHECK( currentUserContent.find( "continue routing" )
                 != std::string::npos );
    BOOST_CHECK( currentUserContent.find( "prior placement constraint" )
                 == std::string::npos );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerKeepsLargeToolCatalogOutOfUserMessage )
{
    nlohmann::json tools = nlohmann::json::array();

    for( int i = 0; i < 32; ++i )
    {
        tools.push_back( {
            { "type", "function" },
            { "function",
              {
                  { "name", "kisurf_large_tool_" + std::to_string( i ) },
                  { "description",
                    "RAW_VERBOSE_TOOL_DESCRIPTION_NEEDLE_" + std::to_string( i )
                            + std::string( 160, 'x' ) },
                  { "parameters",
                    {
                        { "type", "object" },
                        { "properties",
                          {
                              { "argument",
                                {
                                    { "type", "string" },
                                    { "description",
                                      "RAW_VERBOSE_SCHEMA_NEEDLE_" + std::to_string( i )
                                              + std::string( 160, 'y' ) }
                                } }
                          } }
                    } }
              } } } );
    }

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 90;
    request.m_UserText = wxS( "review compact tool catalog" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog( wxString::FromUTF8( tools.dump().c_str()) );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );

    const std::string userContent =
            messages.at( 1 )["content"].is_string()
                    ? messages.at( 1 )["content"].get<std::string>()
                    : messages.at( 1 )["content"].dump();

    BOOST_CHECK( userContent.find( "Provider callable tool catalog summary" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "summarized_tool_catalog" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "\"tool_count\":32" ) == std::string::npos );
    BOOST_CHECK( userContent.find( "kisurf_large_tool_31" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "RAW_VERBOSE_TOOL_DESCRIPTION_NEEDLE_31" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "RAW_VERBOSE_SCHEMA_NEEDLE_31" )
                 == std::string::npos );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_Tools.size(), request.m_Context.m_Tools.size() );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "provider.tools" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains( wxS( "summarized_tool_catalog" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "RAW_VERBOSE_TOOL_DESCRIPTION_NEEDLE_31" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerKeepsLargeResponseSchemaOutOfUserMessage )
{
    nlohmann::json properties = nlohmann::json::object();
    nlohmann::json required = nlohmann::json::array();

    for( int i = 0; i < 32; ++i )
    {
        const std::string name = "field_" + std::to_string( i );
        properties[name] = {
            { "type", "string" },
            { "description",
              "RAW_VERBOSE_RESPONSE_SCHEMA_NEEDLE_" + std::to_string( i )
                      + std::string( 180, 'z' ) }
        };
        required.push_back( name );
    }

    nlohmann::json responseFormat = {
        { "type", "json_schema" },
        { "json_schema",
          {
              { "name", "large_next_action_review" },
              { "schema",
                {
                    { "type", "object" },
                    { "properties", properties },
                    { "required", required },
                    { "additionalProperties", false }
                } }
          } }
    };

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 91;
    request.m_UserText = wxS( "review compact response schema" );
    request.m_Context.m_ResponseFormat =
            AiTestResponseFormatFromOpenAiJson(
            wxString::FromUTF8( responseFormat.dump().c_str()) );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 2 );

    const std::string userContent =
            messages.at( 1 )["content"].is_string()
                    ? messages.at( 1 )["content"].get<std::string>()
                    : messages.at( 1 )["content"].dump();

    BOOST_CHECK( userContent.find( "Provider response contract summary" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "summarized_response_schema" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "large_next_action_review" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "\"property_count\":32" )
                 == std::string::npos );
    BOOST_CHECK( userContent.find( "field_31" ) == std::string::npos );
    BOOST_CHECK( userContent.find( "RAW_VERBOSE_RESPONSE_SCHEMA_NEEDLE_31" )
                 == std::string::npos );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );
    BOOST_CHECK( compiled.m_Context.m_ResponseFormat.m_Kind == request.m_Context.m_ResponseFormat.m_Kind );
    BOOST_CHECK_EQUAL( compiled.m_Context.m_ResponseFormat.m_SchemaJson,
                       request.m_Context.m_ResponseFormat.m_SchemaJson );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "provider.response_format" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "summarized_response_schema" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesLargeToolResultsOutsideContextLimit )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 82;
    request.m_UserText = wxS( "continue after tool" );

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 82;
    result.m_ToolCallId = wxS( "call_large" );
    result.m_ToolName = wxS( "generic_verbose_tool" );
    result.m_ArgumentsJson = wxS( "{\"script\":\"" )
                             + wxString( 'a', 6000 )
                             + wxS( "LONG_ARGUMENT_NEEDLE\"}" );
    wxString rawPayload;

    for( int i = 0; i < 4000; ++i )
        rawPayload << wxS( "x" );

    result.m_ResultJson = wxS( "{\"stdout\":\"" )
                          + rawPayload
                          + wxS( "RAW_PAYLOAD_NEEDLE\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );
    BOOST_CHECK( !compiled.m_ProviderInputHasOmissions );
    BOOST_CHECK_EQUAL( compiled.m_ToolResults.front().m_ResultJson,
                       result.m_ResultJson );
    BOOST_CHECK_EQUAL( compiled.m_ToolResults.front().m_ArgumentsJson,
                       result.m_ArgumentsJson );
    BOOST_CHECK( compiled.m_ToolResults.front().m_ArgumentsJson.Contains(
            wxS( "LONG_ARGUMENT_NEEDLE" ) ) );
    BOOST_CHECK( compiled.m_ToolResults.front().m_ResultJson.Contains(
            wxS( "RAW_PAYLOAD_NEEDLE" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "tool_result" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesCompleteEnvelopeInLargeToolResults )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 85;
    request.m_UserText = wxS( "continue after large edit result" );

    nlohmann::json payload = {
        { "payload", { { "large_blob", std::string( 4000, 'x' ) } } },
        { "status", "success" },
        { "execution_id", "exec-provider-large-1" },
        { "attempt_id", 17 },
        { "effect", "live_mutation" },
        { "details", { { "modified_handles", { "H1", "H2" } } } },
        { "diagnostics",
          { { { "code", "VALUE_CLAMPED" },
              { "message", "Width clamped to netclass minimum." } } } } };

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 85;
    result.m_ToolCallId = wxS( "call_large_envelope" );
    result.m_ToolName = wxS( "kisurf_run_script" );
    result.m_ArgumentsJson =
            wxS( "{\"script\":\"session.move_items(...)\"}" );
    result.m_ResultJson = wxString::FromUTF8( payload.dump().c_str() );
    result.m_Allowed = true;
    result.m_Executed = true;
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );
    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    BOOST_CHECK_EQUAL(
            compiledResult["status"].get<std::string>(),
            "success" );
    BOOST_CHECK_EQUAL(
            compiledResult["execution_id"].get<std::string>(),
            "exec-provider-large-1" );
    BOOST_CHECK_EQUAL(
            compiledResult["attempt_id"].get<int>(), 17 );
    BOOST_CHECK_EQUAL(
            compiledResult["effect"].get<std::string>(),
            "live_mutation" );
    BOOST_CHECK_EQUAL(
            compiledResult["details"]["modified_handles"]
                    .at( 0 )
                    .get<std::string>(),
            "H1" );
    BOOST_CHECK_EQUAL(
            compiledResult["diagnostics"].at( 0 )["code"]
                    .get<std::string>(),
            "VALUE_CLAMPED" );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesPayloadExpectedArgumentsInLargeFailures )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 87;
    request.m_UserText = wxS( "continue after invalid tool call" );

    nlohmann::json typeEnum = nlohmann::json::array(
            { "routing", "track_segment", "via", "zone", "footprint" } );

    nlohmann::json expectedArguments = nlohmann::json::object();
    expectedArguments["type"] = "object";
    expectedArguments["properties"] = nlohmann::json::object();
    expectedArguments["properties"]["filter"] = nlohmann::json::object();
    expectedArguments["properties"]["filter"]["type"] = "object";
    expectedArguments["properties"]["filter"]["properties"] = nlohmann::json::object();
    expectedArguments["properties"]["filter"]["properties"]["type"] =
            nlohmann::json::object();
    expectedArguments["properties"]["filter"]["properties"]["type"]["oneOf"] =
            nlohmann::json::array(
                    { { { "type", "string" }, { "enum", typeEnum } },
                      { { "type", "array" },
                        { "items",
                          { { "type", "string" }, { "enum", typeEnum } } } } } );

    nlohmann::json payload = {
        { "ok", false },
        { "status", "invalid" },
        { "error_code", "invalid_arguments" },
        { "message", "filter.type does not accept tracks" },
        { "payload",
          { { "invalid_field", "filter.type" },
            { "expected_arguments", expectedArguments },
            { "large_diagnostic_blob", std::string( 4000, 'x' ) } } }
    };

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 87;
    result.m_ToolCallId = wxS( "call_invalid_query" );
    result.m_ToolName = wxS( "kisurf_query_items" );
    result.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"tracks\"}}" );
    result.m_ResultJson = wxString::FromUTF8( payload.dump().c_str() );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = wxS( "invalid_arguments" );
    result.m_Message = wxS( "filter.type does not accept tracks" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );
    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    const nlohmann::json& summary = compiledResult;
    BOOST_CHECK_EQUAL( summary["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( summary["error_code"].get<std::string>(),
                       "invalid_arguments" );
    BOOST_CHECK_EQUAL( summary["payload"]["invalid_field"].get<std::string>(),
                       "filter.type" );

    const nlohmann::json& scalarEnum =
            summary["payload"]["expected_arguments"]["properties"]["filter"]
                   ["properties"]["type"]["oneOf"][0]["enum"];
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "routing" )
                 != scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "track_segment" )
                 != scalarEnum.end() );
    BOOST_CHECK( std::find( scalarEnum.begin(), scalarEnum.end(), "tracks" )
                 == scalarEnum.end() );
    BOOST_CHECK( !summary.contains( "retryable" ) );
    BOOST_CHECK( !summary.contains( "retry_hint" ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesCompleteValidationResult )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 83;
    request.m_UserText = wxS( "summarize validation" );

    nlohmann::json issues = nlohmann::json::array();

    for( int i = 0; i < 16; ++i )
    {
        issues.push_back( {
                { "severity", i == 0 ? "error" : "warning" },
                { "title", i == 0 ? "Clearance violation"
                                   : "Footprint not found in libraries" },
                { "message", "Synthetic validation issue with verbose details" },
                { "source", "pcbnew.drc_engine" } } );
    }

    nlohmann::json payload = {
        { "status", "validation_completed" },
        { "tool", "kisurf_run_validation" },
        { "validation",
          { { "issue_count", issues.size() },
            { "level", "full_drc" },
            { "status", "native_checked" },
            { "issues", issues } } } };

    wxString padding;

    for( int i = 0; i < 5000; ++i )
        padding << wxS( "x" );

    payload["padding"] = padding.ToStdString();

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 83;
    result.m_ToolCallId = wxS( "call_validation" );
    result.m_ToolName = wxS( "kisurf_run_validation" );
    result.m_ArgumentsJson = wxS( "{\"level\":\"full_drc\"}" );
    result.m_ResultJson = wxString::FromUTF8( payload.dump().c_str() );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );

    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    BOOST_CHECK_EQUAL( compiledResult["validation"]["issue_count"].get<int>(),
                       16 );
    BOOST_CHECK_EQUAL(
            compiledResult["validation"]["issues"].at( 0 )["title"]
                    .get<std::string>(),
            "Clearance violation" );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesCompleteQueryItemsResult )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 84;
    request.m_UserText = wxS( "count current board items" );

    nlohmann::json items = nlohmann::json::array();

    for( int i = 0; i < 64; ++i )
    {
        items.push_back( {
                { "handle", "session:1:" + std::to_string( i + 1 ) },
                { "type", i < 40 ? "track_segment" : "via" },
                { "net", "GND" },
                { "layer", i < 40 ? "F.Cu" : "F.Cu/B.Cu" },
                { "geometry", { { "start", { { "x", i * 100 }, { "y", 0 } } },
                                { "end", { { "x", i * 100 + 50 }, { "y", 0 } } } } } } );
    }

    nlohmann::json payload = {
        { "status", "items" },
        { "total_count", 64 },
        { "returned_count", 64 },
        { "truncated", false },
        { "filter", { { "type", "track_segment" } } },
        { "items", items },
        { "board_mutated", false } };

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 84;
    result.m_ToolCallId = wxS( "call_query_items" );
    result.m_ToolName = wxS( "kisurf_query_items" );
    result.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"track_segment\"}}" );
    result.m_ResultJson = wxString::FromUTF8( payload.dump().c_str() );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );
    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    BOOST_CHECK_EQUAL( compiledResult["status"].get<std::string>(),
                       "items" );
    BOOST_CHECK_EQUAL( compiledResult["total_count"].get<int>(), 64 );
    BOOST_CHECK_EQUAL( compiledResult["returned_count"].get<int>(), 64 );
    BOOST_CHECK( !compiledResult["truncated"].get<bool>() );
    BOOST_CHECK_EQUAL( compiledResult["filter"]["type"].get<std::string>(),
                       "track_segment" );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerDoesNotReplaceLargeToolResultWithArtifactReference )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 86;
    request.m_UserText = wxS( "review long tool output" );

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 86;
    result.m_ToolCallId = wxS( "call_artifact" );
    result.m_ToolName = wxS( "generic_verbose_tool" );
    result.m_ArgumentsJson = wxS( "{\"mode\":\"long\"}" );

    wxString rawPayload;

    for( int i = 0; i < 6000; ++i )
        rawPayload << wxS( "a" );

    result.m_ResultJson = wxS( "{\"stdout\":\"" ) + rawPayload + wxS( "\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );

    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    BOOST_CHECK( compiledResult.contains( "stdout" ) );
    BOOST_CHECK( !compiledResult.contains( "artifact_ref" ) );

    nlohmann::json promptTrace = nlohmann::json::parse(
            compiled.m_PromptTraceJson.ToStdString() );

    bool sawArtifactRef = false;

    for( const nlohmann::json& block : promptTrace["blocks"] )
    {
        if( block.value( "id", std::string() ) != "call_artifact" )
            continue;

        sawArtifactRef = block.contains( "metadata" )
                         && block["metadata"].contains( "artifact_ref" )
                         && block["metadata"]["artifact_ref"].value(
                                    "retention", std::string() )
                            == "trace";
    }

    BOOST_CHECK( !sawArtifactRef );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerPreservesLargeScriptResultInline )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 87;
    request.m_UserText = wxS( "review long script output" );

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 87;
    result.m_ToolCallId = wxS( "call_script_artifact" );
    result.m_ToolName = wxS( "kisurf_run_script" );
    result.m_ArgumentsJson =
            wxS( "{\"metadata\":{\"script_id\":\"long-script\"},\"script\":\"print('x')\"}" );

    wxString rawPayload;

    for( int i = 0; i < 6000; ++i )
        rawPayload << wxS( "s" );

    result.m_ResultJson = wxS( "{\"stdout\":\"" ) + rawPayload + wxS( "\"}" );
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );

    nlohmann::json compiledResult = nlohmann::json::parse(
            compiled.m_ToolResults.front().m_ResultJson.ToStdString() );

    BOOST_CHECK( compiledResult.contains( "stdout" ) );
    BOOST_CHECK( !compiledResult.contains( "artifact_ref" ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerRequiresMemoryToolInsteadOfAutomaticInjection )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 83;
    request.m_UserText = wxS( "route USB pair near connector" );

    AI_PROVIDER_INPUT_BLOCK memory;
    memory.m_Id = wxS( "memory.rule.usb-clearance" );
    memory.m_Kind = wxS( "retrieved_memory" );
    memory.m_Source = wxS( "local_text_memory" );
    memory.m_Text = wxS( "Rule memory: USB differential pair clearance is 0.20 mm" );
    memory.m_MetadataJson =
            wxS( "{\"project_id\":\"project-a\",\"document_id\":\"board-1\","
                 "\"type\":\"rule_memory\"}" );
    request.m_RetrievedMemoryBlocks.push_back( memory );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( compiled.m_ContextCompiled );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "Retrieved local memory" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "USB differential pair clearance" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "memory.rule.usb-clearance" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "retrieved_memory" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "memory_requires_tool_call" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerOmitsVisualObservationSidecarByDefault )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 84;
    request.m_UserText = wxS( "inspect placement preview" );
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "canvas.annotated_roi" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "frame-1" );
    request.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "annotated_roi" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 64;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 64;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 128;
    request.m_ContextSnapshot.m_Visual.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-1\",\"frame_kind\":\"annotated_roi\","
                 "\"anchors\":[{\"anchor_id\":\"A1\",\"handle\":\"handle-U3\"}]}" );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( compiled.m_ContextCompiled );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "Visual observation artifact" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "handle-U3" ) ) );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "visual_observation_artifact" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains(
            wxS( "Editor context is not injected into this prompt" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "kisurf_get_board_view" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerIncludesVisualObservationSidecarWhenContextInline )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 84;
    request.m_UserText = wxS( "inspect placement preview" );
    request.m_IncludeContextSnapshotInPrompt = true;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "canvas.annotated_roi" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "frame-1" );
    request.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "annotated_roi" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 64;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 64;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 128;
    request.m_ContextSnapshot.m_Visual.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-1\",\"frame_kind\":\"annotated_roi\","
                 "\"anchors\":[{\"anchor_id\":\"A1\",\"handle\":\"handle-U3\"}]}" );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( compiled.m_ContextCompiled );
    BOOST_CHECK( AiTestCompiledCurrentUserText(compiled ).Contains(
            wxS( "Visual observation artifact" ) ) );
    BOOST_CHECK( AiTestCompiledCurrentUserText(compiled ).Contains( wxS( "frame-1" ) ) );
    BOOST_CHECK( AiTestCompiledCurrentUserText( compiled ).Contains( wxS( "handle-U3" ) ) );
    BOOST_CHECK(compiled.m_PromptTraceJson.Contains(
            wxS( "visual_observation_artifact" ) ) );
    BOOST_CHECK(compiled.m_PromptTraceJson.Contains(
            wxS( "frame-1" ) ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerBuildsStandardMessageFlow )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 85;
    request.m_Context.m_SystemPrompt = wxS( "System override." );
    request.m_UserText = wxS( "review this attempt" );
    request.m_IncludeContextSnapshotInPrompt = true;
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "canvas.preview_after" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    request.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "frame-review-1" );
    request.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "preview_after" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 12;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 8;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 48;
    request.m_ContextSnapshot.m_Visual.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-review-1\","
                 "\"anchors\":[{\"anchor_id\":\"A1\",\"handle\":\"handle-track\"}]}" );

    AI_TOOL_CALL_RECORD toolResult;
    toolResult.m_ToolCallId = wxS( "call-1" );
    toolResult.m_ToolName = wxS( "validate_hidden_attempt" );
    toolResult.m_ArgumentsJson = wxS( "{\"grade\":\"preview\"}" );
    toolResult.m_ResultJson = wxS( "{\"validation_passed\":true}" );
    toolResult.m_Allowed = true;
    toolResult.m_Executed = true;
    request.m_ToolResults.push_back( toolResult );

    wxString       messagesJson = AiTestOpenAiMessagesJson( request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE( messages.is_array() );
    BOOST_REQUIRE_EQUAL( messages.size(), 4 );
    BOOST_CHECK_EQUAL( messages.at( 0 )["role"].get<std::string>(), "system" );
    BOOST_CHECK_EQUAL( messages.at( 0 )["content"].get<std::string>(), "System override." );
    BOOST_CHECK_EQUAL( messages.at( 1 )["role"].get<std::string>(), "user" );
    BOOST_REQUIRE( messages.at( 1 )["content"].is_array() );
    BOOST_CHECK_EQUAL( messages.at( 1 )["content"].at( 0 )["type"].get<std::string>(), "text" );
    BOOST_CHECK( messages.at( 1 )["content"].at( 0 )["text"].get<std::string>().find( "Visual observation artifact" )
                 != std::string::npos );
    BOOST_CHECK( messages.at( 1 )["content"].at( 0 )["text"].get<std::string>().find( "handle-track" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( messages.at( 1 )["content"].at( 1 )["type"].get<std::string>(), "image_url" );
    BOOST_CHECK_EQUAL( messages.at( 2 )["role"].get<std::string>(), "assistant" );
    BOOST_CHECK( messages.at( 2 ).contains( "tool_calls" ) );
    BOOST_CHECK_EQUAL( messages.at( 3 )["role"].get<std::string>(), "tool" );
    BOOST_CHECK_EQUAL( messages.at( 3 )["tool_call_id"].get<std::string>(), "call-1" );
    BOOST_CHECK( messages.at( 3 )["content"].get<std::string>().find( "validation_passed" ) != std::string::npos );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerAddsToolResultBoardStateProvenance )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 101;
    request.m_UserText = wxS( "continue after validation" );
    request.m_ContextVersion.m_DocumentRevision = 42;
    request.m_ContextVersion.m_SelectionRevision = 7;
    request.m_ContextVersion.m_ViewRevision = 9;
    request.m_ContextSnapshot.m_Version = request.m_ContextVersion;

    AI_TOOL_CALL_RECORD toolResult;
    toolResult.m_ToolCallId = wxS( "call-provenance" );
    toolResult.m_ToolName = wxS( "validate_hidden_attempt" );
    toolResult.m_ResultJson = wxS( "{\"validation_passed\":true}" );
    toolResult.m_Allowed = true;
    toolResult.m_Executed = true;
    request.m_ToolResults.push_back( toolResult );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "board_state_version" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains(
            wxS( "\"document_revision\":42" ) ) );
    BOOST_CHECK( compiled.m_PromptTraceJson.Contains( wxS( "call-provenance" ) ) );

    wxString messagesJson = AiTestOpenAiMessagesJson(
            request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 4 );
    nlohmann::json toolContent = nlohmann::json::parse(
            messages.at( 3 )["content"].get<std::string>() );
    BOOST_REQUIRE( toolContent.contains( "provenance" ) );
    BOOST_CHECK_EQUAL(
            toolContent["provenance"]["tool_call_id"].get<std::string>(),
            "call-provenance" );
    BOOST_CHECK_EQUAL(
            toolContent["provenance"]["board_state_version"]["document_revision"]
                    .get<uint64_t>(),
            42 );
    BOOST_CHECK( toolContent["result"].contains( "validation_passed" ) );
}


BOOST_AUTO_TEST_CASE( ProviderMessageCompilerAttachesBoardViewToolImage )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 102;
    request.m_UserText = wxS( "inspect the board view" );

    AI_TOOL_CALL_RECORD toolResult;
    toolResult.m_ToolCallId = wxS( "call-board-view" );
    toolResult.m_ToolName = wxS( "kisurf_get_board_view" );
    toolResult.m_ArgumentsJson = wxS( "{\"scope\":\"board\"}" );
    toolResult.m_ResultJson = wxS( "{\"status\":\"board_view_captured\"}" );
    toolResult.m_Allowed = true;
    toolResult.m_Executed = true;
    toolResult.m_Visual.m_Source = wxS( "pcbnew.board_view_tool" );
    toolResult.m_Visual.m_MimeType = wxS( "image/png" );
    toolResult.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
    toolResult.m_Visual.m_WidthPx = 12;
    toolResult.m_Visual.m_HeightPx = 8;
    toolResult.m_Visual.m_ByteSize = 48;
    request.m_ToolResults.push_back( toolResult );

    wxString       messagesJson = AiTestOpenAiMessagesJson( request, wxS( "Default system prompt." ) );
    nlohmann::json messages = nlohmann::json::parse( messagesJson.ToStdString() );

    BOOST_REQUIRE_EQUAL( messages.size(), 5 );
    BOOST_CHECK_EQUAL( messages.at( 2 )["role"].get<std::string>(), "assistant" );
    BOOST_CHECK_EQUAL( messages.at( 3 )["role"].get<std::string>(), "tool" );
    BOOST_CHECK_EQUAL( messages.at( 4 )["role"].get<std::string>(), "user" );
    BOOST_REQUIRE( messages.at( 4 )["content"].is_array() );
    BOOST_CHECK( messages.at( 4 )["content"].at( 0 )["text"].get<std::string>().find( "call-board-view" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( messages.at( 4 )["content"].at( 1 )["image_url"]["url"].get<std::string>(),
                       "data:image/png;base64,dW5pdA==" );
}


BOOST_AUTO_TEST_CASE( ProviderInputCompilerAlwaysPreservesExplicitBoardViewPixels )
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 103;
    request.m_UserText = wxS( "inspect the explicit board image" );

    AI_TOOL_CALL_RECORD toolResult;
    toolResult.m_ToolCallId = wxS( "call-board-view-policy" );
    toolResult.m_ToolName = wxS( "kisurf_get_board_view" );
    toolResult.m_ResultJson = wxS( "{\"status\":\"board_view_captured\"}" );
    toolResult.m_Allowed = true;
    toolResult.m_Executed = true;
    toolResult.m_Visual.m_Source = wxS( "pcbnew.board_view_tool" );
    toolResult.m_Visual.m_MimeType = wxS( "image/png" );
    toolResult.m_Visual.m_DataUri = wxS( "data:image/png;base64," )
                                         + wxString( 'A', 2200000 );
    toolResult.m_Visual.m_WidthPx = 1200;
    toolResult.m_Visual.m_HeightPx = 1033;
    toolResult.m_Visual.m_ByteSize = 1667749;
    request.m_ToolResults.push_back( toolResult );

    AI_PROVIDER_REQUEST compiled = AiCompileProviderInput( request );

    BOOST_REQUIRE_EQUAL( compiled.m_ToolResults.size(), 1 );
    BOOST_CHECK( compiled.m_ToolResults.front().m_Visual.HasPixels() );
    BOOST_CHECK_EQUAL( compiled.m_ToolResults.front().m_Visual.m_DataUri,
                       toolResult.m_Visual.m_DataUri );
    BOOST_CHECK( !compiled.m_PromptTraceJson.Contains(
            wxS( "visual_payload_budget" ) ) );

    nlohmann::json messages = nlohmann::json::parse( AiTestOpenAiMessagesJson( compiled, wxS( "system" ) ).ToStdString() );
    BOOST_REQUIRE_EQUAL( messages.size(), 5 );
    BOOST_CHECK_EQUAL(
            messages.back()["content"].at( 1 )["image_url"]["url"].get<std::string>().size(),
            toolResult.m_Visual.m_DataUri.length() );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderDoesNotInventDefaultKiSurfTools )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );

                BOOST_CHECK( !body.contains( "tools" ) );
                BOOST_CHECK( !body.contains( "tool_choice" ) );
                BOOST_CHECK( !body.contains("parallel_tool_calls") );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 21;
    request.m_UserText = wxS( "inspect" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 21 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.size(), 0 );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderUsesRequestSpecificToolCatalog )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );

                BOOST_REQUIRE( body.contains( "tools" ) );
                BOOST_REQUIRE( body["tools"].is_array() );
                BOOST_REQUIRE_EQUAL( body["tools"].size(), 1 );
                BOOST_CHECK_EQUAL( body["tools"].at( 0 )["function"]["name"].get<std::string>(),
                                   "kisurf_next_action_observe" );

                BOOST_REQUIRE( body.contains( "messages" ) );
                BOOST_REQUIRE( body["messages"].is_array() );
                BOOST_REQUIRE_GE( body["messages"].size(), 2 );

                const nlohmann::json& userMessage = body["messages"].at( 1 );
                const std::string userContent =
                        userMessage["content"].is_string()
                                ? userMessage["content"].get<std::string>()
                                : userMessage["content"].dump();

                BOOST_CHECK( userContent.find( "kisurf_next_action_observe" )
                             == std::string::npos );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 24;
    request.m_UserText = wxS( "next action decision" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_next_action_observe\","
                 "\"description\":\"Observe a bounded semantic event.\","
                 "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 24 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ready" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderRequestsAutomaticToolChoiceWhenToolsAreAvailable )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );

                BOOST_REQUIRE( body.contains( "tools" ) );
                BOOST_REQUIRE( body["tools"].is_array() );
                BOOST_CHECK( !body["tools"].empty() );
                BOOST_REQUIRE( body.contains( "tool_choice" ) );
                BOOST_CHECK_EQUAL( body["tool_choice"].get<std::string>(), "auto" );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 2401;
    request.m_UserText = wxS( "create a via preview" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_run_script\","
                 "\"description\":\"Run a script.\","
                 "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 2401 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ready" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderKeepsRequestToolCatalogWhenDefaultToolsDisabled )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );

                BOOST_REQUIRE( body.contains( "tools" ) );
                BOOST_REQUIRE( body["tools"].is_array() );
                BOOST_REQUIRE_EQUAL( body["tools"].size(), 1 );
                BOOST_CHECK_EQUAL( body["tools"].at( 0 )["function"]["name"].get<std::string>(),
                                   "kisurf_run_script" );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 25;
    request.m_UserText = wxS( "next action review" );
    request.m_Context.m_Tools = AiTestModelToolsFromOpenAiCatalog(
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"kisurf_run_script\","
                 "\"description\":\"Run a bounded Next Action script plan.\","
                 "\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"additionalProperties\":false}}}]" ) );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 25 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ready" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderAcceptsNextActionCallableToolCatalog )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );

                BOOST_REQUIRE( body.contains( "tools" ) );
                BOOST_REQUIRE( body["tools"].is_array() );
                BOOST_CHECK( !body["tools"].empty() );

                bool sawScriptTool = false;

                for( const nlohmann::json& tool : body["tools"] )
                {
                    BOOST_REQUIRE( tool.is_object() );
                    BOOST_CHECK_EQUAL( tool.value( "type", std::string() ), "function" );
                    BOOST_REQUIRE( tool.contains( "function" ) );
                    BOOST_REQUIRE( tool["function"].contains( "name" ) );

                    const std::string name =
                            tool["function"]["name"].get<std::string>();
                    BOOST_CHECK( name.find( '.' ) == std::string::npos );
                    BOOST_CHECK_NE( name, "publish_preview" );
                    BOOST_CHECK_NE( name, "publish.preview" );

                    if( name == "kisurf_run_script" )
                        sawScriptTool = true;
                }

                BOOST_CHECK( sawScriptTool );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}" );
                return true;
            } );

    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY             registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 26;
    request.m_UserText = wxS( "next action decision" );
    request.m_Context.m_Tools =
            registry.ProjectModelTools( AI_AGENT_PROFILE_KIND::NextAction );
    BOOST_CHECK_LE( AiTestOpenAiToolsJson( request.m_Context.m_Tools ).length()
                    + AiChatAgentSystemPrompt().length(),
            request.m_ContextOutputTokenLimit );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 26 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "ready" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderParsesFunctionToolCalls )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":null,"
                             "\"tool_calls\":[{\"id\":\"call_123\",\"type\":\"function\","
                             "\"function\":{\"name\":\"test.provider_tool\","
                             "\"arguments\":\"{\\\"action\\\":\\\"pcbnew.InteractiveSelectionTool.selectionClear\\\"}\"}}]}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 22;
    request.m_UserText = wxS( "clear selection" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 22 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Tool call requested." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_RequestId, 22 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolCallId,
                       wxString( wxS( "call_123" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "test.provider_tool" ) ) );
    BOOST_CHECK( response.m_ToolCalls.front().m_ArgumentsJson.Contains(
            wxS( "pcbnew.InteractiveSelectionTool.selectionClear" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderSendsToolResultContinuationMessages )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                const nlohmann::json& messages = body["messages"];

                BOOST_REQUIRE_EQUAL( messages.size(), 4 );
                BOOST_CHECK_EQUAL( messages.at( 0 )["role"].get<std::string>(), "system" );
                BOOST_CHECK_EQUAL( messages.at( 1 )["role"].get<std::string>(), "user" );
                BOOST_CHECK_EQUAL( messages.at( 2 )["role"].get<std::string>(), "assistant" );
                BOOST_CHECK( messages.at( 2 )["content"].is_null() );

                const nlohmann::json& toolCall = messages.at( 2 )["tool_calls"].at( 0 );
                BOOST_CHECK_EQUAL( toolCall["id"].get<std::string>(), "call_456" );
                BOOST_CHECK_EQUAL( toolCall["type"].get<std::string>(), "function" );
                BOOST_CHECK_EQUAL( toolCall["function"]["name"].get<std::string>(),
                                   "test.provider_check_tool" );
                BOOST_CHECK_EQUAL( toolCall["function"]["arguments"].get<std::string>(),
                                   "{\"action\":\"common.Control.showAgentPanel\"}" );

                BOOST_CHECK_EQUAL( messages.at( 3 )["role"].get<std::string>(), "tool" );
                BOOST_CHECK_EQUAL( messages.at( 3 )["tool_call_id"].get<std::string>(),
                                   "call_456" );
                nlohmann::json toolContent = nlohmann::json::parse(
                        messages.at( 3 )["content"].get<std::string>() );
                BOOST_CHECK( toolContent.contains( "result" ) );
                BOOST_CHECK( toolContent.contains( "provenance" ) );
                BOOST_CHECK( toolContent["result"]["allowed"].get<bool>() );
                BOOST_CHECK( !toolContent["result"]["executed"].get<bool>() );
                BOOST_CHECK_EQUAL(
                        toolContent["provenance"]["tool_call_id"].get<std::string>(),
                        "call_456" );
                BOOST_CHECK_EQUAL(
                        toolContent["provenance"]["board_state_version"]
                                ["document_revision"].get<uint64_t>(),
                        0 );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"checked\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 23;
    request.m_UserText = wxS( "check action" );

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 23;
    result.m_ToolCallId = wxS( "call_456" );
    result.m_ToolName = wxS( "test.provider_check_tool" );
    result.m_ArgumentsJson = wxS( "{\"action\":\"common.Control.showAgentPanel\"}" );
    result.m_ResultJson = wxS( "{\"allowed\":true,\"executed\":false}" );
    result.m_Allowed = true;
    result.m_Executed = false;
    request.m_ToolResults.push_back( result );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 23 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "checked" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiProviderRejectsMalformedToolCalls )
{
    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = wxS( "https://sub2api.wenming-dev.org/v1" );
    settings.m_ApiKey = wxS( "unit-test-key" );
    settings.m_Model = wxS( "unit-model" );

    AI_OPENAI_COMPAT_PROVIDER provider(
            settings,
            []( const AI_HTTP_REQUEST&, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body =
                        wxS( "{\"choices\":[{\"message\":{\"content\":null,"
                             "\"tool_calls\":[{\"id\":\"call_bad\",\"type\":\"function\","
                             "\"function\":{\"arguments\":\"{}\"}}]}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 23;
    request.m_UserText = wxS( "bad call" );

    AI_PROVIDER_RESPONSE response = provider.Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 23 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "malformed tool call" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.size(), 0 );
}


BOOST_AUTO_TEST_SUITE_END()
