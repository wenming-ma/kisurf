#include <kisurf/ai/ai_provider_input_compiler.h>

#include <nlohmann/json.hpp>

#include <algorithm>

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


size_t toolResultChars( const AI_TOOL_CALL_RECORD& aResult );


size_t modelMessageChars( const AI_MODEL_MESSAGE& aMessage )
{
    size_t chars = aMessage.m_Role.length() + aMessage.m_Text.length() + aMessage.m_Visual.m_DataUri.length();

    for( const AI_TOOL_CALL_RECORD& toolCall : aMessage.m_ToolCalls )
        chars += toolResultChars( toolCall );

    if( aMessage.m_ToolResult )
        chars += toolResultChars( *aMessage.m_ToolResult );

    return chars;
}


size_t modelMessagesChars(
        const std::vector<AI_MODEL_MESSAGE>& aMessages )
{
    size_t chars = 0;

    for( const AI_MODEL_MESSAGE& message : aMessages )
        chars += modelMessageChars( message );

    return chars;
}


size_t modelToolsChars( const std::vector<AI_MODEL_TOOL_DEFINITION>& aTools )
{
    size_t chars = 0;

    for( const AI_MODEL_TOOL_DEFINITION& tool : aTools )
    {
        chars += tool.m_Name.length() + tool.m_Description.length() + tool.m_ParametersSchemaJson.length();
    }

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


wxString modelToolResultContent( const AI_TOOL_CALL_RECORD& aToolCall,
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

    return fromUtf8String( envelope.dump() );
}


void appendModelToolResultMessages( std::vector<AI_MODEL_MESSAGE>&          aMessages,
                                    const std::vector<AI_TOOL_CALL_RECORD>& aToolResults,
                                    const AI_CONTEXT_VERSION&               aContextVersion )
{
    if( aToolResults.empty() )
        return;

    AI_MODEL_MESSAGE assistantMessage;
    assistantMessage.m_Role = wxS( "assistant" );
    assistantMessage.m_ToolCalls = aToolResults;
    aMessages.push_back( std::move( assistantMessage ) );

    for( const AI_TOOL_CALL_RECORD& toolResult : aToolResults )
    {
        AI_MODEL_MESSAGE toolMessage;
        toolMessage.m_Role = wxS( "tool" );
        toolMessage.m_Text = modelToolResultContent( toolResult, aContextVersion );
        toolMessage.m_ToolResult = toolResult;
        toolMessage.m_ToolResult->m_Visual = AI_VISUAL_SNAPSHOT();
        aMessages.push_back( std::move( toolMessage ) );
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

        AI_MODEL_MESSAGE imageMessage;
        imageMessage.m_Role = wxS( "user" );
        imageMessage.m_Text = imageLabel;
        imageMessage.m_Visual = toolResult.m_Visual;

        aMessages.push_back( std::move( imageMessage ) );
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


bool modelToolsContain( const std::vector<AI_MODEL_TOOL_DEFINITION>& aTools, const wxString& aToolName )
{
    for( const AI_MODEL_TOOL_DEFINITION& tool : aTools )
    {
        if( tool.m_Name == aToolName )
            return true;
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
              aRequest.m_Context.m_SystemPrompt.length() },
            { "history_summary_chars", aRequest.m_Context.m_HistorySummary.length() },
            { "tool_definition_chars", modelToolsChars( aRequest.m_Context.m_Tools ) },
            { "message_chars", modelMessagesChars( aRequest.m_Context.m_Messages ) },
            { "tool_results",
              { { "chars", toolResultsChars( aRequest.m_ToolResults ) }, { "counted_toward_context_limit", false } } },
            { "immutable_input_chars", aRequest.m_ImmutableProviderInputChars },
            { "dynamic_input_chars", aRequest.m_DynamicProviderInputChars },
            { "total_input_chars", aRequest.m_ContextEstimatedChars } } },
        { "blocks", std::move( blocks ) },
        { "omitted", std::move( omitted ) }
    };

    aRequest.m_PromptTraceJson = fromUtf8String( trace.dump() );
}
} // namespace


wxString AiBuildModelToolResultContent( const AI_TOOL_CALL_RECORD& aToolCall,
                                        const AI_CONTEXT_VERSION&  aContextVersion )
{
    return modelToolResultContent( aToolCall, aContextVersion );
}


void AiRefreshCompiledProviderInput( AI_PROVIDER_REQUEST& aRequest )
{
    aRequest.m_ProviderInputBlocks.erase( std::remove_if( aRequest.m_ProviderInputBlocks.begin(),
                                                          aRequest.m_ProviderInputBlocks.end(),
                                                          []( const AI_PROVIDER_INPUT_BLOCK& aBlock )
                                                          {
                                                              return aBlock.m_Kind == wxS( "fixed_provider_input" );
                                                          } ),
                                          aRequest.m_ProviderInputBlocks.end() );

    const size_t systemPromptChars = aRequest.m_Context.m_SystemPrompt.length();
    const size_t toolDefinitionChars = modelToolsChars( aRequest.m_Context.m_Tools );
    const size_t responseFormatChars = aRequest.m_Context.m_ResponseFormat.m_Name.length()
                                       + aRequest.m_Context.m_ResponseFormat.m_SchemaJson.length();

    aRequest.m_ImmutableProviderInputChars = systemPromptChars + toolDefinitionChars + responseFormatChars;
    aRequest.m_DynamicProviderInputChars =
            aRequest.m_Context.m_HistorySummary.length() + modelMessagesChars( aRequest.m_Context.m_Messages );
    aRequest.m_ContextEstimatedChars = aRequest.m_ImmutableProviderInputChars + aRequest.m_DynamicProviderInputChars;
    aRequest.m_ContextCompiled = true;

    appendFixedInputTrace( aRequest, wxS( "provider.system_prompt" ), wxS( "agent_profile" ), systemPromptChars );
    appendFixedInputTrace( aRequest, wxS( "provider.tools" ), wxS( "tool_registry_projection" ), toolDefinitionChars );

    if( !aRequest.m_Context.m_HistorySummary.IsEmpty() )
    {
        appendFixedInputTrace( aRequest, wxS( "provider.history_summary" ), wxS( "context_transform" ),
                               aRequest.m_Context.m_HistorySummary.length() );
    }

    finalizePromptTrace( aRequest );
}


