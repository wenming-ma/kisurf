#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_model_context_window.h>

#include <kisurf/ai/ai_openai_compat_adapter.h>

#include <kisurf/ai/ai_provider_input_compiler.h>

#include <curl/curl.h>
#include <kicad_curl/kicad_curl_easy.h>
#include <nlohmann/json.hpp>
#include <thread_pool.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <wx/utils.h>

namespace
{
constexpr long AI_PROVIDER_HTTP_TOTAL_TIMEOUT_SECONDS = 90;


AI_HTTP_TRANSPORT_ERROR curlTransportError( int aCurlResult )
{
    switch( aCurlResult )
    {
    case CURLE_OPERATION_TIMEDOUT:
        return AI_HTTP_TRANSPORT_ERROR::Timeout;

    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_RESOLVE_HOST:
        return AI_HTTP_TRANSPORT_ERROR::NameResolution;

    case CURLE_COULDNT_CONNECT:
        return AI_HTTP_TRANSPORT_ERROR::Connection;

    case CURLE_SEND_ERROR:
        return AI_HTTP_TRANSPORT_ERROR::Send;

    case CURLE_PARTIAL_FILE:
    case CURLE_RECV_ERROR:
        return AI_HTTP_TRANSPORT_ERROR::Receive;

    case CURLE_GOT_NOTHING:
        return AI_HTTP_TRANSPORT_ERROR::EmptyResponse;

    default:
        return AI_HTTP_TRANSPORT_ERROR::Other;
    }
}

wxString normalizedUrl( const wxString& aUrl )
{
    wxString url = aUrl;
    url.Trim( true ).Trim( false );

    while( url.EndsWith( wxS( "/" ) ) )
        url.RemoveLast();

    return url;
}


wxString joinUrl( const wxString& aBaseUrl, const wxString& aPath )
{
    wxString base = normalizedUrl( aBaseUrl );

    if( aPath.StartsWith( wxS( "/" ) ) )
        return base + aPath;

    return base + wxS( "/" ) + aPath;
}


struct PROVIDER_STREAM_WRITE_CONTEXT
{
    std::string*                  m_Buffer = nullptr;
    const AI_HTTP_STREAM_HANDLER* m_Handler = nullptr;
    size_t                        m_ByteLimit = 0;
};


size_t providerStreamWriteCallback( char* aContents, size_t aSize,
                                    size_t aNmemb, void* aUserp )
{
    const size_t realSize = aSize * aNmemb;
    auto* context =
            static_cast<PROVIDER_STREAM_WRITE_CONTEXT*>( aUserp );
    if( context && context->m_ByteLimit && realSize > context->m_ByteLimit - context->m_Buffer->size() )
        return 0;

    std::string chunk( aContents, realSize );

    if( context && context->m_Buffer )
        context->m_Buffer->append( chunk );

    if( context && context->m_Handler && *context->m_Handler )
        ( *context->m_Handler )( chunk );

    return realSize;
}


int providerTransferProgressCallback( void* aUserp, curl_off_t, curl_off_t,
                                      curl_off_t, curl_off_t )
{
    const auto* cancelCheck = static_cast<const AI_HTTP_CANCEL_CHECK*>( aUserp );
    return cancelCheck && *cancelCheck && ( *cancelCheck )() ? 1 : 0;
}


bool defaultHttpHandler( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse,
                         wxString& aError )
{
    KICAD_CURL_EASY curl;
    const bool catalog = aRequest.m_Method == wxS( "GET" );
    curl.SetUserAgent( "KiSurf-AI/1.0" );
    curl.SetFollowRedirects( !catalog );
    curl.SetConnectTimeout( catalog ? 3 : 20 );
    curl.SetTimeout( catalog ? 5 : AI_PROVIDER_HTTP_TOTAL_TIMEOUT_SECONDS );

    if( !curl.SetURL( aRequest.m_Url.ToStdString() ) )
    {
        aError = wxString::Format( wxS( "Unable to set URL '%s'." ), aRequest.m_Url );
        return false;
    }

    for( const AI_HTTP_HEADER& header : aRequest.m_Headers )
        curl.SetHeader( header.m_Name.ToStdString(), header.m_Value.ToStdString() );

    std::string streamBuffer;
    PROVIDER_STREAM_WRITE_CONTEXT streamContext{
        &streamBuffer, &aRequest.m_StreamHandler, catalog ? 4u * 1024 * 1024 : 0u
    };

    if( catalog || aRequest.m_StreamHandler )
    {
        curl_easy_setopt( curl.GetCurl(), CURLOPT_WRITEFUNCTION,
                          providerStreamWriteCallback );
        curl_easy_setopt( curl.GetCurl(), CURLOPT_WRITEDATA, &streamContext );
    }

    if( aRequest.m_CancelCheck )
    {
        curl_easy_setopt( curl.GetCurl(), CURLOPT_NOPROGRESS, 0L );
        curl_easy_setopt( curl.GetCurl(), CURLOPT_XFERINFOFUNCTION,
                          providerTransferProgressCallback );
        curl_easy_setopt( curl.GetCurl(), CURLOPT_XFERINFODATA,
                          &aRequest.m_CancelCheck );
    }

    if( aRequest.m_Method == wxS( "POST" ) )
        curl.SetPostFields( aRequest.m_Body.ToStdString() );

    const int result = curl.Perform();

    if( result != CURLE_OK )
    {
        if( result == CURLE_ABORTED_BY_CALLBACK && aRequest.m_CancelCheck
            && aRequest.m_CancelCheck() )
        {
            aError = wxS( "AI provider request cancelled." );
            return false;
        }

        aResponse.m_TransportError = curlTransportError( result );
        aError = wxString::FromUTF8( curl.GetErrorText( result ).c_str() );
        return false;
    }

    aResponse.m_StatusCode = curl.GetResponseStatusCode();
    aResponse.m_Body = ( catalog || aRequest.m_StreamHandler )
                               ? wxString::FromUTF8( streamBuffer.c_str() )
                               : wxString::FromUTF8( curl.GetBuffer().c_str() );
    return true;
}


AI_PROVIDER_RESPONSE providerError( const AI_PROVIDER_REQUEST& aRequest, const wxString& aMessage )
{
    AI_PROVIDER_RESPONSE response;
    response.m_Outcome = aRequest.m_CancelCheck && aRequest.m_CancelCheck()
                                 ? AI_PROVIDER_OUTCOME::Cancelled : AI_PROVIDER_OUTCOME::Failed;
    response.m_RequestId = aRequest.m_RequestId;
    response.m_Kind = AI_SUGGESTION_KIND::Chat;
    response.m_Title = wxS( "AI Provider" );
    response.m_Body = aMessage;
    return response;
}


wxString providerHttpFailureMessage( int aStatusCode, wxString aBody )
{
    wxString detail;

    try
    {
        const wxScopedCharBuffer utf8 = aBody.utf8_str();
        const nlohmann::json parsed = nlohmann::json::parse(
                utf8.data() ? utf8.data() : "" );

        if( parsed.contains( "error" ) )
        {
            const nlohmann::json& error = parsed["error"];

            if( error.is_object() && error.contains( "message" )
                && error["message"].is_string() )
            {
                detail = wxString::FromUTF8(
                        error["message"].get_ref<const std::string&>().c_str() );
            }
            else if( error.is_string() )
            {
                detail = wxString::FromUTF8(
                        error.get_ref<const std::string&>().c_str() );
            }
        }

        if( detail.IsEmpty() && parsed.contains( "message" )
            && parsed["message"].is_string() )
        {
            detail = wxString::FromUTF8(
                    parsed["message"].get_ref<const std::string&>().c_str() );
        }
    }
    catch( const nlohmann::json::exception& )
    {
    }

    aBody.Trim( true ).Trim( false );
    wxString bodyPrefix = aBody.Left( 256 );
    bodyPrefix.MakeLower();
    const bool isHtml = bodyPrefix.Contains( wxS( "<!doctype html" ) )
                        || bodyPrefix.Contains( wxS( "<html" ) )
                        || bodyPrefix.Contains( wxS( "<body" ) );

    if( detail.IsEmpty() && !isHtml )
        detail = aBody;

    detail.Trim( true ).Trim( false );
    detail.Replace( wxS( "\r" ), wxS( " " ) );
    detail.Replace( wxS( "\n" ), wxS( " " ) );
    detail.Replace( wxS( "\t" ), wxS( " " ) );

    while( detail.Replace( wxS( "  " ), wxS( " " ) ) > 0 )
    {
    }

    constexpr size_t maxDetailChars = 400;

    if( detail.length() > maxDetailChars )
        detail = detail.Left( maxDetailChars ) + wxS( "..." );

    wxString message = wxString::Format(
            wxS( "AI provider request failed with HTTP %d." ), aStatusCode );

    if( !detail.IsEmpty() )
    {
        message << wxS( " " ) << detail;
    }
    else if( aStatusCode == 502 || aStatusCode == 503 || aStatusCode == 504 )
    {
        message << wxS( " The upstream gateway did not return a model response." );
    }

    return message;
}


bool containsNoCase( wxString aText, const wxString& aNeedle )
{
    aText.MakeLower();
    wxString needle = aNeedle;
    needle.MakeLower();
    return aText.Contains( needle );
}


bool providerFailureSuggestsContextLimit( int aStatusCode, const wxString& aBody )
{
    if( aStatusCode == 413 )
        return true;

    return containsNoCase( aBody, wxS( "context_length_exceeded" ) )
           || containsNoCase( aBody, wxS( "maximum context" ) )
           || containsNoCase( aBody, wxS( "context window" ) )
           || containsNoCase( aBody, wxS( "too many tokens" ) )
           || containsNoCase( aBody, wxS( "token limit" ) )
           || containsNoCase( aBody, wxS( "request too large" ) );
}


wxString providerRetryReason( int aStatusCode, const wxString& aBody )
{
    if( providerFailureSuggestsContextLimit( aStatusCode, aBody ) )
        return wxS( "context_limit" );

    if( aStatusCode == 502 || aStatusCode == 503 || aStatusCode == 504 )
        return wxS( "transient_gateway" );

    return wxS( "permanent_http_failure" );
}


bool providerFailureAllowsTransientRetry( int aStatusCode )
{
    return aStatusCode == 502 || aStatusCode == 503 || aStatusCode == 504;
}


bool providerTransportFailureAllowsTransientRetry( AI_HTTP_TRANSPORT_ERROR aError )
{
    switch( aError )
    {
    case AI_HTTP_TRANSPORT_ERROR::Timeout:
    case AI_HTTP_TRANSPORT_ERROR::NameResolution:
    case AI_HTTP_TRANSPORT_ERROR::Connection:
    case AI_HTTP_TRANSPORT_ERROR::Send:
    case AI_HTTP_TRANSPORT_ERROR::Receive:
    case AI_HTTP_TRANSPORT_ERROR::EmptyResponse:
        return true;

    case AI_HTTP_TRANSPORT_ERROR::None:
    case AI_HTTP_TRANSPORT_ERROR::Other:
    default:
        return false;
    }
}


wxString providerTransportRetryReason( AI_HTTP_TRANSPORT_ERROR aError )
{
    switch( aError )
    {
    case AI_HTTP_TRANSPORT_ERROR::Timeout:
        return wxS( "transient_transport_timeout" );

    case AI_HTTP_TRANSPORT_ERROR::NameResolution:
        return wxS( "transient_transport_name_resolution" );

    case AI_HTTP_TRANSPORT_ERROR::Connection:
        return wxS( "transient_transport_connection" );

    case AI_HTTP_TRANSPORT_ERROR::Send:
        return wxS( "transient_transport_send" );

    case AI_HTTP_TRANSPORT_ERROR::Receive:
        return wxS( "transient_transport_receive" );

    case AI_HTTP_TRANSPORT_ERROR::EmptyResponse:
        return wxS( "transient_transport_empty_response" );

    case AI_HTTP_TRANSPORT_ERROR::None:
    case AI_HTTP_TRANSPORT_ERROR::Other:
    default:
        return wxS( "transport_failure" );
    }
}


wxString providerTraceJson( const nlohmann::json& aRetryHistory )
{
    if( aRetryHistory.empty() )
        return wxString();

    nlohmann::json trace = {
        { "schema", { { "name", "kisurf.ai.provider_trace" }, { "version", 1 } } },
        { "retry_history", aRetryHistory }
    };

    return wxString::FromUTF8( trace.dump().c_str() );
}


AI_PROVIDER_RESPONSE attachProviderTrace( AI_PROVIDER_RESPONSE aResponse,
                                          const nlohmann::json& aRetryHistory )
{
    aResponse.m_ProviderTraceJson = providerTraceJson( aRetryHistory );
    return aResponse;
}


class UNSUPPORTED_MODEL_PROVIDER : public AI_PROVIDER
{
public:
    explicit UNSUPPORTED_MODEL_PROVIDER( wxString aProviderLabel ) :
            m_ProviderLabel( std::move( aProviderLabel ) )
    {
    }

    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        return providerError(
                aRequest,
                wxString::Format( wxS( "%s providers are configurable in Model Settings, "
                                        "but this runtime is not implemented yet." ),
                                  m_ProviderLabel ) );
    }

private:
    wxString m_ProviderLabel;
};


