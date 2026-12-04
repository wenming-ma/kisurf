#include <kisurf/ai/ai_tool_result_materializer.h>

#include <kisurf/ai/ai_artifact_store.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <json_common.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>
#include <wx/datetime.h>
#include <wx/ffile.h>


namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


struct JSON_PREVIEW_POLICY
{
    size_t m_MaxDepth;
    size_t m_MaxObjectFields;
    size_t m_MaxArrayItems;
    size_t m_MaxStringBytes;
};


bool isUtf8ContinuationByte( unsigned char aByte )
{
    return ( aByte & 0xC0 ) == 0x80;
}


size_t utf8PrefixBoundary( const std::string& aText, size_t aLimit )
{
    size_t end = std::min( aLimit, aText.size() );

    while( end > 0 && end < aText.size() && isUtf8ContinuationByte( static_cast<unsigned char>( aText[end] ) ) )
    {
        --end;
    }

    return end;
}


size_t utf8SuffixBoundary( const std::string& aText, size_t aStart )
{
    size_t start = std::min( aStart, aText.size() );

    while( start < aText.size() && isUtf8ContinuationByte( static_cast<unsigned char>( aText[start] ) ) )
    {
        ++start;
    }

    return start;
}


std::string truncateUtf8Middle( const std::string& aText, size_t aMaxBytes )
{
    if( aText.size() <= aMaxBytes )
        return aText;

    if( aMaxBytes < 96 )
        return aText.substr( 0, utf8PrefixBoundary( aText, aMaxBytes ) );

    const size_t headTarget = ( aMaxBytes * 3 ) / 4;
    const size_t tailTarget = aMaxBytes - headTarget;
    const size_t headEnd = utf8PrefixBoundary( aText, headTarget );
    const size_t tailStart = utf8SuffixBoundary( aText, aText.size() - std::min( tailTarget, aText.size() ) );
    const size_t omitted = tailStart > headEnd ? tailStart - headEnd : 0;

    return aText.substr( 0, headEnd ) + "\n...[" + std::to_string( omitted ) + " UTF-8 bytes omitted]...\n"
           + aText.substr( tailStart );
}


nlohmann::json jsonContainerSummary( const nlohmann::json& aValue )
{
    if( aValue.is_array() )
    {
        return { { "_kisurf_preview",
                   { { "truncated", true }, { "type", "array" }, { "total_items", aValue.size() } } } };
    }

    return { { "_kisurf_preview",
               { { "truncated", true }, { "type", "object" }, { "total_fields", aValue.size() } } } };
}


nlohmann::json summarizeJson( const nlohmann::json& aValue, const JSON_PREVIEW_POLICY& aPolicy, size_t aDepth = 0 )
{
    if( aValue.is_string() )
    {
        return truncateUtf8Middle( aValue.get<std::string>(), aPolicy.m_MaxStringBytes );
    }

    if( !aValue.is_array() && !aValue.is_object() )
        return aValue;

    if( aDepth >= aPolicy.m_MaxDepth )
        return jsonContainerSummary( aValue );

    if( aValue.is_array() )
    {
        nlohmann::json preview = nlohmann::json::array();
        const size_t   included = std::min( aPolicy.m_MaxArrayItems, aValue.size() );

        for( size_t index = 0; index < included; ++index )
        {
            preview.push_back( summarizeJson( aValue[index], aPolicy, aDepth + 1 ) );
        }

        if( included < aValue.size() )
        {
            preview.push_back( { { "_kisurf_preview",
                                   { { "truncated", true },
                                     { "total_items", aValue.size() },
                                     { "returned_items", included },
                                     { "omitted_items", aValue.size() - included } } } } );
        }

        return preview;
    }

    nlohmann::json preview = nlohmann::json::object();
    size_t         included = 0;

    for( const auto& [key, value] : aValue.items() )
    {
        if( included >= aPolicy.m_MaxObjectFields )
            break;

        preview[key] = summarizeJson( value, aPolicy, aDepth + 1 );
        ++included;
    }

    if( included < aValue.size() )
    {
        preview["_kisurf_omitted_fields"] = { { "truncated", true },
                                              { "total_fields", aValue.size() },
                                              { "returned_fields", included },
                                              { "omitted_fields", aValue.size() - included } };
    }

    return preview;
}


