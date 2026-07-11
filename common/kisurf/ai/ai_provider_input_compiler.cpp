#include <kisurf/ai/ai_provider_input_compiler.h>

#include <kisurf/ai/ai_token_budget_manager.h>
#include <kisurf/ai/ai_visual_snapshot.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


std::string stableHashText( const wxString& aText )
{
    const std::string text = toUtf8String( aText );
    uint64_t          hash = 1469598103934665603ull;

    for( unsigned char ch : text )
    {
        hash ^= ch;
        hash *= 1099511628211ull;
    }

    std::ostringstream stream;
    stream << std::hex << std::setw( 16 ) << std::setfill( '0' ) << hash;
    return stream.str();
}


nlohmann::json contextVersionJson( const AI_CONTEXT_VERSION& aVersion )
{
    return {
        { "document_revision", aVersion.m_DocumentRevision },
        { "selection_revision", aVersion.m_SelectionRevision },
        { "view_revision", aVersion.m_ViewRevision }
    };
}


wxString boundedProviderIdentifier( const wxString& aText, size_t aMaxChars )
{
    if( aText.length() <= aMaxChars )
        return aText;

    const wxString suffix = wxS( "_" )
                            + fromUtf8String( stableHashText( aText ) );
    const size_t prefixChars = aMaxChars > suffix.length()
                                       ? aMaxChars - suffix.length()
                                       : 0;
    return aText.Left( prefixChars ) + suffix.Left( aMaxChars - prefixChars );
}


wxString boundedProviderToolName( const wxString& aToolName )
{
    return boundedProviderIdentifier(
            aToolName.IsEmpty() ? wxString( wxS( "invalid_tool_call" ) )
                                : aToolName,
            64 );
}


wxString boundedProviderText( const wxString& aText, size_t aMaxChars )
{
    if( aText.length() <= aMaxChars )
        return aText;

    const wxString marker = wxS( " [truncated hash=" )
                            + fromUtf8String( stableHashText( aText ) )
                            + wxS( "]" );
    const size_t prefixChars = aMaxChars > marker.length()
                                       ? aMaxChars - marker.length()
                                       : 0;
    return aText.Left( prefixChars ) + marker.Left( aMaxChars - prefixChars );
}


wxString boundedProviderArguments( const wxString& aArguments )
{
    constexpr size_t maxArgumentChars = 4096;

    if( aArguments.length() <= maxArgumentChars )
        return aArguments;

    return fromUtf8String(
            nlohmann::json{
                    { "status", "arguments_omitted_from_provider_context" },
                    { "original_chars", aArguments.length() },
                    { "hash", stableHashText( aArguments ) } }
                    .dump() );
}


AI_TOOL_CALL_RECORD boundedToolResultForProvider(
        const AI_TOOL_CALL_RECORD& aResult )
{
    AI_TOOL_CALL_RECORD bounded = aResult;
    bounded.m_ToolCallId = boundedProviderIdentifier( aResult.m_ToolCallId, 128 );
    bounded.m_ToolName = boundedProviderToolName( aResult.m_ToolName );
    bounded.m_ArgumentsJson = boundedProviderArguments( aResult.m_ArgumentsJson );
    bounded.m_ErrorCode = boundedProviderText( aResult.m_ErrorCode, 128 );
    bounded.m_Message = boundedProviderText( aResult.m_Message, 512 );
    return bounded;
}


std::string editorKindName( AI_EDITOR_KIND aKind )
{
    switch( aKind )
    {
    case AI_EDITOR_KIND::Pcb:
        return "pcb";

    case AI_EDITOR_KIND::Schematic:
        return "schematic";

    case AI_EDITOR_KIND::Unknown:
    default:
        return "unknown";
    }
}


size_t conversationMessageChars(
        const AI_PROVIDER_CONVERSATION_MESSAGE& aMessage )
{
    return aMessage.m_Role.length() + aMessage.m_Content.length();
}


size_t conversationMessagesChars(
        const std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>& aMessages )
{
    size_t chars = 0;

    for( const AI_PROVIDER_CONVERSATION_MESSAGE& message : aMessages )
        chars += conversationMessageChars( message );

    return chars;
}


size_t toolResultChars( const AI_TOOL_CALL_RECORD& aResult )
{
    constexpr size_t serializedEnvelopeOverhead = 64;
    return serializedEnvelopeOverhead
           + aResult.m_ToolCallId.length()
           + aResult.m_ToolName.length()
           + aResult.m_ArgumentsJson.length()
           + aResult.m_ResultJson.length()
           + aResult.m_Message.length();
}


size_t toolResultsChars( const std::vector<AI_TOOL_CALL_RECORD>& aResults )
{
    size_t chars = 0;

    for( const AI_TOOL_CALL_RECORD& result : aResults )
        chars += toolResultChars( result );

    return chars;
}


void appendFixedInputTrace( AI_PROVIDER_REQUEST& aRequest,
                            const wxString& aId,
                            const wxString& aSource,
                            size_t aChars )
{
    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = aId;
    block.m_Kind = wxS( "fixed_provider_input" );
    block.m_Source = aSource;
    block.m_Included = true;
    block.m_OriginalChars = aChars;
    block.m_SentChars = aChars;
    aRequest.m_ProviderInputBlocks.push_back( std::move( block ) );
}


void fitConversationMessages( AI_PROVIDER_REQUEST& aRequest,
                              size_t aMaxChars )
{
    const std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> original =
            aRequest.m_ConversationMessages;
    std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> keptReversed;
    size_t used = 0;

    for( auto it = original.rbegin(); it != original.rend(); ++it )
    {
        if( used >= aMaxChars )
            break;

        const size_t chars = conversationMessageChars( *it );
        const size_t remaining = aMaxChars - used;

        if( chars > remaining )
        {
            if( remaining <= it->m_Role.length() )
                break;

            AI_PROVIDER_CONVERSATION_MESSAGE truncated = *it;
            truncated.m_Content = boundedProviderText(
                    it->m_Content, remaining - it->m_Role.length() );
            keptReversed.push_back( std::move( truncated ) );
            used = aMaxChars;
            break;
        }

        keptReversed.push_back( *it );
        used += chars;
    }

    std::reverse( keptReversed.begin(), keptReversed.end() );
    aRequest.m_ConversationMessages = std::move( keptReversed );

    if( aRequest.m_ConversationMessages.size() != original.size() )
    {
        AI_PROVIDER_INPUT_BLOCK block;
        block.m_Id = wxS( "conversation.messages" );
        block.m_Kind = wxS( "message_list" );
        block.m_Source = wxS( "agent_session" );
        block.m_Included = !aRequest.m_ConversationMessages.empty();
        block.m_OmissionReason = wxS( "older_messages_omitted_budget" );
        block.m_OriginalChars = conversationMessagesChars( original );
        block.m_SentChars =
                conversationMessagesChars( aRequest.m_ConversationMessages );
        aRequest.m_ProviderInputBlocks.push_back( std::move( block ) );
        aRequest.m_ProviderInputWasShrunk = true;
    }
}