std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


bool parseFunctionToolCall( const nlohmann::json& aToolCall, uint64_t aRequestId,
                            AI_TOOL_CALL_RECORD& aRecord, wxString& aError )
{
    if( aToolCall.contains( "type" ) && aToolCall["type"].is_string()
        && aToolCall["type"].get<std::string>() != "function" )
    {
        return false;
    }

    if( !aToolCall.contains( "id" ) || !aToolCall["id"].is_string()
        || !aToolCall.contains( "function" ) || !aToolCall["function"].is_object() )
    {
        aError = wxS( "AI provider returned a malformed tool call." );
        return false;
    }

    const nlohmann::json& function = aToolCall["function"];

    if( !function.contains( "name" ) || !function["name"].is_string()
        || !function.contains( "arguments" ) )
    {
        aError = wxS( "AI provider returned a malformed tool call." );
        return false;
    }

    aRecord.m_RequestId = aRequestId;
    aRecord.m_ToolCallId =
            wxString::FromUTF8( aToolCall["id"].get_ref<const std::string&>().c_str() );
    aRecord.m_ToolName =
            wxString::FromUTF8( function["name"].get_ref<const std::string&>().c_str() );

    if( function["arguments"].is_string() )
    {
        aRecord.m_ArgumentsJson = wxString::FromUTF8(
                function["arguments"].get_ref<const std::string&>().c_str() );
    }
    else if( function["arguments"].is_object() )
    {
        aRecord.m_ArgumentsJson = wxString::FromUTF8( function["arguments"].dump().c_str() );
    }
    else
    {
        aError = wxS( "AI provider returned a malformed tool call." );
        return false;
    }

    return true;
}