wxString profileAgentKind( AI_AGENT_PROFILE_KIND aProfile )
{
    return aProfile == AI_AGENT_PROFILE_KIND::NextAction ? wxString( wxS( "next_action" ) ) : wxString( wxS( "chat" ) );
}


nlohmann::json parseJsonOrText( const wxString& aText )
{
    nlohmann::json parsed = nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( parsed.is_discarded() )
        return { { "text", toUtf8String( aText ) } };

    return parsed;
}


nlohmann::json resultDeliveryJson( const AI_TOOL_RESULT_MATERIALIZATION& aMaterialization,
                                   const AI_ARTIFACT_RECORD& aArtifact, size_t aMaxModelBytes )
{
    nlohmann::json artifact = { { "stored", aMaterialization.m_ArtifactStored },
                                { "uri", toUtf8String( aArtifact.m_Uri ) },
                                { "mime_type", "application/json" },
                                { "byte_size", aMaterialization.m_OriginalBytes },
                                { "sha256", toUtf8String( aArtifact.m_Hash ) } };

    if( aMaterialization.m_ArtifactStored )
    {
        artifact["read"] = { { "tool", "kisurf_read_artifact" },
                             { "arguments",
                               { { "uri", toUtf8String( aArtifact.m_Uri ) },
                                 { "offset_bytes", 0 },
                                 { "max_bytes", AI_ARTIFACT_READ_MAX_BYTES } } } };
    }
    else
    {
        artifact["error_code"] = aArtifact.m_Uri.IsEmpty() ? "artifact_store_unavailable" : "artifact_persist_failed";
        artifact["message"] = truncateUtf8Middle( toUtf8String( aMaterialization.m_ArchiveError ), 512 );
    }

    return { { "truncated", true },
             { "complete_result_available", aMaterialization.m_ArtifactStored },
             { "original_bytes", aMaterialization.m_OriginalBytes },
             { "model_visible_limit_bytes", aMaxModelBytes },
             { "artifact", std::move( artifact ) } };
}


nlohmann::json boundedEnvelopePreview( const nlohmann::json& aEnvelope, const nlohmann::json& aDelivery,
                                       const JSON_PREVIEW_POLICY& aPolicy )
{
    nlohmann::json       projected = summarizeJson( aEnvelope, aPolicy );
    const nlohmann::json payload =
            aEnvelope.is_object() && aEnvelope.contains( "payload" ) ? aEnvelope["payload"] : aEnvelope;

    if( !projected.is_object() )
        projected = nlohmann::json::object();

    projected["payload"] = { { "result_delivery", aDelivery }, { "preview", summarizeJson( payload, aPolicy ) } };

    if( aEnvelope.is_object() && aEnvelope.contains( "details" ) )
    {
        projected["details"] = summarizeJson( aEnvelope["details"], aPolicy );
    }

    return projected;
}


nlohmann::json minimalEnvelopePreview( const nlohmann::json& aEnvelope, const nlohmann::json& aDelivery )
{
    nlohmann::json                               projected = nlohmann::json::object();
    static constexpr std::array<const char*, 13> PRESERVED_FIELDS = {
        { "tool", "ok", "status", "effect", "execution_id", "attempt_id", "blocking_state", "error_code", "message",
          "state_changed", "board_changed", "diagnostics", "details" }
    };

    if( aEnvelope.is_object() )
    {
        for( const char* key : PRESERVED_FIELDS )
        {
            if( aEnvelope.contains( key ) )
            {
                projected[key] = summarizeJson( aEnvelope[key], JSON_PREVIEW_POLICY{ 2, 8, 4, 512 } );
            }
        }
    }

    projected["payload"] = {
        { "result_delivery", aDelivery },
        { "preview",
          { { "_kisurf_preview",
              { { "truncated", true },
                { "message", "The complete tool result is available through the artifact reader." } } } } }
    };
    return projected;
}