AI_CONTEXT_SNAPSHOT boundedSnapshot( const AI_CONTEXT_SNAPSHOT& aSnapshot,
                                     size_t aMaxActivityRecords )
{
    AI_CONTEXT_SNAPSHOT snapshot = aSnapshot;

    if( aMaxActivityRecords > 0
        && snapshot.m_RecentActivity.size() > aMaxActivityRecords )
    {
        const auto first = snapshot.m_RecentActivity.end()
                           - static_cast<std::ptrdiff_t>( aMaxActivityRecords );
        snapshot.m_RecentActivity =
                std::vector<AI_ACTIVITY_RECORD>( first, snapshot.m_RecentActivity.end() );
    }

    return snapshot;
}


nlohmann::json blockTraceJson( const AI_PROVIDER_INPUT_BLOCK& aBlock )
{
    nlohmann::json block = {
        { "id", toUtf8String( aBlock.m_Id ) },
        { "kind", toUtf8String( aBlock.m_Kind ) },
        { "source", toUtf8String( aBlock.m_Source ) },
        { "included", aBlock.m_Included },
        { "required", aBlock.m_Required },
        { "original_chars", aBlock.m_OriginalChars },
        { "sent_chars", aBlock.m_SentChars }
    };

    if( !aBlock.m_OmissionReason.IsEmpty() )
        block["omission_reason"] = toUtf8String( aBlock.m_OmissionReason );

    if( !aBlock.m_MetadataJson.IsEmpty() )
    {
        nlohmann::json metadata = nlohmann::json::parse(
                toUtf8String( aBlock.m_MetadataJson ), nullptr, false );

        if( metadata.is_discarded() )
            block["metadata"] = toUtf8String( aBlock.m_MetadataJson );
        else
            block["metadata"] = metadata;
    }

    return block;
}


void appendContextBlock( AI_PROVIDER_REQUEST& aRequest, wxString& aText,
                         const wxString& aId, const wxString& aKind,
                         const wxString& aSource, const wxString& aBlockText,
                         bool aRequired,
                         const wxString& aMetadataJson = wxString() )
{
    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = aId;
    block.m_Kind = aKind;
    block.m_Source = aSource;
    block.m_OriginalChars = aBlockText.length();
    block.m_MetadataJson = aMetadataJson;

    const size_t maxChars = aRequest.m_MaxProviderInputChars;
    const size_t currentChars = aText.length();
    const size_t remaining = maxChars > currentChars ? maxChars - currentChars : 0;

    if( remaining == 0 )
    {
        block.m_Included = false;
        block.m_OmissionReason = wxS( "budget_exhausted" );
        aRequest.m_ProviderInputWasShrunk = true;
        aRequest.m_ProviderInputBlocks.push_back( block );
        return;
    }

    wxString sent = aBlockText;

    if( sent.length() > remaining )
    {
        if( !aRequired && remaining < 256 )
        {
            block.m_Included = false;
            block.m_OmissionReason = wxS( "omitted_budget" );
            aRequest.m_ProviderInputWasShrunk = true;
            aRequest.m_ProviderInputBlocks.push_back( block );
            return;
        }

        const size_t prefixChars = remaining > 180 ? remaining - 180 : remaining;
        sent = sent.Left( prefixChars );
        sent << wxS( "\n[truncated input block id=" ) << aId
             << wxS( " original_chars=" ) << block.m_OriginalChars
             << wxS( " hash=" ) << fromUtf8String( stableHashText( aBlockText ) )
             << wxS( "]" );
        block.m_OmissionReason = wxS( "truncated_budget" );
        aRequest.m_ProviderInputWasShrunk = true;
    }

    if( !aText.IsEmpty() && !aText.EndsWith( wxS( "\n" ) ) )
        aText << wxS( "\n" );

    if( !aText.IsEmpty() )
        aText << wxS( "\n" );

    aText << sent;
    block.m_Text = sent;
    block.m_SentChars = sent.length();
    aRequest.m_ProviderInputBlocks.push_back( block );
}


void appendOmittedBlockTrace( AI_PROVIDER_REQUEST& aRequest,
                              const AI_PROVIDER_INPUT_BLOCK& aSource,
                              const wxString& aReason )
{
    AI_PROVIDER_INPUT_BLOCK block = aSource;
    block.m_Included = false;
    block.m_OmissionReason = aReason;
    block.m_OriginalChars = aSource.m_Text.length();
    block.m_SentChars = 0;
    block.m_Text.Clear();
    aRequest.m_ProviderInputWasShrunk = true;
    aRequest.m_ProviderInputBlocks.push_back( std::move( block ) );
}


void appendRetrievedMemoryBlocks( AI_PROVIDER_REQUEST& aRequest, wxString& aText )
{
    size_t includedRecords = 0;
    size_t includedChars = 0;

    for( const AI_PROVIDER_INPUT_BLOCK& memory : aRequest.m_RetrievedMemoryBlocks )
    {
        AI_PROVIDER_INPUT_BLOCK normalized = memory;

        if( normalized.m_Id.IsEmpty() )
            normalized.m_Id = wxS( "memory.unknown" );

        if( normalized.m_Kind.IsEmpty() )
            normalized.m_Kind = wxS( "retrieved_memory" );

        if( normalized.m_Source.IsEmpty() )
            normalized.m_Source = wxS( "local_text_memory" );

        if( includedRecords >= aRequest.m_MaxRetrievedMemoryRecords )
        {
            appendOmittedBlockTrace( aRequest, normalized,
                                     wxS( "retrieved_memory_record_limit" ) );
            continue;
        }

        if( aRequest.m_MaxRetrievedMemoryChars > 0
            && includedChars >= aRequest.m_MaxRetrievedMemoryChars )
        {
            appendOmittedBlockTrace( aRequest, normalized,
                                     wxS( "retrieved_memory_char_limit" ) );
            continue;
        }

        wxString memoryText = normalized.m_Text;

        if( aRequest.m_MaxRetrievedMemoryChars > 0
            && includedChars + memoryText.length() > aRequest.m_MaxRetrievedMemoryChars )
        {
            const size_t remaining = aRequest.m_MaxRetrievedMemoryChars - includedChars;

            if( remaining < 96 )
            {
                appendOmittedBlockTrace( aRequest, normalized,
                                         wxS( "retrieved_memory_char_limit" ) );
                continue;
            }

            memoryText = memoryText.Left( remaining - 48 );
            memoryText << wxS( "\n[truncated retrieved memory]" );
            aRequest.m_ProviderInputWasShrunk = true;
        }

        wxString blockText;
        blockText << wxS( "Retrieved local memory:\n" )
                  << wxS( "- id: " ) << normalized.m_Id << wxS( "\n" )
                  << wxS( "- source: " ) << normalized.m_Source << wxS( "\n" )
                  << wxS( "- text: " ) << memoryText;

        appendContextBlock( aRequest, aText, normalized.m_Id, normalized.m_Kind,
                            normalized.m_Source, blockText, false,
                            normalized.m_MetadataJson );

        ++includedRecords;
        includedChars += memoryText.length();
    }
}