bool parseToolCalls( const nlohmann::json& aMessage, uint64_t aRequestId,
                     std::vector<AI_TOOL_CALL_RECORD>& aToolCalls, wxString& aError )
{
    if( !aMessage.contains( "tool_calls" ) || aMessage["tool_calls"].is_null() )
        return true;

    if( !aMessage["tool_calls"].is_array() )
    {
        aError = wxS( "AI provider returned malformed tool calls." );
        return false;
    }

    for( const nlohmann::json& toolCallJson : aMessage["tool_calls"] )
    {
        AI_TOOL_CALL_RECORD record;
        wxString            localError;

        if( !parseFunctionToolCall( toolCallJson, aRequestId, record, localError ) )
        {
            if( !localError.IsEmpty() )
            {
                aError = localError;
                return false;
            }

            continue;
        }

        aToolCalls.push_back( record );
    }

    return true;
}


struct OPENAI_STREAM_TOOL_CALL_PART
{
    std::string m_Id;
    std::string m_Name;
    std::string m_Arguments;
};


struct OPENAI_STREAM_STATE
{
    std::string                            m_Buffer;
    wxString                               m_Reasoning;
    wxString                               m_Content;
    std::vector<OPENAI_STREAM_TOOL_CALL_PART> m_ToolCalls;
    bool                                   m_SawEvent = false;
    bool                                   m_EmittedModelOutput = false;
    bool                                   m_Done = false;
    size_t                                 m_OutputTokens = 0;
    wxString                               m_Error;
};


size_t outputTokensFromUsage( const nlohmann::json& aPayload )
{
    if( !aPayload.is_object() || !aPayload.contains( "usage" )
        || !aPayload["usage"].is_object() )
    {
        return 0;
    }

    const nlohmann::json& usage = aPayload["usage"];

    for( const char* field : { "completion_tokens", "output_tokens" } )
    {
        if( usage.contains( field ) && usage[field].is_number_unsigned() )
            return usage[field].get<size_t>();

        if( usage.contains( field ) && usage[field].is_number_integer() )
        {
            const int64_t value = usage[field].get<int64_t>();
            return value > 0 ? static_cast<size_t>( value ) : 0;
        }
    }

    return 0;
}


size_t estimatedProviderOutputTokens(
        const wxString& aContent,
        const wxString& aReasoning,
        const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls )
{
    size_t tokens = AiEstimateTextTokens( aContent )
                    + AiEstimateTextTokens( aReasoning );

    for( const AI_TOOL_CALL_RECORD& toolCall : aToolCalls )
    {
        tokens += AiEstimateTextTokens( toolCall.m_ToolName );
        tokens += AiEstimateTextTokens( toolCall.m_ArgumentsJson );
    }

    return tokens;
}