bool storeCanonicalToolResult( AI_ARTIFACT_STORE* aStore, const AI_PROVIDER_REQUEST& aRequest,
                               const AI_TOOL_CALL_RECORD& aToolCall, const wxString& aAgentKind,
                               AI_ARTIFACT_RECORD& aArtifact, wxString& aError )
{
    if( !aStore )
    {
        aError = wxS( "No artifact store is configured." );
        return false;
    }

    aArtifact = AI_ARTIFACT_RECORD();
    aArtifact.m_Kind = wxS( "tool_result" );
    aArtifact.m_ProjectId = aRequest.m_ContextSnapshot.m_ProjectId;
    aArtifact.m_DocumentId = aRequest.m_ContextSnapshot.m_DocumentId;
    aArtifact.m_AgentKind = aAgentKind;
    aArtifact.m_Source = aToolCall.m_ToolName;
    aArtifact.m_MimeType = wxS( "application/json" );
    aArtifact.m_RetentionClass = wxS( "conversation" );
    aArtifact.m_Summary = wxString::Format( wxS( "Complete result for %s" ), aToolCall.m_ToolName );
    aArtifact.m_MetadataJson =
            wxString::FromUTF8( nlohmann::json{ { "conversation_id", aRequest.m_ConversationId },
                                                { "request_id", aRequest.m_RequestId },
                                                { "tool_call_id", toUtf8String( aToolCall.m_ToolCallId ) },
                                                { "tool_name", toUtf8String( aToolCall.m_ToolName ) } }
                                        .dump()
                                        .c_str() );

    return aStore->StorePayload( aArtifact, aToolCall.m_ResultJson, aError );
}


AI_TOOL_EXECUTION_OUTPUT artifactReadFailure( const wxString& aErrorCode, const wxString& aMessage )
{
    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_Allowed = true;
    output.m_Succeeded = false;
    output.m_Status = wxS( "failed" );
    output.m_ErrorCode = aErrorCode;
    output.m_Message = aMessage;
    return output;
}


class AI_ARTIFACT_READ_TOOL : public AI_TOOL_BASE
{
public:
    explicit AI_ARTIFACT_READ_TOOL( std::function<AI_ARTIFACT_STORE*()> aStoreProvider ) :
            m_StoreProvider( std::move( aStoreProvider ) )
    {
    }

    wxString Name() const override { return wxS( "kisurf_read_artifact" ); }

    wxString Description() const override
    {
        return wxS( "Read one bounded UTF-8 byte range from a complete tool-result "
                    "artifact. Use the kisurf-artifact URI returned when another "
                    "tool result reports result_delivery.truncated=true. This tool "
                    "does not read arbitrary filesystem paths." );
    }

    wxString ParametersSchemaJson() const override
    {
        nlohmann::json schema = { { "type", "object" },
                                  { "properties",
                                    { { "uri",
                                        { { "type", "string" },
                                          { "pattern", "^kisurf-artifact://" },
                                          { "description", "Artifact URI returned by a KiSurf tool result." } } },
                                      { "offset_bytes",
                                        { { "type", "integer" },
                                          { "minimum", 0 },
                                          { "default", 0 },
                                          { "description", "UTF-8 byte offset at which to begin reading." } } },
                                      { "max_bytes",
                                        { { "type", "integer" },
                                          { "minimum", 1 },
                                          { "maximum", AI_ARTIFACT_READ_MAX_BYTES },
                                          { "default", AI_ARTIFACT_READ_MAX_BYTES },
                                          { "description", "Maximum UTF-8 bytes to return in this page." } } } } },
                                  { "required", nlohmann::json::array( { "uri" } ) },
                                  { "additionalProperties", false } };
        return wxString::FromUTF8( schema.dump().c_str() );
    }

    wxString ResultSchemaJson() const override
    {
        nlohmann::json payloadSchema = { { "type", "object" },
                                         { "properties",
                                           { { "artifact", { { "type", "object" } } },
                                             { "content", { { "type", "string" } } },
                                             { "range", { { "type", "object" } } } } } };
        return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
    }