void appendRequestInputBlocks( AI_PROVIDER_REQUEST& aRequest, wxString& aText,
                               const std::vector<AI_PROVIDER_INPUT_BLOCK>& aBlocks,
                               bool aRequired )
{
    for( const AI_PROVIDER_INPUT_BLOCK& sourceBlock : aBlocks )
    {
        if( sourceBlock.m_Required != aRequired )
            continue;

        if( sourceBlock.m_Id == wxS( "provider.input.omissions" ) )
            continue;

        if( !sourceBlock.m_Included )
        {
            appendOmittedBlockTrace(
                    aRequest, sourceBlock,
                    sourceBlock.m_OmissionReason.IsEmpty()
                            ? wxString( wxS( "caller_omitted" ) )
                            : sourceBlock.m_OmissionReason );
            continue;
        }

        if( sourceBlock.m_Text.IsEmpty() )
            continue;

        appendContextBlock(
                aRequest, aText,
                sourceBlock.m_Id.IsEmpty() ? wxString( wxS( "provider.input" ) )
                                           : sourceBlock.m_Id,
                sourceBlock.m_Kind.IsEmpty() ? wxString( wxS( "provider_input" ) )
                                             : sourceBlock.m_Kind,
                sourceBlock.m_Source, sourceBlock.m_Text, aRequired,
                sourceBlock.m_MetadataJson );
    }
}


void appendVisualObservationArtifactBlock( AI_PROVIDER_REQUEST& aRequest,
                                           wxString& aText )
{
    const AI_VISUAL_SNAPSHOT& visual = aRequest.m_ContextSnapshot.m_Visual;

    if( visual.m_SidecarJson.IsEmpty() )
        return;

    wxString blockText;
    blockText << wxS( "Visual observation artifact:\n" )
              << visual.m_SidecarJson;

    nlohmann::json metadata = {
        { "source", toUtf8String( visual.m_Source ) },
        { "frame_id", toUtf8String( visual.m_FrameId ) },
        { "frame_kind", toUtf8String( visual.m_FrameKind ) },
        { "has_pixels", visual.HasPixels() }
    };

    appendContextBlock( aRequest, aText, wxS( "visual.observation_artifact" ),
                        wxS( "visual_observation_artifact" ), visual.m_Source,
                        blockText, true, fromUtf8String( metadata.dump() ) );
}


bool isScriptOutputTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_run_script" );
}


std::string shortJsonString( const nlohmann::json& aObject,
                             const char* aField,
                             size_t aMaxChars = 180 )
{
    if( !aObject.contains( aField ) || !aObject[aField].is_string() )
        return std::string();

    std::string value = aObject[aField].get<std::string>();

    if( value.size() > aMaxChars )
        value = value.substr( 0, aMaxChars ) + "...";

    return value;
}


nlohmann::json validationObjectFromToolResult( const nlohmann::json& aRoot )
{
    if( !aRoot.is_object() )
        return nlohmann::json();

    if( aRoot.contains( "validation" ) && aRoot["validation"].is_object() )
        return aRoot["validation"];

    if( aRoot.value( "status", std::string() ) == "validation_completed" )
        return aRoot;

    if( aRoot.contains( "operation_results" )
        && aRoot["operation_results"].is_array() )
    {
        for( const nlohmann::json& result : aRoot["operation_results"] )
        {
            if( result.is_object() && result.contains( "validation" )
                && result["validation"].is_object() )
            {
                return result["validation"];
            }
        }
    }

    return nlohmann::json();
}


nlohmann::json validationSummaryForCompressedToolResult(
        const AI_TOOL_CALL_RECORD& aToolResult,
        const wxString& aRaw )
{
    if( aToolResult.m_ToolName != wxS( "kisurf_run_validation" ) )
        return nlohmann::json();

    nlohmann::json root = nlohmann::json::parse(
            toUtf8String( aRaw ), nullptr, false );

    if( root.is_discarded() )
        return nlohmann::json();

    nlohmann::json validation = validationObjectFromToolResult( root );

    if( !validation.is_object() )
        return nlohmann::json();

    nlohmann::json issues =
            validation.contains( "issues" ) && validation["issues"].is_array()
                    ? validation["issues"] : nlohmann::json::array();

    const size_t issueCount =
            validation.contains( "issue_count" )
                            && validation["issue_count"].is_number_unsigned()
                    ? validation["issue_count"].get<size_t>() : issues.size();

    nlohmann::json severityCounts = nlohmann::json::object();
    nlohmann::json sampleIssues = nlohmann::json::array();

    for( const nlohmann::json& issue : issues )
    {
        if( !issue.is_object() )
            continue;

        std::string severity = shortJsonString( issue, "severity", 40 );

        if( severity.empty() )
            severity = "unknown";

        severityCounts[severity] =
                severityCounts.value( severity, static_cast<size_t>( 0 ) ) + 1;

        if( sampleIssues.size() >= 5 )
            continue;

        nlohmann::json sample;
        sample["severity"] = severity;

        for( const char* field :
             { "title", "message", "source", "code", "key", "net", "layer" } )
        {
            if( !issue.contains( field ) )
                continue;

            if( issue[field].is_string() )
                sample[field] = shortJsonString( issue, field );
            else if( issue[field].is_number_integer()
                     || issue[field].is_number_unsigned() )
                sample[field] = issue[field];
        }

        sampleIssues.push_back( std::move( sample ) );
    }

    nlohmann::json summary = {
        { "status", validation.value( "status", std::string() ) },
        { "level", validation.value( "level", std::string() ) },
        { "native_backend", validation.value( "native_backend", std::string() ) },
        { "issue_count", issueCount },
        { "severity_counts", std::move( severityCounts ) },
        { "sample_issues", std::move( sampleIssues ) }
    };

    if( validation.contains( "warnings" ) && validation["warnings"].is_array() )
        summary["warning_count"] = validation["warnings"].size();

    return summary;
}


nlohmann::json boundedSemanticValue( const nlohmann::json& aValue,
                                     size_t aDepth = 0,
                                     size_t aMaxDepth = 3 )
{
    if( aDepth >= aMaxDepth )
        return nlohmann::json();

    if( aValue.is_null() || aValue.is_boolean() || aValue.is_number() )
        return aValue;

    if( aValue.is_string() )
    {
        std::string value = aValue.get<std::string>();

        if( value.size() > 240 )
            value = value.substr( 0, 240 ) + "...";

        return value;
    }

    if( aValue.is_array() )
    {
        nlohmann::json array = nlohmann::json::array();
        const size_t    limit = std::min<size_t>( aValue.size(), 8 );

        for( size_t ii = 0; ii < limit; ++ii )
        {
            nlohmann::json child = boundedSemanticValue( aValue[ii], aDepth + 1,
                                                         aMaxDepth );

            if( !child.is_discarded() && !child.is_null() )
                array.push_back( std::move( child ) );
        }

        if( aValue.size() > limit )
            array.push_back( { { "omitted_count", aValue.size() - limit } } );

        return array;
    }

    if( aValue.is_object() )
    {
        nlohmann::json object = nlohmann::json::object();
        size_t         copied = 0;

        for( const auto& [key, value] : aValue.items() )
        {
            if( copied >= 16 )
            {
                object["_omitted_fields"] = aValue.size() - copied;
                break;
            }

            nlohmann::json child = boundedSemanticValue( value, aDepth + 1,
                                                         aMaxDepth );

            if( !child.is_discarded() && !child.is_null() )
            {
                object[key] = std::move( child );
                ++copied;
            }
        }

        return object;
    }

    return nlohmann::json();
}