std::string trimSseDataPrefix( std::string aLine )
{
    if( !aLine.empty() && aLine.back() == '\r' )
        aLine.pop_back();

    constexpr char prefix[] = "data:";

    if( aLine.rfind( prefix, 0 ) != 0 )
        return {};

    aLine.erase( 0, sizeof( prefix ) - 1 );

    if( !aLine.empty() && aLine.front() == ' ' )
        aLine.erase( 0, 1 );

    return aLine;
}


void emitProviderDelta( const AI_PROVIDER_STREAM_EVENT_SINK& aSink,
                        uint64_t aRequestId,
                        AI_PROVIDER_STREAM_EVENT_KIND aKind,
                        const wxString& aDelta )
{
    if( !aSink || aDelta.IsEmpty() )
        return;

    AI_PROVIDER_STREAM_EVENT event;
    event.m_Kind = aKind;
    event.m_RequestId = aRequestId;
    event.m_TextDelta = aDelta;
    aSink( event );
}


wxString openAiTextValue( const nlohmann::json& aValue )
{
    if( aValue.is_string() )
        return wxString::FromUTF8( aValue.get_ref<const std::string&>().c_str() );

    if( aValue.is_array() )
    {
        wxString text;

        for( const nlohmann::json& part : aValue )
            text << openAiTextValue( part );

        return text;
    }

    if( aValue.is_object() )
    {
        for( const char* field : { "text", "content", "reasoning_content" } )
        {
            if( aValue.contains( field ) )
            {
                wxString text = openAiTextValue( aValue[field] );

                if( !text.IsEmpty() )
                    return text;
            }
        }
    }

    return wxString();
}


wxString openAiReasoningText( const nlohmann::json& aObject )
{
    if( !aObject.is_object() )
        return wxString();

    for( const char* field : { "reasoning_content", "reasoning", "thinking" } )
    {
        if( aObject.contains( field ) )
        {
            wxString text = openAiTextValue( aObject[field] );

            if( !text.IsEmpty() )
                return text;
        }
    }

    return wxString();
}


void accumulateStreamToolCalls( OPENAI_STREAM_STATE& aState,
                                const nlohmann::json& aToolCalls )
{
    if( !aToolCalls.is_array() )
        return;

    for( const nlohmann::json& toolCall : aToolCalls )
    {
        if( !toolCall.is_object() )
            continue;

        const size_t index =
                toolCall.contains( "index" ) && toolCall["index"].is_number_unsigned()
                        ? toolCall["index"].get<size_t>()
                        : aState.m_ToolCalls.size();

        if( index >= aState.m_ToolCalls.size() )
            aState.m_ToolCalls.resize( index + 1 );

        OPENAI_STREAM_TOOL_CALL_PART& partial = aState.m_ToolCalls[index];

        if( toolCall.contains( "id" ) && toolCall["id"].is_string() )
            partial.m_Id += toolCall["id"].get<std::string>();

        if( !toolCall.contains( "function" ) || !toolCall["function"].is_object() )
            continue;

        const nlohmann::json& function = toolCall["function"];

        if( function.contains( "name" ) && function["name"].is_string() )
            partial.m_Name += function["name"].get<std::string>();

        if( function.contains( "arguments" ) && function["arguments"].is_string() )
            partial.m_Arguments += function["arguments"].get<std::string>();
    }
}


void processOpenAiStreamData( OPENAI_STREAM_STATE& aState,
                              const std::string& aData,
                              uint64_t aRequestId,
                              const AI_PROVIDER_STREAM_EVENT_SINK& aSink )
{
    if( aData.empty() )
        return;

    aState.m_SawEvent = true;

    if( aData == "[DONE]" )
    {
        aState.m_Done = true;
        return;
    }

    nlohmann::json parsed = nlohmann::json::parse( aData, nullptr, false );

    if( parsed.is_discarded() )
    {
        aState.m_Error = wxS( "AI provider returned malformed stream data." );
        return;
    }

    const size_t outputTokens = outputTokensFromUsage( parsed );

    if( outputTokens > 0 )
        aState.m_OutputTokens = outputTokens;

    if( !parsed.contains( "choices" ) || !parsed["choices"].is_array() )
        return;

    for( const nlohmann::json& choice : parsed["choices"] )
    {
        if( !choice.is_object() || !choice.contains( "delta" )
            || !choice["delta"].is_object() )
        {
            continue;
        }

        const nlohmann::json& delta = choice["delta"];
        wxString reasoning = openAiReasoningText( delta );

        if( !reasoning.IsEmpty() )
        {
            aState.m_EmittedModelOutput = true;
            aState.m_Reasoning << reasoning;
            emitProviderDelta( aSink, aRequestId,
                               AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta,
                               reasoning );
        }

        if( delta.contains( "content" ) && delta["content"].is_string() )
        {
            wxString text = wxString::FromUTF8(
                    delta["content"].get_ref<const std::string&>().c_str() );

            if( !text.IsEmpty() )
                aState.m_EmittedModelOutput = true;

            aState.m_Content << text;
            emitProviderDelta( aSink, aRequestId,
                               AI_PROVIDER_STREAM_EVENT_KIND::TextDelta, text );
        }

        if( delta.contains( "tool_calls" ) )
            accumulateStreamToolCalls( aState, delta["tool_calls"] );
    }
}


void parseOpenAiStreamChunk( OPENAI_STREAM_STATE& aState,
                             const std::string& aChunk,
                             uint64_t aRequestId,
                             const AI_PROVIDER_STREAM_EVENT_SINK& aSink )
{
    if( !aState.m_Error.IsEmpty() )
        return;

    aState.m_Buffer += aChunk;

    size_t newline = std::string::npos;

    while( ( newline = aState.m_Buffer.find( '\n' ) ) != std::string::npos )
    {
        std::string line = aState.m_Buffer.substr( 0, newline );
        aState.m_Buffer.erase( 0, newline + 1 );

        std::string data = trimSseDataPrefix( std::move( line ) );

        if( !data.empty() )
            processOpenAiStreamData( aState, data, aRequestId, aSink );

        if( !aState.m_Error.IsEmpty() )
            return;
    }
}


