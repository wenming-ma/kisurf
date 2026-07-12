#include <kisurf/ai/ai_provider_input_compiler.h>

#include <nlohmann/json.hpp>

#include <cstddef>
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


nlohmann::json contextVersionJson( const AI_CONTEXT_VERSION& aVersion )
{
    return {
        { "document_revision", aVersion.m_DocumentRevision },
        { "selection_revision", aVersion.m_SelectionRevision },
        { "view_revision", aVersion.m_ViewRevision }
    };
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

    if( !aText.IsEmpty() && !aText.EndsWith( wxS( "\n" ) ) )
        aText << wxS( "\n" );

    if( !aText.IsEmpty() )
        aText << wxS( "\n" );

    aText << aBlockText;
    block.m_Text = aBlockText;
    block.m_SentChars = aBlockText.length();
    block.m_Required = aRequired;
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
    aRequest.m_ProviderInputHasOmissions = true;
    aRequest.m_ProviderInputBlocks.push_back( std::move( block ) );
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

    nlohmann::json metadata = {
        { "tool_call_id", toUtf8String( aOriginal.m_ToolCallId ) },
        { "tool_name", toUtf8String( aOriginal.m_ToolName ) },
        { "board_state_version", contextVersionJson( aRequest.m_ContextVersion ) },
        { "counted_toward_context_limit", false }
    };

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
                "needed. It captures the current editor canvas without changing "
                "the view and takes no parameters. Use the dedicated board-layer "
                "visibility and viewport-navigation tools before capture when the "
                "live view must change. " );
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
        { "context_output_tokens", aRequest.m_ContextOutputTokens },
        { "context_output_token_limit", aRequest.m_ContextOutputTokenLimit },
        { "provider_input_has_omissions", aRequest.m_ProviderInputHasOmissions },
        { "input_breakdown",
          { { "system_prompt_chars",
              aRequest.m_SystemPromptOverride.length() },
            { "tool_catalog_chars", aRequest.m_ToolCatalogJson.length() },
            { "conversation_messages_chars",
              conversationMessagesChars( aRequest.m_ConversationMessages ) },
            { "compiled_user_input_chars",
              aRequest.m_CompiledUserMessageText.length() },
            { "tool_results",
              { { "chars", toolResultsChars( aRequest.m_ToolResults ) },
                { "counted_toward_context_limit", false } } },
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
    const size_t systemPromptChars = aRequest.m_SystemPromptOverride.length();
    const size_t toolCatalogChars = aRequest.m_ToolCatalogJson.length();
    const size_t immutableInputChars = systemPromptChars + toolCatalogChars;

    compiled.m_ContextCompiled = true;
    compiled.m_ImmutableProviderInputChars = immutableInputChars;
    compiled.m_DynamicProviderInputChars = 0;
    compiled.m_ContextEstimatedChars = 0;
    compiled.m_CompiledUserMessageText.Clear();
    compiled.m_PromptTraceJson.Clear();
    compiled.m_ProviderInputBlocks.clear();

    appendFixedInputTrace( compiled, wxS( "provider.system_prompt" ),
                           wxS( "agent_profile" ), systemPromptChars );
    appendFixedInputTrace( compiled, wxS( "provider.tool_catalog" ),
                           wxS( "tool_registry_projection" ),
                           toolCatalogChars );

    compiled.m_ContextSnapshot = aRequest.m_ContextSnapshot;

    compiled.m_ToolResults = aRequest.m_ToolResults;

    for( size_t ii = 0; ii < compiled.m_ToolResults.size(); ++ii )
    {
        appendToolResultTrace( compiled, aRequest.m_ToolResults.at( ii ),
                               compiled.m_ToolResults.at( ii ) );
    }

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

    for( const AI_PROVIDER_INPUT_BLOCK& memory : aRequest.m_RetrievedMemoryBlocks )
        appendOmittedBlockTrace( compiled, memory, wxS( "memory_requires_tool_call" ) );

    appendOmittedInputSummaryBlock( compiled, userContent );

    compiled.m_CompiledUserMessageText = userContent;
    const size_t dynamicInputChars =
            userContent.length()
            + conversationMessagesChars( compiled.m_ConversationMessages );
    compiled.m_DynamicProviderInputChars = dynamicInputChars;
    compiled.m_ContextEstimatedChars = immutableInputChars + dynamicInputChars;

    finalizePromptTrace( compiled );
    return compiled;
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