void copySemanticFieldIfPresent( nlohmann::json& aSummary,
                                 const nlohmann::json& aRoot,
                                 const char* aField,
                                 size_t aMaxDepth = 3 )
{
    if( !aRoot.is_object() || !aRoot.contains( aField ) )
        return;

    nlohmann::json value = boundedSemanticValue( aRoot[aField], 0, aMaxDepth );

    if( !value.is_discarded() && !value.is_null() )
        aSummary[aField] = std::move( value );
}


nlohmann::json itemCountsForSemanticSummary( const nlohmann::json& aItems )
{
    if( !aItems.is_array() )
        return nlohmann::json();

    nlohmann::json counts = nlohmann::json::object();

    for( const nlohmann::json& item : aItems )
    {
        if( !item.is_object() || !item.contains( "type" )
            || !item["type"].is_string() )
        {
            continue;
        }

        const std::string type = item["type"].get<std::string>();
        counts[type] = counts.value( type, static_cast<size_t>( 0 ) ) + 1;
    }

    return counts;
}


nlohmann::json itemSamplesForSemanticSummary( const nlohmann::json& aItems )
{
    if( !aItems.is_array() )
        return nlohmann::json();

    nlohmann::json samples = nlohmann::json::array();

    for( const nlohmann::json& item : aItems )
    {
        if( samples.size() >= 5 )
            break;

        if( !item.is_object() )
            continue;

        nlohmann::json sample = nlohmann::json::object();

        for( const char* field :
             { "handle", "type", "alias", "reference", "net", "layer" } )
        {
            copySemanticFieldIfPresent( sample, item, field );
        }

        if( !sample.empty() )
            samples.push_back( std::move( sample ) );
    }

    return samples;
}


nlohmann::json semanticSummaryForCompressedToolResult(
        const wxString& aRaw )
{
    nlohmann::json root = nlohmann::json::parse(
            toUtf8String( aRaw ), nullptr, false );

    if( root.is_discarded() || !root.is_object() )
        return nlohmann::json();

    nlohmann::json summary = nlohmann::json::object();

    for( const char* field :
         { "status", "ok", "allowed", "executed", "error_code", "message",
           "execution_id", "attempt_id", "effect", "details", "diagnostics",
           "blocking_state", "state_changed", "board_changed",
           "valid_tools", "valid_operations", "total_count", "returned_count", "truncated",
           "filter", "summary", "board_mutated", "shadow_board_mutated",
           "current_board_apply", "applied_operation_count", "operation_count",
           "max_operation_count", "kind" } )
    {
        copySemanticFieldIfPresent( summary, root, field );
    }

    copySemanticFieldIfPresent( summary, root, "expected_arguments", 12 );

    if( root.contains( "items" ) && root["items"].is_array() )
    {
        nlohmann::json counts = itemCountsForSemanticSummary( root["items"] );

        if( counts.is_object() && !counts.empty() )
            summary["item_type_counts"] = std::move( counts );

        nlohmann::json samples = itemSamplesForSemanticSummary( root["items"] );

        if( samples.is_array() && !samples.empty() )
            summary["sample_items"] = std::move( samples );
    }

    if( root.contains( "payload" ) && root["payload"].is_object() )
    {
        const nlohmann::json& payload = root["payload"];

        for( const char* field :
             { "kind", "operation_count", "applied_operation_count",
               "max_operation_count", "requested_tool", "valid_tools",
               "valid_operations", "total_count", "returned_count",
               "truncated", "filter", "summary", "board_mutated",
               "shadow_board_mutated", "current_board_apply",
               "patch_operation_count", "script_step_count",
               "invalid_field", "invalid_fields", "missing_field",
               "missing_fields", "unsupported_argument" } )
        {
            copySemanticFieldIfPresent( summary, payload, field );
        }

        copySemanticFieldIfPresent( summary, payload, "expected_arguments", 12 );

        if( payload.contains( "status" ) && !payload["status"].is_null() )
            summary["payload_status"] = payload["status"];
    }

    return summary.empty() ? nlohmann::json() : summary;
}


wxString compressedToolResultJson( const AI_TOOL_CALL_RECORD& aToolResult,
                                   size_t aMaxChars )
{
    wxString raw = aToolResult.m_ResultJson;

    if( raw.IsEmpty() )
    {
        nlohmann::json result = {
            { "allowed", aToolResult.m_Allowed },
            { "executed", aToolResult.m_Executed },
            { "error_code", toUtf8String( aToolResult.m_ErrorCode ) },
            { "message", toUtf8String( aToolResult.m_Message ) }
        };

        raw = fromUtf8String( result.dump() );
    }

    nlohmann::json rawJson =
            nlohmann::json::parse( toUtf8String( raw ), nullptr, false );
    const bool hasArchivedArtifactRef =
            rawJson.is_object() && rawJson.contains( "artifact_archive" )
            && rawJson["artifact_archive"].is_object()
            && rawJson["artifact_archive"].contains( "artifact_ref" )
            && rawJson["artifact_archive"]["artifact_ref"].is_object();

    if( !hasArchivedArtifactRef && raw.length() <= aMaxChars )
        return raw;

    const std::string hash = stableHashText( raw );
    const bool        scriptOutput = isScriptOutputTool( aToolResult.m_ToolName );
    const std::string artifactKind = scriptOutput ? "script_output" : "tool_result";
    const std::string artifactSlug = scriptOutput ? "script-output" : "tool-result";
    nlohmann::json artifactRef = {
        { "uri", "kisurf-artifact://" + artifactSlug + "/" + hash },
        { "kind", artifactKind },
        { "retention", "trace" },
        { "tool_call_id", toUtf8String( aToolResult.m_ToolCallId ) }
    };

    if( hasArchivedArtifactRef )
    {
        artifactRef = rawJson["artifact_archive"]["artifact_ref"];
    }

    const size_t retainedChars =
            std::max<size_t>( 24, std::min<size_t>( 64, aMaxChars / 3 ) );

    nlohmann::json summary = {
        { "status", "compressed_tool_result" },
        { "tool_call_id", toUtf8String( aToolResult.m_ToolCallId ) },
        { "tool_name", toUtf8String( aToolResult.m_ToolName ) },
        { "allowed", aToolResult.m_Allowed },
        { "executed", aToolResult.m_Executed },
        { "error_code", toUtf8String( aToolResult.m_ErrorCode ) },
        { "message", toUtf8String( aToolResult.m_Message ) },
        { "original_chars", raw.length() },
        { "retained_prefix", toUtf8String( raw.Left( retainedChars ) ) },
        { "hash", hash },
        { "artifact_ref", artifactRef }
    };

    nlohmann::json validationSummary =
            validationSummaryForCompressedToolResult( aToolResult, raw );

    if( validationSummary.is_object() )
        summary["validation_summary"] = std::move( validationSummary );

    nlohmann::json semanticSummary =
            semanticSummaryForCompressedToolResult( raw );

    if( semanticSummary.is_object() )
        summary["semantic_summary"] = std::move( semanticSummary );

    return fromUtf8String( summary.dump() );
}