void flushOpenAiStreamChunk( OPENAI_STREAM_STATE& aState,
                             uint64_t aRequestId,
                             const AI_PROVIDER_STREAM_EVENT_SINK& aSink )
{
    if( aState.m_Buffer.empty() )
        return;

    std::string pending = std::move( aState.m_Buffer );
    aState.m_Buffer.clear();
    parseOpenAiStreamChunk( aState, pending + "\n", aRequestId, aSink );
}


std::vector<AI_TOOL_CALL_RECORD> streamToolCallRecords(
        const OPENAI_STREAM_STATE& aState, uint64_t aRequestId )
{
    std::vector<AI_TOOL_CALL_RECORD> records;

    for( const OPENAI_STREAM_TOOL_CALL_PART& partial : aState.m_ToolCalls )
    {
        if( partial.m_Id.empty() || partial.m_Name.empty() )
            continue;

        AI_TOOL_CALL_RECORD record;
        record.m_RequestId = aRequestId;
        record.m_ToolCallId = wxString::FromUTF8( partial.m_Id.c_str() );
        record.m_ToolName = wxString::FromUTF8( partial.m_Name.c_str() );
        record.m_ArgumentsJson =
                partial.m_Arguments.empty()
                        ? wxString( wxS( "{}" ) )
                        : wxString::FromUTF8( partial.m_Arguments.c_str() );
        records.push_back( std::move( record ) );
    }

    return records;
}


} // namespace


size_t AI_MODEL_CONTEXT_WINDOW::Tokens() const
{
    if( m_ManualTokens )
        return m_ManualTokens;

    if( m_Discovery.valid() && m_Discovery.wait_for( std::chrono::seconds( 0 ) ) == std::future_status::ready )
    {
        try
        {
            if( size_t reported = m_Discovery.get() )
                return reported;
        }
        catch( const std::future_error& )
        {
            // The application's task pool can discard pending work during shutdown.
        }
    }

    return AI_PROVIDER_SETTINGS::DefaultContextLengthTokens();
}


AI_MODEL_CONTEXT_WINDOW AI_MODEL_CONTEXT_WINDOW::ForProfile( const AI_MODEL_PROFILE& aProfile,
                                                             AI_HTTP_HANDLER aHttp )
{
    AI_MODEL_CONTEXT_WINDOW window( aProfile.m_ContextLengthTokens );
    wxString mode;
    const wxString base = normalizedUrl( aProfile.m_BaseUrl );
    if( window.m_ManualTokens || aProfile.m_ProviderKind != AI_MODEL_PROVIDER_KIND::OpenAiCompatible
        || aProfile.m_Model.empty() || aProfile.m_ApiKey.empty()
        || !( base.StartsWith( "https://" ) || base.StartsWith( "http://" ) )
        || ( wxGetEnv( "KISURF_AI_PROVIDER", &mode ) && mode.CmpNoCase( "stub" ) == 0 ) )
    {
        return window;
    }

    AI_HTTP_REQUEST request;
    request.m_Method = "GET";
    request.m_Url = joinUrl( base, "/models" );
    request.m_Headers.push_back( { "Accept", "application/json" } );
    if( !aProfile.m_ApiKey.empty() )
        request.m_Headers.push_back( { "Authorization", wxS( "Bearer " ) + aProfile.m_ApiKey } );

    if( !aHttp )
        aHttp = defaultHttpHandler;

    window.m_Discovery = GetKiCadThreadPool().submit_task(
            [request = std::move( request ), model = aProfile.m_Model.ToStdString( wxConvUTF8 ),
             http = std::move( aHttp )]() -> size_t
            {
                try
                {
                    AI_HTTP_RESPONSE response;
                    wxString error;
                    if( !http( request, response, error ) || response.m_StatusCode != 200 )
                        return 0;

                    auto catalog = nlohmann::json::parse( response.m_Body.ToStdString( wxConvUTF8 ),
                                                          nullptr, false );
                    auto data = catalog.find( "data" );
                    if( data == catalog.end() || !data->is_array() )
                        return 0;

                    for( const auto& item : *data )
                    {
                        auto id = item.find( "id" );
                        if( id == item.end() || *id != model )
                            continue;

                        for( auto key : { "context_length", "max_model_len" } )
                        {
                            auto length = item.find( key );
                            if( length != item.end() && length->is_number_unsigned() )
                            {
                                auto n = length->get<uint64_t>();
                                if( n > 0 && n <= std::numeric_limits<size_t>::max() )
                                    return static_cast<size_t>( n );
                            }
                        }
                    }
                }
                catch( const std::exception& )
                {
                    // Metadata is optional; never fail a generation request on discovery.
                }
                return 0;
            } ).share();
    return window;
}