    AI_TOOL_EFFECT_CLASS EffectClass() const override { return AI_TOOL_EFFECT_CLASS::ReadOnly; }

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json&            aArguments ) override
    {
        AI_ARTIFACT_STORE* store = m_StoreProvider ? m_StoreProvider() : nullptr;

        if( !store )
        {
            return artifactReadFailure( wxS( "artifact_store_unavailable" ),
                                        wxS( "No artifact store is configured." ) );
        }

        const wxString uri = wxString::FromUTF8( aArguments.value( "uri", std::string() ).c_str() );

        if( !uri.StartsWith( wxS( "kisurf-artifact://" ) ) )
        {
            return artifactReadFailure( wxS( "invalid_artifact_uri" ), wxS( "uri must be a kisurf-artifact URI." ) );
        }

        wxString          error;
        AI_ARTIFACT_QUERY query;
        query.m_Uri = uri;
        query.m_Limit = 1;
        const std::vector<AI_ARTIFACT_RECORD> records = store->Query( query, error );

        if( !error.IsEmpty() )
            return artifactReadFailure( wxS( "artifact_read_failed" ), error );

        if( records.empty() )
        {
            return artifactReadFailure( wxS( "artifact_not_found" ),
                                        wxString::Format( wxS( "Artifact not found: %s" ), uri ) );
        }

        const AI_ARTIFACT_RECORD& artifact = records.front();
        const int64_t             now = static_cast<int64_t>( wxDateTime::Now().GetTicks() );

        if( artifact.m_ExpiresAtUnixSeconds > 0 && artifact.m_ExpiresAtUnixSeconds <= now )
        {
            return artifactReadFailure( wxS( "artifact_expired" ), wxS( "The requested artifact has expired." ) );
        }

        const AI_CONTEXT_SNAPSHOT& requestContext = aContext.m_Request.m_ContextSnapshot;
        const wxString             expectedAgent = profileAgentKind( aContext.m_Profile );
        bool scopeMismatch = ( !artifact.m_ProjectId.IsEmpty() && !requestContext.m_ProjectId.IsEmpty()
                               && artifact.m_ProjectId != requestContext.m_ProjectId )
                             || ( !artifact.m_DocumentId.IsEmpty() && !requestContext.m_DocumentId.IsEmpty()
                                  && artifact.m_DocumentId != requestContext.m_DocumentId )
                             || ( !artifact.m_AgentKind.IsEmpty() && artifact.m_AgentKind != expectedAgent );

        nlohmann::json metadata = nlohmann::json::parse( toUtf8String( artifact.m_MetadataJson ), nullptr, false );

        if( !metadata.is_discarded() && metadata.is_object() && metadata.contains( "conversation_id" )
            && metadata["conversation_id"].is_number_unsigned()
            && metadata["conversation_id"].get<uint64_t>() != aContext.m_Request.m_ConversationId )
        {
            scopeMismatch = true;
        }

        if( scopeMismatch )
        {
            return artifactReadFailure( wxS( "artifact_scope_mismatch" ),
                                        wxS( "The artifact does not belong to the current agent conversation." ) );
        }

        const uint64_t offset = aArguments.value( "offset_bytes", static_cast<uint64_t>( 0 ) );
        const uint64_t requestedMaxBytes =
                aArguments.value( "max_bytes", static_cast<uint64_t>( AI_ARTIFACT_READ_MAX_BYTES ) );
        wxFFile file( artifact.m_BlobPath, wxS( "rb" ) );
        if( !file.IsOpened() )
            return artifactReadFailure( wxS( "artifact_read_failed" ), wxS( "Cannot open the stored artifact." ) );

        const wxFileOffset length = file.Length();
        if( length < 0 || static_cast<uint64_t>( length ) != artifact.m_ByteSize )
            return artifactReadFailure( wxS( "artifact_read_failed" ),
                                        wxS( "Stored artifact size does not match its record." ) );

        if( offset > artifact.m_ByteSize )
            return artifactReadFailure( wxS( "range_invalid" ), wxS( "offset_bytes is past the end of the artifact." ) );

        // The extra byte lets us trim a split character without reading the rest of the file.
        const size_t limit = std::min<uint64_t>( requestedMaxBytes, AI_ARTIFACT_READ_MAX_BYTES );
        std::string page( std::min<uint64_t>( artifact.m_ByteSize - offset, limit + 1 ), '\0' );
        if( !page.empty()
            && ( !file.Seek( static_cast<wxFileOffset>( offset ) )
                 || file.Read( page.data(), page.size() ) != page.size() ) )
            return artifactReadFailure( wxS( "artifact_read_failed" ), wxS( "Cannot read the stored byte range." ) );

        if( !page.empty() && isUtf8ContinuationByte( static_cast<unsigned char>( page.front() ) ) )
        {
            return artifactReadFailure( wxS( "range_invalid" ), wxS( "offset_bytes is inside a UTF-8 character." ) );
        }

        page.resize( utf8PrefixBoundary( page, limit ) );
        if( page.empty() && offset < artifact.m_ByteSize )
        {
            return artifactReadFailure( wxS( "range_too_small" ),
                                        wxS( "max_bytes does not fit the UTF-8 character at offset_bytes." ) );
        }

        const uint64_t end = offset + page.size();
        const bool hasMore = end < artifact.m_ByteSize;
        nlohmann::json    resultPayload = {
            { "artifact",
                 { { "uri", toUtf8String( artifact.m_Uri ) },
                   { "mime_type", toUtf8String( artifact.m_MimeType ) },
                   { "byte_size", artifact.m_ByteSize },
                   { "sha256", toUtf8String( artifact.m_Hash ) } } },
            { "content", page },
            { "range",
                 { { "offset_bytes", offset },
                   { "returned_bytes", page.size() },
                   { "total_bytes", artifact.m_ByteSize },
                   { "has_more", hasMore },
                   { "next_offset_bytes", hasMore ? nlohmann::json( end ) : nlohmann::json( nullptr ) },
                   { "content_is_complete_json",
                     artifact.m_MimeType == wxS( "application/json" ) && offset == 0 && !hasMore } } }
        };

        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = true;
        output.m_Succeeded = true;
        output.m_Status = wxS( "artifact_page_read" );
        output.m_Message = hasMore ? wxString( wxS( "Artifact page read; more bytes remain." ) )
                                   : wxString( wxS( "Artifact page read to end of file." ) );
        output.m_PayloadJson = wxString::FromUTF8( resultPayload.dump().c_str() );
        return output;
    }