void appendToolResultTrace( AI_PROVIDER_REQUEST& aRequest,
                            const AI_TOOL_CALL_RECORD& aOriginal,
                            const AI_TOOL_CALL_RECORD& aCompiled )
{
    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = aOriginal.m_ToolCallId;
    block.m_Kind = wxS( "tool_result" );
    block.m_Source = aOriginal.m_ToolName;
    block.m_Included = true;
    block.m_OriginalChars = aOriginal.m_ResultJson.length();
    block.m_SentChars = aCompiled.m_ResultJson.length();

    nlohmann::json compiled = nlohmann::json::parse(
            toUtf8String( aCompiled.m_ResultJson ), nullptr, false );
    const bool hasArtifactRef =
            !compiled.is_discarded() && compiled.is_object()
            && compiled.contains( "artifact_ref" );

    if( block.m_SentChars < block.m_OriginalChars || hasArtifactRef )
    {
        block.m_OmissionReason = wxS( "compressed" );
        aRequest.m_ProviderInputWasShrunk = true;
    }

    nlohmann::json metadata = {
        { "tool_call_id", toUtf8String( aOriginal.m_ToolCallId ) },
        { "tool_name", toUtf8String( aOriginal.m_ToolName ) },
        { "board_state_version", contextVersionJson( aRequest.m_ContextVersion ) }
    };

    if( !block.m_OmissionReason.IsEmpty() )
    {
        if( !compiled.is_discarded() && compiled.is_object()
            && compiled.contains( "artifact_ref" ) )
        {
            metadata["artifact_ref"] = compiled["artifact_ref"];
        }
    }

    block.m_MetadataJson = fromUtf8String( metadata.dump() );
    aRequest.m_ProviderInputBlocks.push_back( block );
}


void appendOmittedInputSummaryBlock( AI_PROVIDER_REQUEST& aRequest,
                                      wxString& aText )
{
    nlohmann::json omitted = nlohmann::json::array();

    for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "provider.input.omissions" ) )
            continue;

        if( !aRequest.m_IncludeContextSnapshotInPrompt
            && ( block.m_Id == wxS( "editor.recent_activity" )
                 || block.m_Id == wxS( "visual.frame.pixels" ) ) )
        {
            continue;
        }

        if( block.m_Included && block.m_OmissionReason.IsEmpty() )
            continue;

        nlohmann::json item = {
            { "id", toUtf8String( block.m_Id ) },
            { "kind", toUtf8String( block.m_Kind ) },
            { "source", toUtf8String( block.m_Source ) },
            { "included", block.m_Included },
            { "omission_reason", toUtf8String( block.m_OmissionReason ) },
            { "original_chars", block.m_OriginalChars },
            { "sent_chars", block.m_SentChars }
        };

        if( !block.m_MetadataJson.IsEmpty() )
        {
            nlohmann::json metadata = nlohmann::json::parse(
                    toUtf8String( block.m_MetadataJson ), nullptr, false );

            if( !metadata.is_discarded() && metadata.is_object()
                && metadata.contains( "artifact_ref" ) )
            {
                item["artifact_ref"] = metadata["artifact_ref"];
            }
        }

        omitted.push_back( std::move( item ) );
    }

    if( omitted.empty() )
        return;

    wxString blockText;
    blockText << wxS( "Omitted provider input blocks:\n" )
              << fromUtf8String( omitted.dump() );

    appendContextBlock( aRequest, aText, wxS( "provider.input.omissions" ),
                        wxS( "omitted_input_summary" ),
                        wxS( "provider_input_compiler" ), blockText, false );
}


nlohmann::json providerUserMessageContent( const wxString& aUserContent,
                                           const AI_VISUAL_SNAPSHOT& aVisual )
{
    if( !aVisual.HasPixels() )
        return toUtf8String( aUserContent );

    return nlohmann::json::array(
            { { { "type", "text" }, { "text", toUtf8String( aUserContent ) } },
              { { "type", "image_url" },
                { "image_url", { { "url", toUtf8String( aVisual.m_DataUri ) } } } } } );
}


std::string providerToolResultContent( const AI_TOOL_CALL_RECORD& aToolCall,
                                       const AI_CONTEXT_VERSION& aContextVersion )
{
    nlohmann::json rawResult;

    if( !aToolCall.m_ResultJson.IsEmpty() )
    {
        rawResult = nlohmann::json::parse(
                toUtf8String( aToolCall.m_ResultJson ), nullptr, false );

        if( rawResult.is_discarded() )
            rawResult = toUtf8String( aToolCall.m_ResultJson );
    }
    else
    {
        rawResult = { { "allowed", aToolCall.m_Allowed },
                      { "executed", aToolCall.m_Executed },
                      { "error_code", toUtf8String( aToolCall.m_ErrorCode ) },
                      { "message", toUtf8String( aToolCall.m_Message ) } };
    }

    nlohmann::json envelope = {
        { "result", std::move( rawResult ) },
        { "provenance",
          { { "tool_call_id", toUtf8String( aToolCall.m_ToolCallId ) },
            { "tool_name", toUtf8String( aToolCall.m_ToolName ) },
            { "allowed", aToolCall.m_Allowed },
            { "executed", aToolCall.m_Executed },
            { "board_state_version", contextVersionJson( aContextVersion ) } } }
    };

    return envelope.dump();
}


void appendProviderToolResultMessages(
        nlohmann::json& aMessages,
        const std::vector<AI_TOOL_CALL_RECORD>& aToolResults,
        const AI_CONTEXT_VERSION& aContextVersion )
{
    if( aToolResults.empty() )
        return;

    nlohmann::json toolCalls = nlohmann::json::array();

    for( const AI_TOOL_CALL_RECORD& toolResult : aToolResults )
    {
        std::string arguments = toUtf8String( toolResult.m_ArgumentsJson );

        if( arguments.empty() )
            arguments = "{}";

        toolCalls.push_back(
                { { "id", toUtf8String( toolResult.m_ToolCallId ) },
                  { "type", "function" },
                  { "function",
                    { { "name", toUtf8String( toolResult.m_ToolName ) },
                      { "arguments", arguments } } } } );
    }

    aMessages.push_back( { { "role", "assistant" },
                           { "content", nullptr },
                           { "tool_calls", toolCalls } } );

    for( const AI_TOOL_CALL_RECORD& toolResult : aToolResults )
    {
        aMessages.push_back( { { "role", "tool" },
                               { "tool_call_id", toUtf8String( toolResult.m_ToolCallId ) },
                               { "content", providerToolResultContent(
                                     toolResult, aContextVersion ) } } );
    }

    for( const AI_TOOL_CALL_RECORD& toolResult : aToolResults )
    {
        if( !toolResult.m_Visual.HasPixels() )
            continue;

        wxString imageLabel;
        imageLabel << wxS( "Image returned by " ) << toolResult.m_ToolName << wxS( " (tool_call_id=" )
                   << toolResult.m_ToolCallId
                   << wxS( "). Inspect this image as the visual result of that "
                           "tool call." );

        aMessages.push_back(
                { { "role", "user" }, { "content", providerUserMessageContent( imageLabel, toolResult.m_Visual ) } } );
    }
}