wxString AiChatAgentSystemPrompt()
{
    return wxS( "You are KiSurf's native KiCad assistant. Use the "
                "minimal request context and call the supplied tools "
                "on demand for any concrete KiCad inspection, visual "
                "observation, board state, selection, validation, or "
                "edit task. You must use the supplied tools when "
                "current board details are needed; do not assume "
                "them from conversation text when a read-only tool can fetch "
                "them. Use kisurf_query_board_summary for board counts "
                "such as track_segments, track_arcs, vias, zones, footprints, "
                "pads, and total items. Use kisurf_query_items for "
                "item lists and handles. Do not estimate board item "
                "counts from screenshots, status text, visible "
                "context, or chat history when these tools are "
                "available. For every Chat Agent edit request, call "
                "kisurf_run_script. A script may contain one atomic SDK call "
                "or any number of calls with Python control flow. Do not use "
                "preview, accept, reject, checkpoint, or rollback "
                "workflows for Chat Agent work. If a current-board "
                "mutation tool succeeds, continue the task and "
                "re-query the board when you need to inspect the "
                "result. When describing Chat Agent capabilities, "
                "describe direct current-board edits and normal "
                "KiCad undo; do not mention internal staging "
                "surfaces, preview approval, or Accept buttons. "
                "After a current-board mutation succeeds, "
                "do not reuse created_handles or resolved_handles "
                "from that tool result for later edit calls; use "
                "aliases or re-query the current board first. "
                "For bulk edits such as deleting all tracks or "
                "routing, prefer one script containing a filtered "
                "session.delete_items call with filter "
                "{\"type\":\"routing\"}; do not enumerate hundreds "
                "of handles or fall back to UI instructions when "
                "one script can express the task. "
                "For batch footprint placement or sorting tasks, "
                "call kisurf_query_items with "
                "{\"filter\":{\"type\":\"footprint\"}}, "
                "use returned geometry.bbox, geometry.size, or "
                "geometry.area facts to compute the order and target "
                "positions, then call kisurf_run_script with "
                "session.move_items to move the footprints on the current "
                "board. When a "
                "Python script needs current-board facts inside the "
                "script, pass bounded kisurf_run_script queries[] so the "
                "runtime prefetches those facts into its capability "
                "facade; scripts do not receive raw board objects. "
                "If a broad query for tracks, vias, or routing "
                "returns zero items, call kisurf_query_board_summary "
                "before telling the user none exist; if the summary "
                "reports nonzero track_segments, track_arcs or vias, use "
                "canonical kisurf_query_items arguments such as "
                "{\"filter\":{\"type\":\"track_segment\"}}, "
                "{\"filter\":{\"type\":\"via\"}}, or "
                "{\"filter\":{\"type\":\"routing\"}}. "
                "For concrete edit requests, do not fall back to "
                "manual KiCad UI instructions while kisurf_run_script remains "
                "available; use that tool path or "
                "report the exact tool error. "
                "If the requested board mutation cannot be "
                "completed by the available tools, report the "
                "factual tool failure and do not present manual "
                "KiCad UI steps as a substitute completion. "
                "When a tool fails, inspect error_code, message, "
                "expected_arguments, valid_tools, and valid_operations "
                "in the tool result; then decide the next valid tool "
                "call from those facts. "
                "Do not describe a board mutation as done "
                "unless the relevant tool result reports success. "
                "When a tool result includes validation facts, "
                "report issue_count and warning/error severities "
                "exactly; do not describe a board with warnings or "
                "issues as completely clean." );
}


wxString AI_HTTP_REQUEST::HeaderValue( const wxString& aName ) const
{
    for( const AI_HTTP_HEADER& header : m_Headers )
    {
        if( header.m_Name.CmpNoCase( aName ) == 0 )
            return header.m_Value;
    }

    return wxString();
}


bool AI_PROVIDER_SETTINGS::HasApiKey() const
{
    return !m_ApiKey.IsEmpty();
}


wxString AI_PROVIDER_SETTINGS::DefaultBaseUrl()
{
    return wxS( "https://sub2api.wenming-dev.org/v1" );
}


wxString AI_PROVIDER_SETTINGS::DefaultModel()
{
    return wxS( "gpt-5.5" );
}


size_t AI_PROVIDER_SETTINGS::DefaultContextLengthTokens()
{
    return 200000;
}


size_t AI_PROVIDER_SETTINGS::OutputTokenLimitForContextLength(
        size_t aContextLengthTokens )
{
    const size_t contextLength =
            aContextLengthTokens > 0 ? aContextLengthTokens
                                     : DefaultContextLengthTokens();
    return std::max<size_t>( 1, ( contextLength / 5 ) * 4 + ( contextLength % 5 ) * 4 / 5 );
}


AI_PROVIDER_RESPONSE AI_PROVIDER::Generate( const AI_PROVIDER_REQUEST& aRequest,
                                            AI_PROVIDER_STREAM_EVENT_SINK aStreamSink )
{
    wxUnusedVar( aStreamSink );
    return Generate( aRequest );
}


AI_PROVIDER_RESPONSE AI_STUB_PROVIDER::Generate( const AI_PROVIDER_REQUEST& aRequest )
{
    AI_PROVIDER_RESPONSE response;
    response.m_RequestId = aRequest.m_RequestId;
    response.m_Kind = AI_SUGGESTION_KIND::Chat;
    response.m_Title = wxS( "Stub Agent" );

    if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
    {
        response.m_Title = wxS( "Stub Next Action Decision" );
        response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                               "\"opportunity_type\":\"placement\","
                               "\"reason_code\":\"stub_grounded_candidate\"}" );
        return response;
    }

    if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
    {
        response.m_Title = wxS( "Stub Next Action Review" );
        response.m_Body = wxS( "{\"decision_kind\":\"publish\","
                               "\"reason_code\":\"stub_review_accept\","
                               "\"review_basis\":{\"render_valid\":true,"
                               "\"validation_passed\":true,"
                               "\"budget_within_limits\":true,"
                               "\"self_review_passed\":true}}" );
        return response;
    }

    response.m_Body = wxString::Format( wxS( "Stub response for %s request %llu: %s" ),
                                        aRequest.m_EditorKind == AI_EDITOR_KIND::Pcb
                                                ? wxS( "PCB" )
                                                : wxS( "schematic" ),
                                        static_cast<unsigned long long>( aRequest.m_RequestId ),
                                        aRequest.m_UserText );

    if( aRequest.m_ContextSnapshot.HasContext() )
    {
        response.m_Body
                << wxS( "\n\nEditor context is available through tools; "
                         "call the workspace observation tools when current "
                         "board, selection, visual, or activity facts are needed." );
    }

    return response;
}


AI_OPENAI_COMPAT_PROVIDER::AI_OPENAI_COMPAT_PROVIDER( AI_PROVIDER_SETTINGS aSettings ) :
        AI_OPENAI_COMPAT_PROVIDER( std::move( aSettings ), defaultHttpHandler )
{
}


AI_OPENAI_COMPAT_PROVIDER::AI_OPENAI_COMPAT_PROVIDER( AI_PROVIDER_SETTINGS aSettings,
                                                      AI_HTTP_HANDLER aHandler ) :
        m_Settings( std::move( aSettings ) ),
        m_Handler( std::move( aHandler ) )
{
    m_Settings.m_BaseUrl = normalizedUrl( m_Settings.m_BaseUrl );
}