AI_PROVIDER_REQUEST AiAppendProviderToolExchange( const AI_PROVIDER_REQUEST&              aRequest,
                                                  const std::vector<AI_TOOL_CALL_RECORD>& aCompletedToolCalls )
{
    AI_PROVIDER_REQUEST compiled = aRequest.m_ContextCompiled ? aRequest : AiCompileProviderInput( aRequest );

    if( aCompletedToolCalls.empty() )
        return compiled;

    appendModelToolResultMessages( compiled.m_Context.m_Messages, aCompletedToolCalls, compiled.m_ContextVersion );
    compiled.m_ToolResults.insert( compiled.m_ToolResults.end(), aCompletedToolCalls.begin(),
                                   aCompletedToolCalls.end() );

    for( const AI_TOOL_CALL_RECORD& toolCall : aCompletedToolCalls )
        appendToolResultTrace( compiled, toolCall, toolCall );

    AiRefreshCompiledProviderInput( compiled );
    return compiled;
}


AI_PROVIDER_REQUEST AiCompileProviderInput( const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_ContextCompiled )
        return aRequest;

    AI_PROVIDER_REQUEST compiled = aRequest;
    if( !compiled.m_Context.m_Tools.empty() )
    {
        compiled.m_Context.m_SystemPrompt
                << wxS( "\n\nKiSurf tool results: payload contains the tool-specific facts; "
                        "status and effect describe the outcome. On failure, error_code, message "
                        "and diagnostics describe what happened. board_changed reports live edits." );
    }

    const size_t systemPromptChars = compiled.m_Context.m_SystemPrompt.length();
    const size_t toolDefinitionChars = modelToolsChars( aRequest.m_Context.m_Tools );
    const size_t responseFormatChars = aRequest.m_Context.m_ResponseFormat.m_Name.length()
                                       + aRequest.m_Context.m_ResponseFormat.m_SchemaJson.length();
    const size_t immutableInputChars = systemPromptChars + toolDefinitionChars + responseFormatChars;

    compiled.m_ContextCompiled = true;
    compiled.m_ImmutableProviderInputChars = immutableInputChars;
    compiled.m_DynamicProviderInputChars = 0;
    compiled.m_ContextEstimatedChars = 0;
    compiled.m_PromptTraceJson.Clear();
    compiled.m_ProviderInputBlocks.clear();

    appendFixedInputTrace( compiled, wxS( "provider.system_prompt" ),
                           wxS( "agent_profile" ), systemPromptChars );
    appendFixedInputTrace( compiled, wxS( "provider.tools" ),
                           wxS( "tool_registry_projection" ), toolDefinitionChars );

    if( !compiled.m_Context.m_HistorySummary.IsEmpty() )
    {
        appendFixedInputTrace( compiled, wxS( "provider.history_summary" ), wxS( "context_transform" ),
                               compiled.m_Context.m_HistorySummary.length() );
    }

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
    else if( compiled.m_ContextSnapshot.HasContext()
             && compiled.m_RequestKind != AI_PROVIDER_REQUEST_KIND::NextActionDecision )
    {
        const wxString boardViewTool = boardViewToolName();
        const bool boardViewToolAvailable = modelToolsContain( compiled.m_Context.m_Tools, boardViewTool );
        const bool semanticObservationToolAvailable =
                isNextActionRequestKind( compiled.m_RequestKind )
                && modelToolsContain( compiled.m_Context.m_Tools, wxS( "observation_read" ) );

        if( !compiled.m_Context.m_Tools.empty() )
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

            if( boardViewToolAvailable && compiled.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
                contextAccessBlock << wxS( "Use kisurf_get_board_view to inspect the hidden attempt when board geometry matters. " );
            else if( boardViewToolAvailable )
                contextAccessBlock << boardViewToolInstruction();

            if( boardViewToolAvailable && !isNextActionRequestKind( compiled.m_RequestKind ) )
            {
                contextAccessBlock << wxS( "Use current-board query tools for item handles, "
                                           "counts, nets, layers, selection, and validation "
                                           "facts when a concrete edit or inspection task "
                                           "needs them. " );
            }
            else if( !boardViewToolAvailable && !semanticObservationToolAvailable )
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

    AI_MODEL_MESSAGE userMessage;
    userMessage.m_Role = wxS( "user" );
    userMessage.m_Text = userContent;

    if( compiled.m_IncludeContextSnapshotInPrompt )
        userMessage.m_Visual = compiled.m_ContextSnapshot.m_Visual;

    compiled.m_Context.m_Messages.push_back( std::move( userMessage ) );
    appendModelToolResultMessages( compiled.m_Context.m_Messages, compiled.m_ToolResults, compiled.m_ContextVersion );
    const size_t dynamicInputChars =
            compiled.m_Context.m_HistorySummary.length()
            + modelMessagesChars( compiled.m_Context.m_Messages );
    compiled.m_DynamicProviderInputChars = dynamicInputChars;
    compiled.m_ContextEstimatedChars = immutableInputChars + dynamicInputChars;

    finalizePromptTrace( compiled );
    return compiled;
}