private:
    std::function<AI_ARTIFACT_STORE*()> m_StoreProvider;
};
} // namespace


AI_TOOL_RESULT_MATERIALIZATION AiMaterializeToolResultForModel( AI_ARTIFACT_STORE*         aStore,
                                                                const AI_PROVIDER_REQUEST& aRequest,
                                                                const AI_TOOL_CALL_RECORD& aToolCall,
                                                                const wxString& aAgentKind, size_t aMaxModelBytes )
{
    AI_TOOL_RESULT_MATERIALIZATION materialization;
    materialization.m_ModelVisibleResultJson = aToolCall.m_ResultJson;
    materialization.m_OriginalBytes = toUtf8String( aToolCall.m_ResultJson ).size();
    materialization.m_ModelVisibleBytes = materialization.m_OriginalBytes;

    if( materialization.m_OriginalBytes <= aMaxModelBytes )
        return materialization;

    materialization.m_Truncated = true;
    AI_ARTIFACT_RECORD artifact;
    materialization.m_ArtifactStored = storeCanonicalToolResult( aStore, aRequest, aToolCall, aAgentKind, artifact,
                                                                 materialization.m_ArchiveError );
    materialization.m_ArtifactUri = artifact.m_Uri;
    materialization.m_ArtifactHash = artifact.m_Hash;

    const nlohmann::json envelope = parseJsonOrText( aToolCall.m_ResultJson );
    nlohmann::json       delivery = resultDeliveryJson( materialization, artifact, aMaxModelBytes );
    static constexpr std::array<JSON_PREVIEW_POLICY, 5> POLICIES = { JSON_PREVIEW_POLICY{ 6, 64, 24, 4096 },
                                                                     JSON_PREVIEW_POLICY{ 5, 48, 12, 2048 },
                                                                     JSON_PREVIEW_POLICY{ 4, 32, 6, 1024 },
                                                                     JSON_PREVIEW_POLICY{ 3, 20, 3, 512 },
                                                                     JSON_PREVIEW_POLICY{ 2, 12, 1, 256 } };

    for( const JSON_PREVIEW_POLICY& policy : POLICIES )
    {
        nlohmann::json projected = boundedEnvelopePreview( envelope, delivery, policy );
        std::string    text = projected.dump();

        if( text.size() <= aMaxModelBytes )
        {
            materialization.m_ModelVisibleResultJson = wxString::FromUTF8( text.c_str() );
            materialization.m_ModelVisibleBytes = text.size();
            return materialization;
        }
    }

    const std::string fallback = minimalEnvelopePreview( envelope, delivery ).dump();
    materialization.m_ModelVisibleResultJson = wxString::FromUTF8( fallback.c_str() );
    materialization.m_ModelVisibleBytes = fallback.size();
    return materialization;
}


void RegisterArtifactReadTool( AI_TOOL_REGISTRY& aRegistry, std::function<AI_ARTIFACT_STORE*()> aStoreProvider )
{
    if( aRegistry.Find( wxS( "kisurf_read_artifact" ) ) )
        return;

    aRegistry.Register( std::make_unique<AI_ARTIFACT_READ_TOOL>( std::move( aStoreProvider ) ) );
}