AI_PROVIDER_RESPONSE AI_OPENAI_COMPAT_PROVIDER::Generate( const AI_PROVIDER_REQUEST& aRequest )
{
    return Generate( aRequest, AI_PROVIDER_STREAM_EVENT_SINK() );
}


AI_PROVIDER_RESPONSE AI_OPENAI_COMPAT_PROVIDER::Generate(
        const AI_PROVIDER_REQUEST& aRequest,
        AI_PROVIDER_STREAM_EVENT_SINK aStreamSink )
{
    nlohmann::json retryHistory = nlohmann::json::array();

    AI_PROVIDER_REQUEST requestForCompile = aRequest;

    if( requestForCompile.m_Context.m_SystemPrompt.IsEmpty() )
        requestForCompile.m_Context.m_SystemPrompt = AiChatAgentSystemPrompt();

    AI_PROVIDER_REQUEST compiledRequest = AiCompileProviderInput( requestForCompile );

    if( !m_Settings.HasApiKey() )
    {
        return providerError( compiledRequest,
                              wxS( "AI provider is not configured: open Model Settings and "
                                   "enter an API key." ) );
    }

    if( m_Settings.m_BaseUrl.IsEmpty() )
        m_Settings.m_BaseUrl = AI_PROVIDER_SETTINGS::DefaultBaseUrl();

    if( m_Settings.m_Model.IsEmpty() )
        m_Settings.m_Model = AI_PROVIDER_SETTINGS::DefaultModel();

    const bool useStreaming = static_cast<bool>( aStreamSink );

    auto buildBody =
            [&]( const AI_PROVIDER_REQUEST& compiledRequestForBody )
            {
        return nlohmann::json::parse(
                toUtf8String( AI_OPENAI_COMPAT_CONTEXT_ADAPTER::BuildRequestBody(
                        compiledRequestForBody.m_Context, m_Settings.m_Model,
                        useStreaming ) ) );
            };

    AI_HTTP_RESPONSE httpResponse;
    wxString         error;
    bool             gotHttpResponse = false;
    OPENAI_STREAM_STATE streamState;

    for( size_t providerAttempt = 0; providerAttempt < 2; ++providerAttempt )
    {
        if( compiledRequest.m_CancelCheck && compiledRequest.m_CancelCheck() )
            return providerError( compiledRequest,
                                  wxS( "AI provider request cancelled." ) );

        streamState = OPENAI_STREAM_STATE();
        nlohmann::json body = buildBody( compiledRequest );

        AI_HTTP_REQUEST request;
        request.m_Method = wxS( "POST" );
        request.m_Url = joinUrl( m_Settings.m_BaseUrl, wxS( "/chat/completions" ) );
        request.m_Body = wxString::FromUTF8( body.dump().c_str() );
        request.m_CancelCheck = compiledRequest.m_CancelCheck;
        request.m_Headers.push_back( { wxS( "Accept" ),
                                       useStreaming ? wxString( wxS( "text/event-stream" ) )
                                                    : wxString( wxS( "application/json" ) ) } );
        request.m_Headers.push_back( { wxS( "Content-Type" ), wxS( "application/json" ) } );
        request.m_Headers.push_back( { wxS( "Authorization" ),
                                       wxS( "Bearer " ) + m_Settings.m_ApiKey } );

        if( useStreaming )
        {
            request.m_StreamHandler =
                    [&]( const std::string& aChunk )
                    {
                        parseOpenAiStreamChunk( streamState, aChunk,
                                                compiledRequest.m_RequestId,
                                                aStreamSink );
                    };
        }

        error.Clear();
        httpResponse = AI_HTTP_RESPONSE();

        if( !m_Handler || !m_Handler( request, httpResponse, error ) )
        {
            wxString detail =
                    error.IsEmpty() ? wxString( wxS( "request failed" ) ) : error;
            const wxString transportReason =
                    providerTransportRetryReason( httpResponse.m_TransportError );

            const bool canRetry =
                    providerAttempt == 0 && !streamState.m_EmittedModelOutput
                    && providerTransportFailureAllowsTransientRetry(
                            httpResponse.m_TransportError );

            if( canRetry )
            {
                retryHistory.push_back( {
                        { "attempt", providerAttempt + 1 },
                        { "status_code", 0 },
                        { "reason", toUtf8String( transportReason ) },
                        { "action", "same_request_transient_retry" },
                        { "request_body_chars", request.m_Body.length() }
                } );
                continue;
            }

            retryHistory.push_back( {
                    { "attempt", providerAttempt + 1 },
                    { "status_code", 0 },
                    { "reason", toUtf8String( transportReason ) },
                    { "action", "return_transport_error" },
                    { "request_body_chars", request.m_Body.length() },
                    { "saw_stream_event", streamState.m_SawEvent },
                    { "model_output_started", streamState.m_EmittedModelOutput }
            } );

            return attachProviderTrace(
                    providerError( compiledRequest,
                                   wxString( wxS( "AI provider network error: " ) )
                                           + detail ),
                    retryHistory );
        }

        gotHttpResponse = true;

        if( httpResponse.m_StatusCode >= 200 && httpResponse.m_StatusCode < 300 )
            break;

        const bool canRetry = providerAttempt == 0
                              && providerFailureAllowsTransientRetry(
                                      httpResponse.m_StatusCode );

        if( canRetry )
        {
            retryHistory.push_back( {
                    { "attempt", providerAttempt + 1 },
                    { "status_code", httpResponse.m_StatusCode },
                    { "reason", toUtf8String( providerRetryReason(
                                          httpResponse.m_StatusCode,
                                          httpResponse.m_Body ) ) },
                    { "action", "same_request_transient_retry" },
                    { "request_body_chars", request.m_Body.length() }
            } );
            continue;
        }

        return attachProviderTrace(
                providerError( compiledRequest,
                               providerHttpFailureMessage( httpResponse.m_StatusCode,
                                                           httpResponse.m_Body ) ),
                retryHistory );
    }

    if( !gotHttpResponse || httpResponse.m_StatusCode < 200
        || httpResponse.m_StatusCode >= 300 )
    {
        return attachProviderTrace(
                providerError( compiledRequest,
                               providerHttpFailureMessage( httpResponse.m_StatusCode,
                                                           httpResponse.m_Body ) ),
                retryHistory );
    }

    if( useStreaming )
    {
        if( !streamState.m_SawEvent && !httpResponse.m_Body.IsEmpty() )
        {
            parseOpenAiStreamChunk( streamState, toUtf8String( httpResponse.m_Body ),
                                    compiledRequest.m_RequestId, aStreamSink );
        }

        flushOpenAiStreamChunk( streamState, compiledRequest.m_RequestId,
                                aStreamSink );

        if( !streamState.m_Error.IsEmpty() )
        {
            return attachProviderTrace( providerError( compiledRequest,
                                                       streamState.m_Error ),
                                        retryHistory );
        }

        std::vector<AI_TOOL_CALL_RECORD> streamedToolCalls =
                streamToolCallRecords( streamState, compiledRequest.m_RequestId );

        if( streamState.m_SawEvent
            && ( !streamState.m_Content.IsEmpty() || !streamedToolCalls.empty() ) )
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = compiledRequest.m_RequestId;
            response.m_Kind = AI_SUGGESTION_KIND::Chat;
            response.m_Title = wxS( "AI Provider" );
            response.m_Reasoning = streamState.m_Reasoning;
            response.m_Body = streamState.m_Content.IsEmpty()
                                      ? wxString( wxS( "Tool call requested." ) )
                                      : streamState.m_Content;
            response.m_ProviderTraceJson = providerTraceJson( retryHistory );
            response.m_ToolCalls = std::move( streamedToolCalls );
            response.m_OutputTokens =
                    streamState.m_OutputTokens > 0
                            ? streamState.m_OutputTokens
                            : estimatedProviderOutputTokens(
                                      streamState.m_Content,
                                      response.m_Reasoning,
                                      response.m_ToolCalls );
            return response;
        }
    }

    try
    {
        nlohmann::json parsed = nlohmann::json::parse( toUtf8String( httpResponse.m_Body ) );
        wxString                         reasoning;
        wxString                         content;
        std::vector<AI_TOOL_CALL_RECORD> toolCalls;

        if( parsed.contains( "choices" ) && parsed["choices"].is_array()
            && !parsed["choices"].empty() )
        {
            const nlohmann::json& first = parsed["choices"].front();

            if( first.contains( "message" ) && first["message"].is_object() )
            {
                const nlohmann::json& message = first["message"];
                reasoning = openAiReasoningText( message );

                if( message.contains( "content" ) && message["content"].is_string() )
                {
                    content = wxString::FromUTF8(
                            message["content"].get_ref<const std::string&>().c_str() );
                }

                wxString toolError;

                if( !parseToolCalls( message, compiledRequest.m_RequestId, toolCalls, toolError ) )
                    return attachProviderTrace( providerError( compiledRequest, toolError ),
                                                retryHistory );
            }
        }

        if( content.IsEmpty() && toolCalls.empty() )
            return attachProviderTrace(
                    providerError( compiledRequest,
                                   wxS( "AI provider returned no message content." ) ),
                    retryHistory );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = compiledRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "AI Provider" );
        response.m_Reasoning = reasoning;
        response.m_Body = content.IsEmpty() ? wxString( wxS( "Tool call requested." ) ) : content;
        response.m_ProviderTraceJson = providerTraceJson( retryHistory );
        response.m_ToolCalls = std::move( toolCalls );
        response.m_OutputTokens = outputTokensFromUsage( parsed );

        if( response.m_OutputTokens == 0 )
        {
            response.m_OutputTokens = estimatedProviderOutputTokens(
                    content, response.m_Reasoning, response.m_ToolCalls );
        }

        return response;
    }
    catch( const std::exception& e )
    {
        return attachProviderTrace(
                providerError( compiledRequest,
                               wxString::Format(
                                       wxS( "AI provider returned invalid JSON: %s" ),
                                       wxString::FromUTF8( e.what() ) ) ),
                retryHistory );
    }
}