void maybeOmitVisualPixels( AI_PROVIDER_REQUEST& aRequest )
{
    if( !aRequest.m_ContextSnapshot.m_Visual.HasPixels() )
        return;

    AI_VISUAL_FRAME_POLICY policy;
    policy.m_AllowPixels = aRequest.m_AllowVisualPixels;
    policy.m_MaxDataUriChars = aRequest.m_MaxVisualDataUriChars;

    AI_VISUAL_FRAME_POLICY_RESULT policyResult =
            ApplyAiVisualFramePolicy( aRequest.m_ContextSnapshot.m_Visual, policy );

    if( policyResult.m_PixelsIncluded )
        return;

    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = wxS( "visual.frame.pixels" );
    block.m_Kind = wxS( "visual_frame" );
    block.m_Source = aRequest.m_ContextSnapshot.m_Visual.m_Source;
    block.m_Included = false;
    block.m_OmissionReason = policyResult.m_OmissionReason;
    block.m_OriginalChars = aRequest.m_ContextSnapshot.m_Visual.m_DataUri.length();
    block.m_MetadataJson = policyResult.m_SidecarJson;
    aRequest.m_ProviderInputBlocks.push_back( block );
    aRequest.m_ProviderInputWasShrunk = true;
    aRequest.m_ContextSnapshot.m_Visual = policyResult.m_Snapshot;
}


void applyToolResultVisualPolicy( AI_PROVIDER_REQUEST& aRequest, AI_TOOL_CALL_RECORD& aToolResult )
{
    if( !aToolResult.m_Visual.HasPixels() )
        return;

    AI_VISUAL_FRAME_POLICY policy;
    policy.m_AllowPixels = aRequest.m_AllowVisualPixels;
    policy.m_MaxDataUriChars = aRequest.m_MaxVisualDataUriChars;

    AI_VISUAL_FRAME_POLICY_RESULT policyResult = ApplyAiVisualFramePolicy( aToolResult.m_Visual, policy );

    if( policyResult.m_PixelsIncluded )
        return;

    AI_PROVIDER_INPUT_BLOCK block;
    block.m_Id = wxS( "tool.visual." )
                 + ( aToolResult.m_ToolCallId.IsEmpty() ? aToolResult.m_ToolName : aToolResult.m_ToolCallId );
    block.m_Kind = wxS( "tool_result_visual" );
    block.m_Source = aToolResult.m_ToolName;
    block.m_Included = false;
    block.m_OmissionReason = policyResult.m_OmissionReason;
    block.m_OriginalChars = aToolResult.m_Visual.m_DataUri.length();
    block.m_MetadataJson = policyResult.m_SidecarJson;
    aRequest.m_ProviderInputBlocks.push_back( std::move( block ) );
    aRequest.m_ProviderInputWasShrunk = true;
    aToolResult.m_Visual = std::move( policyResult.m_Snapshot );
}


bool isNextActionRequestKind( AI_PROVIDER_REQUEST_KIND aKind )
{
    return aKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision
           || aKind == AI_PROVIDER_REQUEST_KIND::NextActionReview;
}


wxString boardViewToolName()
{
    return wxS( "kisurf_get_board_view" );
}


wxString boardViewToolInstruction()
{
    return wxS( "Call kisurf_get_board_view only when a current board image is "
                "needed. Choose its scope, layers, zoom, item filters, overlays, "
                "and output size through its parameters. " );
}


wxString semanticObservationToolInstruction()
{
    return wxS( "Call observation_read when the current Next Action "
                "semantic-event facts are needed. " );
}


bool toolCatalogContainsFunction( const wxString& aToolCatalogJson,
                                  const wxString& aToolName )
{
    nlohmann::json catalog = nlohmann::json::parse(
            toUtf8String( aToolCatalogJson ), nullptr, false );

    if( catalog.is_discarded() )
        return false;

    const nlohmann::json* tools = nullptr;

    if( catalog.is_array() )
    {
        tools = &catalog;
    }
    else if( catalog.is_object() && catalog.contains( "tools" )
             && catalog["tools"].is_array() )
    {
        tools = &catalog["tools"];
    }

    if( !tools )
        return false;

    const std::string expected = toUtf8String( aToolName );

    for( const nlohmann::json& tool : *tools )
    {
        if( !tool.is_object() || !tool.contains( "function" )
            || !tool["function"].is_object() )
        {
            continue;
        }

        const nlohmann::json& function = tool["function"];

        if( function.contains( "name" ) && function["name"].is_string()
            && function["name"].get<std::string>() == expected )
        {
            return true;
        }
    }

    return false;
}


void finalizePromptTrace( AI_PROVIDER_REQUEST& aRequest )
{
    nlohmann::json blocks = nlohmann::json::array();
    nlohmann::json omitted = nlohmann::json::array();

    for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
    {
        nlohmann::json traceBlock = blockTraceJson( block );
        blocks.push_back( traceBlock );

        if( !block.m_Included || !block.m_OmissionReason.IsEmpty() )
            omitted.push_back( traceBlock );
    }

    nlohmann::json trace = {
        { "schema", { { "name", "kisurf.ai.prompt_trace" }, { "version", 1 } } },
        { "request_id", aRequest.m_RequestId },
        { "conversation_id", aRequest.m_ConversationId },
        { "request_kind", static_cast<int>( aRequest.m_RequestKind ) },
        { "estimated_input_chars", aRequest.m_ContextEstimatedChars },
        { "max_provider_input_chars", aRequest.m_MaxProviderInputChars },
        { "fixed_input_overflow", aRequest.m_ProviderInputBudgetExceeded },
        { "provider_input_was_shrunk", aRequest.m_ProviderInputWasShrunk },
        { "input_breakdown",
          { { "system_prompt_chars",
              aRequest.m_SystemPromptOverride.length() },
            { "tool_catalog_chars", aRequest.m_ToolCatalogJson.length() },
            { "conversation_messages_chars",
              conversationMessagesChars( aRequest.m_ConversationMessages ) },
            { "compiled_user_input_chars",
              aRequest.m_CompiledUserMessageText.length() },
            { "tool_results_chars",
              toolResultsChars( aRequest.m_ToolResults ) },
            { "immutable_input_chars",
              aRequest.m_ImmutableProviderInputChars },
            { "dynamic_input_chars",
              aRequest.m_DynamicProviderInputChars },
            { "total_input_chars",
              aRequest.m_ContextEstimatedChars } } },
        { "blocks", std::move( blocks ) },
        { "omitted", std::move( omitted ) }
    };

    aRequest.m_PromptTraceJson = fromUtf8String( trace.dump() );
}
} // namespace


AI_PROVIDER_REQUEST AiCompileProviderInput( const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_ContextCompiled )
        return aRequest;

    AI_PROVIDER_REQUEST compiled = aRequest;
    const size_t totalInputBudget = aRequest.m_MaxProviderInputChars;
    const size_t systemPromptChars = aRequest.m_SystemPromptOverride.length();
    const size_t toolCatalogChars = aRequest.m_ToolCatalogJson.length();
    const size_t immutableInputChars = systemPromptChars + toolCatalogChars;
    const size_t dynamicInputBudget =
            immutableInputChars < totalInputBudget
                    ? totalInputBudget - immutableInputChars
                    : 0;

    compiled.m_ContextCompiled = true;
    compiled.m_ProviderInputWasShrunk = false;
    compiled.m_ProviderInputBudgetExceeded =
            immutableInputChars > totalInputBudget;
    compiled.m_ImmutableProviderInputChars = immutableInputChars;
    compiled.m_DynamicProviderInputChars = 0;
    compiled.m_ContextEstimatedChars = 0;
    compiled.m_CompiledUserMessageText.Clear();
    compiled.m_PromptTraceJson.Clear();
    compiled.m_ProviderInputBlocks.clear();
    compiled.m_MaxProviderInputChars = dynamicInputBudget;

    appendFixedInputTrace( compiled, wxS( "provider.system_prompt" ),
                           wxS( "agent_profile" ), systemPromptChars );
    appendFixedInputTrace( compiled, wxS( "provider.tool_catalog" ),
                           wxS( "tool_registry_projection" ),
                           toolCatalogChars );

    if( compiled.m_ProviderInputBudgetExceeded )
        compiled.m_ProviderInputWasShrunk = true;

    const size_t originalActivityCount = aRequest.m_ContextSnapshot.m_RecentActivity.size();
    compiled.m_ContextSnapshot = boundedSnapshot( aRequest.m_ContextSnapshot,
                                                  aRequest.m_MaxContextActivityRecords );

    if( originalActivityCount > compiled.m_ContextSnapshot.m_RecentActivity.size() )
    {
        AI_PROVIDER_INPUT_BLOCK block;
        block.m_Id = wxS( "editor.recent_activity" );
        block.m_Kind = wxS( "recent_activity" );
        block.m_Source = wxS( "activity_log" );
        block.m_Included = false;
        block.m_OmissionReason = wxS( "older_activity_omitted" );
        block.m_OriginalChars = originalActivityCount;
        block.m_SentChars = compiled.m_ContextSnapshot.m_RecentActivity.size();

        nlohmann::json metadata = {
            { "original_record_count", originalActivityCount },
            { "sent_record_count", compiled.m_ContextSnapshot.m_RecentActivity.size() }
        };

        block.m_MetadataJson = fromUtf8String( metadata.dump() );
        compiled.m_ProviderInputBlocks.push_back( block );
        compiled.m_ProviderInputWasShrunk = true;
    }

    maybeOmitVisualPixels( compiled );

    compiled.m_ToolResults.clear();
    compiled.m_ToolResults.reserve( aRequest.m_ToolResults.size() );

    for( const AI_TOOL_CALL_RECORD& toolResult : aRequest.m_ToolResults )
    {
        AI_TOOL_CALL_RECORD compiledResult =
                boundedToolResultForProvider( toolResult );
        compiledResult.m_ResultJson = compressedToolResultJson(
                compiledResult, aRequest.m_MaxToolResultChars );
        compiled.m_ToolResults.push_back( std::move( compiledResult ) );
    }

    wxString requiredUserText;
    requiredUserText << wxS( "User request:\n" ) << aRequest.m_UserText;
    const size_t minimumUserChars =
            std::min( requiredUserText.length(),
                      dynamicInputBudget / 2 + dynamicInputBudget % 2 );
    const size_t maxToolResultChars =
            dynamicInputBudget - minimumUserChars;

    if( !compiled.m_ToolResults.empty()
        && toolResultsChars( compiled.m_ToolResults )
                   > maxToolResultChars )
    {
        const size_t perResultBudget =
                maxToolResultChars / compiled.m_ToolResults.size();

        for( size_t ii = 0; ii < compiled.m_ToolResults.size(); ++ii )
        {
            AI_TOOL_CALL_RECORD& compiledResult =
                    compiled.m_ToolResults.at( ii );
            const size_t metadataChars =
                    toolResultChars( compiledResult )
                    - compiledResult.m_ResultJson.length();
            const size_t payloadBudget =
                    perResultBudget > metadataChars
                            ? perResultBudget - metadataChars
                            : 0;
            AI_TOOL_CALL_RECORD sourceResult =
                    boundedToolResultForProvider(
                            aRequest.m_ToolResults.at( ii ) );
            compiledResult.m_ResultJson = compressedToolResultJson(
                    sourceResult,
                    std::min( aRequest.m_MaxToolResultChars,
                              payloadBudget ) );
        }
    }

    while( !compiled.m_ToolResults.empty()
           && toolResultsChars( compiled.m_ToolResults )
                      > maxToolResultChars )
    {
        const AI_TOOL_CALL_RECORD omitted = compiled.m_ToolResults.front();
        compiled.m_ToolResults.erase( compiled.m_ToolResults.begin() );

        AI_PROVIDER_INPUT_BLOCK block;
        block.m_Id = omitted.m_ToolCallId;
        block.m_Kind = wxS( "tool_result" );
        block.m_Source = omitted.m_ToolName;
        block.m_Included = false;
        block.m_OmissionReason = wxS( "tool_result_omitted_total_budget" );
        block.m_OriginalChars = omitted.m_ResultJson.length();
        compiled.m_ProviderInputBlocks.push_back( std::move( block ) );
        compiled.m_ProviderInputWasShrunk = true;
    }

    for( size_t ii = 0; ii < compiled.m_ToolResults.size(); ++ii )
    {
        const size_t originalIndex =
                aRequest.m_ToolResults.size() - compiled.m_ToolResults.size() + ii;
        applyToolResultVisualPolicy( compiled, compiled.m_ToolResults.at( ii ) );
        appendToolResultTrace( compiled, aRequest.m_ToolResults.at( originalIndex ),
                               compiled.m_ToolResults.at( ii ) );
    }

    const size_t includedToolResultChars =
            toolResultsChars( compiled.m_ToolResults );
    compiled.m_MaxProviderInputChars =
            dynamicInputBudget > includedToolResultChars
                    ? dynamicInputBudget - includedToolResultChars
                    : 0;

    wxString userContent;
    appendRequestInputBlocks( compiled, userContent,
                              aRequest.m_ProviderInputBlocks, true );

    wxString userBlock;
    userBlock << wxS( "User request:\n" ) << aRequest.m_UserText;
    appendContextBlock( compiled, userContent, wxS( "user.request" ),
                        wxS( "user_text" ), wxS( "chat" ), userBlock, true );

    if( compiled.m_IncludeContextSnapshotInPrompt )
        appendVisualObservationArtifactBlock( compiled, userContent );

    if( compiled.m_ContextSnapshot.HasContext()
        && compiled.m_IncludeContextSnapshotInPrompt )
    {
        wxString contextBlock;
        contextBlock << wxS( "Editor context summary:\n" )
                     << compiled.m_ContextSnapshot.AsPromptText( 16, 16, 16, 8 );
        appendContextBlock( compiled, userContent, wxS( "editor.context.summary" ),
                            wxS( "context_summary" ), wxS( "editor_state" ),
                            contextBlock, true );

        wxString jsonBlock;
        jsonBlock << wxS( "Structured KiSurf context JSON:\n" )
                  << compiled.m_ContextSnapshot.AsJsonText( 16, 32, 16, 32, 8 );
        appendContextBlock( compiled, userContent, wxS( "editor.context.json" ),
                            wxS( "context_json" ), wxS( "editor_state" ),
                            jsonBlock, false );
    }
    else if( compiled.m_ContextSnapshot.HasContext() )
    {
        const wxString boardViewTool = boardViewToolName();
        const bool boardViewToolAvailable = toolCatalogContainsFunction( compiled.m_ToolCatalogJson, boardViewTool );
        const bool semanticObservationToolAvailable =
                isNextActionRequestKind( compiled.m_RequestKind )
                && toolCatalogContainsFunction( compiled.m_ToolCatalogJson, wxS( "observation_read" ) );

        if( !compiled.m_ToolCatalogJson.IsEmpty() )
        {
            nlohmann::json metadata = {
                { "editor_kind", editorKindName( compiled.m_ContextSnapshot.m_EditorKind ) },
                { "context_version", contextVersionJson( compiled.m_ContextSnapshot.m_Version ) },
                { "context_inline_policy", "minimal_prompt_tools_on_demand" }
            };

            wxString contextAccessBlock;
            contextAccessBlock
                    << wxS( "Editor context is not injected into this prompt. " );

            if( boardViewToolAvailable )
            {
                metadata["board_view_tool"] = toUtf8String( boardViewTool );
            }

            if( semanticObservationToolAvailable )
                metadata["semantic_observation_tool"] = "observation_read";

            if( semanticObservationToolAvailable )
                contextAccessBlock << semanticObservationToolInstruction();

            if( boardViewToolAvailable )
                contextAccessBlock << boardViewToolInstruction();

            if( boardViewToolAvailable || semanticObservationToolAvailable )
            {
                contextAccessBlock << wxS( "Use current-board query tools for item handles, "
                                           "counts, nets, layers, selection, and validation "
                                           "facts when a concrete edit or inspection task "
                                           "needs them. " );
            }
            else
            {
                contextAccessBlock
                        << wxS( "Use only the projected tool catalog for any "
                                 "needed observation or query capability. " );
            }

            contextAccessBlock << wxS( "\n" )
                               << fromUtf8String( metadata.dump() );

            appendContextBlock( compiled, userContent, wxS( "editor.context.access" ),
                                wxS( "context_access" ), wxS( "editor_state" ),
                                contextAccessBlock, true );
        }
    }

    appendRequestInputBlocks( compiled, userContent,
                              aRequest.m_ProviderInputBlocks, false );
    appendRetrievedMemoryBlocks( compiled, userContent );

    const size_t remainingConversationChars =
            dynamicInputBudget
                            > userContent.length() + includedToolResultChars
                    ? dynamicInputBudget - userContent.length()
                              - includedToolResultChars
                    : 0;
    fitConversationMessages( compiled, remainingConversationChars );

    const size_t sentConversationChars =
            conversationMessagesChars( compiled.m_ConversationMessages );
    const size_t maxUserContentChars =
            dynamicInputBudget
                            > includedToolResultChars + sentConversationChars
                    ? dynamicInputBudget - includedToolResultChars
                              - sentConversationChars
                    : 0;
    compiled.m_MaxProviderInputChars = maxUserContentChars;

    appendOmittedInputSummaryBlock( compiled, userContent );

    if( userContent.length() > maxUserContentChars )
    {
        userContent = userContent.Left( maxUserContentChars );
        compiled.m_ProviderInputWasShrunk = true;
    }

    compiled.m_CompiledUserMessageText = userContent;
    const size_t dynamicInputChars =
            userContent.length()
            + conversationMessagesChars( compiled.m_ConversationMessages )
            + toolResultsChars( compiled.m_ToolResults );
    compiled.m_DynamicProviderInputChars = dynamicInputChars;
    compiled.m_ContextEstimatedChars = immutableInputChars + dynamicInputChars;
    compiled.m_MaxProviderInputChars = totalInputBudget;

    finalizePromptTrace( compiled );
    return compiled;
}