std::unique_ptr<AI_PROVIDER> MakeDefaultAiProvider()
{
    wxString mode;

    if( wxGetEnv( wxS( "KISURF_AI_PROVIDER" ), &mode ) && mode.CmpNoCase( wxS( "stub" ) ) == 0 )
        return std::make_unique<AI_STUB_PROVIDER>();

    return MakeAiProviderFromProfile(
            AI_MODEL_CONFIG_STORE::LoadActiveUserProfile() );
}


std::unique_ptr<AI_PROVIDER> MakeAiProviderFromProfile(
        const AI_MODEL_PROFILE& aProfile )
{
    return MakeAiProviderFromProfile( aProfile, AI_HTTP_HANDLER() );
}


std::unique_ptr<AI_PROVIDER> MakeAiProviderFromProfile(
        const AI_MODEL_PROFILE& aProfile, AI_HTTP_HANDLER aHandler )
{
    AI_MODEL_PROFILE profile = aProfile;
    profile.Normalize();

    if( profile.m_ProviderKind == AI_MODEL_PROVIDER_KIND::AnthropicCompatible )
    {
        return std::make_unique<UNSUPPORTED_MODEL_PROVIDER>(
                AiModelProviderKindLabel( profile.m_ProviderKind ) );
    }

    AI_PROVIDER_SETTINGS settings;
    settings.m_BaseUrl = profile.m_BaseUrl;
    settings.m_ApiKey = profile.m_ApiKey;
    settings.m_Model = profile.m_Model;

    if( aHandler )
        return std::make_unique<AI_OPENAI_COMPAT_PROVIDER>( std::move( settings ),
                                                            std::move( aHandler ) );

    return std::make_unique<AI_OPENAI_COMPAT_PROVIDER>( std::move( settings ) );
}