AI_PROVIDER_REQUEST AiCompileProviderInputWithBudget(
        const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_ContextCompiled )
        return aRequest;

    const AI_TOKEN_BUDGET_PLAN plan =
            AiPlanProviderInputBudgetForRequest( aRequest );

    if( !plan.m_ShouldShrink )
        return AiCompileProviderInput( aRequest );

    return AiCompileProviderInput(
            AiApplyProviderInputBudgetPlan( aRequest, plan ) );
}


wxString AiCompileProviderMessagesJson( const AI_PROVIDER_REQUEST& aRequest,
                                        const wxString& aDefaultSystemPrompt )
{
    AI_PROVIDER_REQUEST requestForCompile = aRequest;

    if( requestForCompile.m_SystemPromptOverride.IsEmpty() )
    {
        requestForCompile.m_SystemPromptOverride = aDefaultSystemPrompt;
        requestForCompile.m_ContextCompiled = false;
    }

    AI_PROVIDER_REQUEST compiled =
            requestForCompile.m_ContextCompiled
                    ? requestForCompile
                    : AiCompileProviderInput( requestForCompile );

    const wxString& systemPrompt = compiled.m_SystemPromptOverride;

    AI_VISUAL_SNAPSHOT emptyVisual;
    const AI_VISUAL_SNAPSHOT& visual =
            compiled.m_IncludeContextSnapshotInPrompt
                    ? compiled.m_ContextSnapshot.m_Visual
                    : emptyVisual;

    nlohmann::json messages = nlohmann::json::array(
            { { { "role", "system" },
                { "content", toUtf8String( systemPrompt ) } } } );

    for( const AI_PROVIDER_CONVERSATION_MESSAGE& message :
         compiled.m_ConversationMessages )
    {
        if( message.m_Role.IsEmpty() || message.m_Content.IsEmpty() )
            continue;

        messages.push_back( {
                { "role", toUtf8String( message.m_Role ) },
                { "content", toUtf8String( message.m_Content ) } } );
    }

    messages.push_back( {
            { "role", "user" },
            { "content",
              providerUserMessageContent( compiled.m_CompiledUserMessageText,
                                          visual ) } } );

    appendProviderToolResultMessages( messages, compiled.m_ToolResults,
                                      compiled.m_ContextVersion );

    return fromUtf8String( messages.dump() );
}
