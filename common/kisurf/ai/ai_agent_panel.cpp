#include <kisurf/ai/ai_agent_panel.h>
#include <kisurf/ai/ai_agent_panel_semantic.h>
#include <kisurf/ai/ai_marshaled_tool_call_handler.h>
#include <kisurf/ai/ai_model_config.h>
#include <kisurf/ai/ai_model_settings_dialog_base.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_python_local_worker.h>
#include <kisurf/ai/ai_semantic_tool_call_handler.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_suggestion_operations.h>

#include <json_common.h>

#include <algorithm>
#include <chrono>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <wx/app.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/defs.h>
#include <wx/dirdlg.h>
#include <wx/html/htmlwin.h>
#include <wx/msgdlg.h>
#include <wx/notebook.h>
#include <wx/textdlg.h>
#include <wx/textctrl.h>
#include <wx/thread.h>

namespace
{
constexpr int CHAT_START_DEFER_MS = 50;


void registerChatRuntimeTools( AI_TOOL_REGISTRY& aRegistry, AI_TOOL_CALL_HANDLER& aHandler,
                               AI_ACTIVITY_LOG& aActivityLog,
                               AI_BOARD_VIEW_SERVICE*        aBoardViewService,
                               AI_BOARD_VIEW_TOOL::LIVE_CAPTURE aCaptureLiveView,
                               AI_SEMANTIC_UI_TREE_PROVIDER  aSemanticUiTreeProvider,
                               AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker,
                               AI_SEMANTIC_UI_ACTION_TOOL::RUN_ON_UI_THREAD aRunOnUiThread )
{
    if( aCaptureLiveView )
    {
        aRegistry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>(
                [capture = std::move( aCaptureLiveView ), run = aRunOnUiThread]()
                {
                    AI_BOARD_VIEW_RESULT result;
                    if( !run( [&] { result = capture(); } ) )
                    {
                        result.m_ErrorCode = wxS( "editor_unavailable" );
                        result.m_Message = wxS( "The editor is no longer available for capture." );
                    }
                    return result;
                } ) );
    }
    else
    {
        aRegistry.Register( std::make_unique<AI_BOARD_VIEW_TOOL>( aBoardViewService ) );
    }

    if( auto* viewControl =
                dynamic_cast<AI_BOARD_VIEW_CONTROL_SERVICE*>( aBoardViewService ) )
    {
        aRegistry.Register( std::make_unique<AI_BOARD_LAYER_VISIBILITY_TOOL>(
                viewControl ) );
        aRegistry.Register( std::make_unique<AI_BOARD_VIEWPORT_NAVIGATION_TOOL>(
                viewControl ) );
    }

    aRegistry.Register( std::make_unique<AI_EXECUTION_INSPECT_TOOL>( aActivityLog ) );

    aRegistry.Register( std::make_unique<AI_SEMANTIC_UI_ACTION_TOOL>(
            std::move( aSemanticUiTreeProvider ),
            std::move( aSemanticUiActionInvoker ), std::move( aRunOnUiThread ) ) );
    RegisterChatSessionRuntimeTools( aRegistry, aHandler );
}


wxString suggestionStatusText( AI_SUGGESTION_STATUS aStatus )
{
    switch( aStatus )
    {
    case AI_SUGGESTION_STATUS::Pending:
        return wxS( "Pending" );

    case AI_SUGGESTION_STATUS::Previewing:
        return wxS( "Previewing" );

    case AI_SUGGESTION_STATUS::Accepted:
        return wxS( "Accepted" );

    case AI_SUGGESTION_STATUS::Rejected:
        return wxS( "Rejected" );

    case AI_SUGGESTION_STATUS::Expired:
        return wxS( "Expired" );

    case AI_SUGGESTION_STATUS::Superseded:
        return wxS( "Superseded" );

    case AI_SUGGESTION_STATUS::Abandoned:
        return wxS( "Abandoned" );

    case AI_SUGGESTION_STATUS::Cancelled:
        return wxS( "Cancelled" );
    }

    return wxS( "Unknown" );
}


wxString observabilityKindText( AI_AGENT_OBSERVABILITY_KIND aKind )
{
    switch( aKind )
    {
    case AI_AGENT_OBSERVABILITY_KIND::UserInput:
        return wxS( "User" );

    case AI_AGENT_OBSERVABILITY_KIND::ModelInput:
        return wxS( "Input" );

    case AI_AGENT_OBSERVABILITY_KIND::ModelToolCall:
        return wxS( "Tool" );

    case AI_AGENT_OBSERVABILITY_KIND::ToolResult:
        return wxS( "Result" );

    case AI_AGENT_OBSERVABILITY_KIND::ModelOutput:
        return wxS( "Output" );

    case AI_AGENT_OBSERVABILITY_KIND::Suggestion:
        return wxS( "Suggestion" );

    case AI_AGENT_OBSERVABILITY_KIND::NextActionReplay:
        return wxS( "Replay" );

    case AI_AGENT_OBSERVABILITY_KIND::System:
        return wxS( "System" );
    }

    return wxS( "System" );
}


wxString htmlEscape( const wxString& aText )
{
    wxString escaped;

    for( wxUniChar ch : aText )
    {
        switch( ch.GetValue() )
        {
        case '&':
            escaped << wxS( "&amp;" );
            break;

        case '<':
            escaped << wxS( "&lt;" );
            break;

        case '>':
            escaped << wxS( "&gt;" );
            break;

        case '"':
            escaped << wxS( "&quot;" );
            break;

        case '\'':
            escaped << wxS( "&#39;" );
            break;

        case '\n':
            escaped << wxS( "<br>" );
            break;

        case '\r':
            break;

        default:
            escaped << ch;
            break;
        }
    }

    return escaped;
}


std::string toUtf8String( const wxString& aText );
wxString fromUtf8String( const std::string& aText );


wxString timelineKindLabel( AI_AGENT_TIMELINE_ITEM_KIND aKind )
{
    switch( aKind )
    {
    case AI_AGENT_TIMELINE_ITEM_KIND::User:
        return wxS( "You" );

    case AI_AGENT_TIMELINE_ITEM_KIND::Reasoning:
        return wxS( "Thinking" );

    case AI_AGENT_TIMELINE_ITEM_KIND::Tool:
        return wxS( "Tool" );

    case AI_AGENT_TIMELINE_ITEM_KIND::System:
        return wxS( "System" );

    case AI_AGENT_TIMELINE_ITEM_KIND::Assistant:
        return wxS( "Agent" );
    }

    return wxS( "Agent" );
}


wxString timelineBandColor( AI_AGENT_TIMELINE_ITEM_KIND aKind )
{
    if( aKind == AI_AGENT_TIMELINE_ITEM_KIND::User )
        return wxS( "#f6f7f9" );

    if( aKind == AI_AGENT_TIMELINE_ITEM_KIND::System )
        return wxS( "#fff8eb" );

    return wxS( "#ffffff" );
}


wxString timelineStatusLabel( AI_AGENT_TIMELINE_ITEM_STATUS aStatus )
{
    switch( aStatus )
    {
    case AI_AGENT_TIMELINE_ITEM_STATUS::Streaming:
        return wxS( "Thinking" );

    case AI_AGENT_TIMELINE_ITEM_STATUS::Running:
        return wxS( "Running" );

    case AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded:
        return wxS( "Completed" );

    case AI_AGENT_TIMELINE_ITEM_STATUS::Failed:
        return wxS( "Failed" );

    case AI_AGENT_TIMELINE_ITEM_STATUS::Stopped:
        return wxS( "Stopped" );

    case AI_AGENT_TIMELINE_ITEM_STATUS::Complete:
        return wxS( "Completed" );
    }

    return wxS( "Completed" );
}


wxString timelineStatusColor( AI_AGENT_TIMELINE_ITEM_STATUS aStatus )
{
    if( aStatus == AI_AGENT_TIMELINE_ITEM_STATUS::Failed
        || aStatus == AI_AGENT_TIMELINE_ITEM_STATUS::Stopped )
    {
        return wxS( "#b42318" );
    }

    if( aStatus == AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded )
        return wxS( "#16794b" );

    return wxS( "#667085" );
}


bool isProviderPlaceholderText( const wxString& aText )
{
    return aText.IsEmpty() || aText == wxS( "Tool call requested." );
}


wxString timelineEventItemId( uint64_t aRequestId, const wxString& aKind,
                              size_t aOrdinal )
{
    return wxString::Format( wxS( "r%llu-%s-%llu" ),
                             static_cast<unsigned long long>( aRequestId ),
                             aKind,
                             static_cast<unsigned long long>( aOrdinal ) );
}


size_t timelineKindCount( const std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
                          uint64_t aRequestId,
                          AI_AGENT_TIMELINE_ITEM_KIND aKind )
{
    return static_cast<size_t>( std::count_if(
            aItems.begin(), aItems.end(),
            [aRequestId, aKind]( const AI_AGENT_TIMELINE_ITEM& aItem )
            {
                return aItem.m_RequestId == aRequestId && aItem.m_Kind == aKind;
            } ) );
}


AI_AGENT_TIMELINE_ITEM* activeTimelineItem(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        uint64_t aRequestId, AI_AGENT_TIMELINE_ITEM_KIND aKind )
{
    for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
    {
        if( it->m_RequestId == aRequestId && it->m_Kind == aKind
            && it->m_Status == AI_AGENT_TIMELINE_ITEM_STATUS::Streaming )
        {
            return &*it;
        }
    }

    return nullptr;
}


AI_AGENT_TIMELINE_ITEM* appendStreamingTimelineItem(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        uint64_t aRequestId, AI_AGENT_TIMELINE_ITEM_KIND aKind,
        const wxString& aText )
{
    AI_AGENT_TIMELINE_ITEM item;
    item.m_RequestId = aRequestId;
    item.m_Kind = aKind;
    item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Streaming;
    item.m_Title = timelineKindLabel( aKind );
    item.m_Text = aText;
    item.m_Expanded = aKind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning;
    item.m_Id = timelineEventItemId(
            aRequestId,
            aKind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning
                    ? wxString( wxS( "reasoning" ) )
                    : wxString( wxS( "assistant" ) ),
            timelineKindCount( aItems, aRequestId, aKind ) + 1 );
    aItems.push_back( std::move( item ) );
    return &aItems.back();
}


void finalizeStreamingTimelineItems(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems, uint64_t aRequestId )
{
    for( AI_AGENT_TIMELINE_ITEM& item : aItems )
    {
        if( item.m_RequestId != aRequestId
            || item.m_Status != AI_AGENT_TIMELINE_ITEM_STATUS::Streaming )
        {
            continue;
        }

        item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;

        if( item.m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning )
            item.m_Expanded = false;
    }
}


AI_AGENT_TIMELINE_ITEM* timelineToolItem(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        uint64_t aRequestId, const wxString& aToolCallId )
{
    for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
    {
        if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool
            && it->m_RequestId == aRequestId
            && it->m_ToolCallId == aToolCallId )
        {
            return &*it;
        }
    }

    return nullptr;
}


AI_AGENT_TIMELINE_ITEM* timelineProviderRoundItem(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        uint64_t aRequestId, size_t aProviderRound )
{
    for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
    {
        if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning
            && it->m_RequestId == aRequestId
            && it->m_ProviderRound == aProviderRound )
        {
            return &*it;
        }
    }

    return nullptr;
}


wxString timelineElapsedLabel( uint64_t aMilliseconds )
{
    if( aMilliseconds < 1000 )
    {
        return wxString::Format( wxS( "%llu ms" ),
                                 static_cast<unsigned long long>( aMilliseconds ) );
    }

    return wxString::Format( wxS( "%.1f s" ),
                             static_cast<double>( aMilliseconds ) / 1000.0 );
}


std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


std::optional<nlohmann::json> parseEntryDetails( const wxString& aDetailsJson )
{
    if( aDetailsJson.IsEmpty() )
        return std::nullopt;

    nlohmann::json details =
            nlohmann::json::parse( toUtf8String( aDetailsJson ), nullptr, false );

    if( details.is_discarded() || !details.is_object() )
        return std::nullopt;

    return details;
}


wxString jsonStringField( const nlohmann::json& aJson, const char* aName )
{
    auto it = aJson.find( aName );
    return it != aJson.end() && it->is_string()
           ? fromUtf8String( it->get<std::string>() )
           : wxString();
}


wxString jsonIntFieldText( const nlohmann::json& aJson, const char* aName )
{
    auto it = aJson.find( aName );
    return it != aJson.end() && it->is_number_integer()
           ? wxString::Format( wxS( "%lld" ), it->get<long long>() )
           : wxString();
}


wxString jsonBoolFieldText( const nlohmann::json& aJson, const char* aName )
{
    auto it = aJson.find( aName );

    if( it == aJson.end() || !it->is_boolean() )
        return wxString();

    return it->get<bool>() ? wxString( wxS( "true" ) )
                           : wxString( wxS( "false" ) );
}


wxString compactJsonText( const wxString& aText )
{
    if( aText.IsEmpty() )
        return wxString();

    nlohmann::json value = nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( value.is_discarded() )
        return aText;

    return fromUtf8String( value.dump() );
}


void appendDetailLine( wxString& aText, const wxString& aLine )
{
    if( aLine.IsEmpty() )
        return;

    if( !aText.IsEmpty() )
        aText << wxS( "\n" );

    aText << aLine;
}


void appendDetailField( wxString& aLine, const wxString& aName,
                        const wxString& aValue )
{
    if( aValue.IsEmpty() )
        return;

    aLine << wxS( " " ) << aName << wxS( "=" ) << aValue;
}


void appendPayloadLine( wxString& aText, const wxString& aName,
                        const wxString& aValue )
{
    if( aValue.IsEmpty() )
        return;

    appendDetailLine( aText, aName + wxS( ": " ) + compactJsonText( aValue ) );
}


wxString modelInputDetailLine( const nlohmann::json& aDetails )
{
    wxString line = wxS( "details:" );
    appendDetailField( line, wxS( "request" ),
                       jsonIntFieldText( aDetails, "request_id" ) );
    appendDetailField( line, wxS( "editor" ),
                       jsonStringField( aDetails, "editor" ) );

    auto contextIt = aDetails.find( "context" );

    if( contextIt != aDetails.end() && contextIt->is_object() )
    {
        appendDetailField( line, wxS( "selected" ),
                           jsonIntFieldText( *contextIt, "selected_count" ) );
        appendDetailField( line, wxS( "visible" ),
                           jsonIntFieldText( *contextIt, "visible_count" ) );
        appendDetailField( line, wxS( "anchors" ),
                           jsonIntFieldText( *contextIt, "anchor_count" ) );
        appendDetailField( line, wxS( "panels" ),
                           jsonIntFieldText( *contextIt, "panel_state_count" ) );
        appendDetailField( line, wxS( "tool_state" ),
                           jsonStringField( *contextIt, "tool_state_kind" ) );

        auto visualIt = contextIt->find( "visual" );

        if( visualIt != contextIt->end() && visualIt->is_object() )
        {
            wxString visual = jsonStringField( *visualIt, "source" );
            wxString width = jsonIntFieldText( *visualIt, "width_px" );
            wxString height = jsonIntFieldText( *visualIt, "height_px" );

            if( !visual.IsEmpty() && !width.IsEmpty() && !height.IsEmpty() )
                visual << wxS( " " ) << width << wxS( "x" ) << height;

            appendDetailField( line, wxS( "visual" ), visual );
        }
    }

    appendDetailField( line, wxS( "tool_results" ),
                       jsonIntFieldText( aDetails, "tool_results_count" ) );
    return line == wxS( "details:" ) ? wxString() : line;
}


wxString activityDetailLine( const nlohmann::json& aDetails )
{
    wxString line = wxS( "details:" );
    appendDetailField( line, wxS( "request" ),
                       jsonIntFieldText( aDetails, "request_id" ) );
    appendDetailField( line, wxS( "kind" ),
                       jsonStringField( aDetails, "kind" ) );
    appendDetailField( line, wxS( "action" ),
                       jsonStringField( aDetails, "action" ) );
    appendDetailField( line, wxS( "allowed" ),
                       jsonBoolFieldText( aDetails, "allowed" ) );
    appendDetailField( line, wxS( "executed" ),
                       jsonBoolFieldText( aDetails, "executed" ) );
    appendDetailField( line, wxS( "error" ),
                       jsonStringField( aDetails, "error_code" ) );
    return line == wxS( "details:" ) ? wxString() : line;
}


wxString activityPayloadLines( const nlohmann::json& aDetails )
{
    wxString text;
    appendPayloadLine( text, wxS( "arguments" ),
                       jsonStringField( aDetails, "arguments_json" ) );
    appendPayloadLine( text, wxS( "result" ),
                       jsonStringField( aDetails, "result_json" ) );
    appendPayloadLine( text, wxS( "message" ),
                       jsonStringField( aDetails, "message" ) );
    return text;
}


wxString toolCallDebugLine( const nlohmann::json& aToolCall )
{
    wxString line = wxS( "tool call:" );
    wxString id = jsonStringField( aToolCall, "id" );
    wxString name = jsonStringField( aToolCall, "name" );

    if( !id.IsEmpty() )
        line << wxS( " " ) << id;

    if( !name.IsEmpty() )
        line << wxS( " " ) << name;

    appendDetailField( line, wxS( "allowed" ),
                       jsonBoolFieldText( aToolCall, "allowed" ) );
    appendDetailField( line, wxS( "executed" ),
                       jsonBoolFieldText( aToolCall, "executed" ) );
    return line == wxS( "tool call:" ) ? wxString() : line;
}


void appendToolCallDebugLines( wxString& aText, const nlohmann::json& aToolCall )
{
    appendDetailLine( aText, toolCallDebugLine( aToolCall ) );
    appendPayloadLine( aText, wxS( "arguments" ),
                       jsonStringField( aToolCall, "arguments_json" ) );
    appendPayloadLine( aText, wxS( "result" ),
                       jsonStringField( aToolCall, "result_json" ) );
    appendPayloadLine( aText, wxS( "message" ),
                       jsonStringField( aToolCall, "message" ) );
    appendPayloadLine( aText, wxS( "error" ),
                       jsonStringField( aToolCall, "error_code" ) );
}


wxString modelOutputDetailLine( const nlohmann::json& aDetails )
{
    wxString line = wxS( "details:" );
    appendDetailField( line, wxS( "request" ),
                       jsonIntFieldText( aDetails, "request_id" ) );
    appendDetailField( line, wxS( "body_length" ),
                       jsonIntFieldText( aDetails, "body_length" ) );
    appendDetailField( line, wxS( "tool_calls" ),
                       jsonIntFieldText( aDetails, "tool_call_count" ) );
    appendDetailField( line, wxS( "cancelled" ),
                       jsonBoolFieldText( aDetails, "cancelled" ) );
    return line == wxS( "details:" ) ? wxString() : line;
}


wxString modelOutputPayloadLines( const nlohmann::json& aDetails )
{
    wxString text;
    appendPayloadLine( text, wxS( "body" ), jsonStringField( aDetails, "body" ) );

    auto toolCallsIt = aDetails.find( "tool_calls" );

    if( toolCallsIt != aDetails.end() && toolCallsIt->is_array() )
    {
        for( const nlohmann::json& toolCall : *toolCallsIt )
        {
            if( toolCall.is_object() )
                appendToolCallDebugLines( text, toolCall );
        }
    }

    return text;
}


wxString observabilityDetailLine( const AI_AGENT_OBSERVABILITY_ENTRY& aEntry )
{
    std::optional<nlohmann::json> details = parseEntryDetails( aEntry.m_DetailsJson );

    if( !details )
        return wxString();

    wxString text;

    switch( aEntry.m_Kind )
    {
    case AI_AGENT_OBSERVABILITY_KIND::ModelInput:
        return modelInputDetailLine( *details );

    case AI_AGENT_OBSERVABILITY_KIND::ModelOutput:
        appendDetailLine( text, modelOutputDetailLine( *details ) );
        appendDetailLine( text, modelOutputPayloadLines( *details ) );
        return text;

    case AI_AGENT_OBSERVABILITY_KIND::UserInput:
    case AI_AGENT_OBSERVABILITY_KIND::ModelToolCall:
    case AI_AGENT_OBSERVABILITY_KIND::ToolResult:
    case AI_AGENT_OBSERVABILITY_KIND::System:
        appendDetailLine( text, activityDetailLine( *details ) );
        appendDetailLine( text, activityPayloadLines( *details ) );
        return text;

    case AI_AGENT_OBSERVABILITY_KIND::Suggestion:
        return wxString();

    case AI_AGENT_OBSERVABILITY_KIND::NextActionReplay:
        return aEntry.m_DetailsJson;
    }

    return wxString();
}


wxString compactObservabilitySummary(
        const std::vector<AI_AGENT_OBSERVABILITY_ENTRY>& aEntries,
        size_t aMaxLines )
{
    wxString summary;

    if( aEntries.empty() || aMaxLines == 0 )
        return summary;

    const size_t start = aEntries.size() > aMaxLines ? aEntries.size() - aMaxLines
                                                     : 0;

    for( size_t ii = start; ii < aEntries.size(); ++ii )
    {
        const AI_AGENT_OBSERVABILITY_ENTRY& entry = aEntries[ii];

        if( !summary.IsEmpty() )
            summary << wxS( "\n" );

        summary << wxS( "#" ) << entry.m_Sequence << wxS( " " )
                << observabilityKindText( entry.m_Kind ) << wxS( ": " )
                << entry.m_Title;

        if( !entry.m_Summary.IsEmpty() )
            summary << wxS( " - " ) << entry.m_Summary;
    }

    return summary;
}


AI_SEMANTIC_UI_ACTION_RESULT semanticActionError( wxString aCode, wxString aMessage )
{
    AI_SEMANTIC_UI_ACTION_RESULT result;
    result.m_Success = false;
    result.m_ErrorCode = std::move( aCode );
    result.m_Message = RedactSemanticUiText( aMessage );
    return result;
}


AI_SEMANTIC_UI_ACTION_RESULT semanticActionOk( wxString aFocusedNode = wxEmptyString )
{
    AI_SEMANTIC_UI_ACTION_RESULT result;
    result.m_Success = true;
    result.m_FocusedNodeId = std::move( aFocusedNode );
    return result;
}


constexpr std::array<AI_MODEL_PROVIDER_KIND, 2> MODEL_PROVIDER_ORDER = {
    { AI_MODEL_PROVIDER_KIND::OpenAiCompatible,
      AI_MODEL_PROVIDER_KIND::AnthropicCompatible }
};


int selectionForProviderKind( AI_MODEL_PROVIDER_KIND aKind )
{
    for( size_t ii = 0; ii < MODEL_PROVIDER_ORDER.size(); ++ii )
    {
        if( MODEL_PROVIDER_ORDER[ii] == aKind )
            return static_cast<int>( ii );
    }

    return 0;
}


AI_MODEL_PROVIDER_KIND providerKindForSelection( int aSelection )
{
    if( aSelection >= 0
        && static_cast<size_t>( aSelection ) < MODEL_PROVIDER_ORDER.size() )
    {
        return MODEL_PROVIDER_ORDER[static_cast<size_t>( aSelection )];
    }

    return AI_MODEL_PROVIDER_KIND::OpenAiCompatible;
}


class AI_MODEL_SETTINGS_DIALOG : public AI_MODEL_SETTINGS_DIALOG_BASE
{
public:
    AI_MODEL_SETTINGS_DIALOG( wxWindow* aParent, AI_MODEL_CONFIG aConfig ) :
            AI_MODEL_SETTINGS_DIALOG_BASE( aParent ),
            m_Config( std::move( aConfig ) )
    {
        m_Config.Normalize();

        for( AI_MODEL_PROVIDER_KIND kind : MODEL_PROVIDER_ORDER )
            m_ProviderChoice->Append( AiModelProviderKindLabel( kind ) );

        const AI_MODEL_PROFILE* activeProfile = m_Config.ActiveProfile();

        if( activeProfile )
        {
            auto it = std::find_if(
                    m_Config.m_Profiles.begin(), m_Config.m_Profiles.end(),
                    [&]( const AI_MODEL_PROFILE& aProfile )
                    {
                        return aProfile.m_Id == activeProfile->m_Id;
                    } );

            if( it != m_Config.m_Profiles.end() )
            {
                m_SelectedProfile = static_cast<size_t>(
                        std::distance( m_Config.m_Profiles.begin(), it ) );
            }
        }

        refreshProfileChoice();
        loadSelectedProfile();

        m_ProfileChoice->Bind( wxEVT_CHOICE, [this]( wxCommandEvent& )
        {
            const int selected = m_ProfileChoice->GetSelection();

            if( selected < 0
                || static_cast<size_t>( selected ) >= m_Config.m_Profiles.size() )
            {
                return;
            }

            saveSelectedProfile();
            m_SelectedProfile = static_cast<size_t>( selected );
            m_Config.m_ActiveProfileId =
                    m_Config.m_Profiles[m_SelectedProfile].m_Id;
            loadSelectedProfile();
        } );

        m_ProviderChoice->Bind( wxEVT_CHOICE, [this]( wxCommandEvent& )
        {
            const AI_MODEL_PROVIDER_KIND selected =
                    providerKindForSelection( m_ProviderChoice->GetSelection() );
            AI_MODEL_PROFILE& profile = m_Config.m_Profiles[m_SelectedProfile];

            if( selected != profile.m_ProviderKind )
            {
                profile.m_ProviderKind = selected;
                m_ApiKey->Clear();
            }
        } );

        m_NewProfileButton->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& )
        {
            saveSelectedProfile();

            const wxString suggestedName =
                    wxString::Format( _( "Profile %zu" ),
                                      m_Config.m_Profiles.size() + 1 );
            wxTextEntryDialog nameDialog(
                    this, _( "Enter a name for the model profile." ),
                    _( "New Model Profile" ), suggestedName );

            if( nameDialog.ShowModal() != wxID_OK )
                return;

            wxString profileName = nameDialog.GetValue();
            profileName.Trim( true ).Trim( false );

            if( profileName.IsEmpty() )
                return;

            AI_MODEL_PROFILE profile = AiDefaultModelProfile();
            profile.m_Id = AiCreateModelProfileId();
            profile.m_Name = profileName;
            profile.m_ApiKey.Clear();
            profile.Normalize();

            m_Config.m_Profiles.push_back( std::move( profile ) );
            m_SelectedProfile = m_Config.m_Profiles.size() - 1;
            m_Config.m_ActiveProfileId =
                    m_Config.m_Profiles[m_SelectedProfile].m_Id;
            refreshProfileChoice();
            loadSelectedProfile();
        } );

        m_DeleteProfileButton->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& )
        {
            if( m_Config.m_Profiles.size() <= 1 )
                return;

            m_Config.m_Profiles.erase(
                    m_Config.m_Profiles.begin()
                    + static_cast<std::ptrdiff_t>( m_SelectedProfile ) );
            m_SelectedProfile = std::min( m_SelectedProfile,
                                          m_Config.m_Profiles.size() - 1 );
            m_Config.m_ActiveProfileId =
                    m_Config.m_Profiles[m_SelectedProfile].m_Id;
            refreshProfileChoice();
            loadSelectedProfile();
        } );

        SetMinSize( FromDIP( wxSize( 520, -1 ) ) );
        GetSizer()->Fit( this );
        Layout();
    }

    AI_MODEL_CONFIG Config()
    {
        saveSelectedProfile();
        m_Config.m_ActiveProfileId =
                m_Config.m_Profiles[m_SelectedProfile].m_Id;
        m_Config.Normalize();
        return m_Config;
    }

private:
    void refreshProfileChoice()
    {
        m_ProfileChoice->Clear();

        for( const AI_MODEL_PROFILE& profile : m_Config.m_Profiles )
            m_ProfileChoice->Append( profile.m_Name );

        m_ProfileChoice->SetSelection( static_cast<int>( m_SelectedProfile ) );
        m_DeleteProfileButton->Enable( m_Config.m_Profiles.size() > 1 );
    }

    void loadSelectedProfile()
    {
        if( m_SelectedProfile >= m_Config.m_Profiles.size() )
            return;

        const AI_MODEL_PROFILE& profile =
                m_Config.m_Profiles[m_SelectedProfile];

        m_ProviderChoice->SetSelection(
                selectionForProviderKind( profile.m_ProviderKind ) );
        m_BaseUrl->SetValue( profile.m_BaseUrl );
        m_Model->SetValue( profile.m_Model );
        m_ApiKey->SetValue( profile.m_ApiKey );
        m_ContextLength->SetHint( _( "Automatic (200,000 if unavailable)" ) );
        m_ContextLength->SetValue( profile.m_ContextLengthTokens
                ? wxString::Format( wxS( "%llu" ), static_cast<unsigned long long>( profile.m_ContextLengthTokens ) )
                : wxString() );
        m_DeleteProfileButton->Enable( m_Config.m_Profiles.size() > 1 );
    }

    void saveSelectedProfile()
    {
        if( m_SelectedProfile >= m_Config.m_Profiles.size() )
            return;

        AI_MODEL_PROFILE& profile = m_Config.m_Profiles[m_SelectedProfile];
        profile.m_ProviderKind =
                providerKindForSelection( m_ProviderChoice->GetSelection() );
        profile.m_BaseUrl = m_BaseUrl->GetValue();
        profile.m_Model = m_Model->GetValue();
        profile.m_ApiKey = m_ApiKey->GetValue();

        unsigned long long contextLength = 0;

        if( m_ContextLength->GetValue().empty() )
            profile.m_ContextLengthTokens = 0;
        else if( m_ContextLength->GetValue().ToULongLong( &contextLength ) )
        {
            profile.m_ContextLengthTokens =
                    static_cast<size_t>( contextLength );
        }

        profile.Normalize();
        m_ProfileChoice->SetString(
                static_cast<unsigned int>( m_SelectedProfile ), profile.m_Name );
    }

    AI_MODEL_CONFIG m_Config;
    size_t          m_SelectedProfile = 0;
};
} // namespace


wxString AiAgentWorkspaceContextTitle( AI_AGENT_WORKSPACE_CONTEXT_KIND aMode )
{
    switch( aMode )
    {
    case AI_AGENT_WORKSPACE_CONTEXT_KIND::General:
        return wxS( "General" );

    case AI_AGENT_WORKSPACE_CONTEXT_KIND::Routing:
        return wxS( "Routing" );

    case AI_AGENT_WORKSPACE_CONTEXT_KIND::ViaPlacement:
        return wxS( "Via placement" );

    case AI_AGENT_WORKSPACE_CONTEXT_KIND::FootprintPlacement:
        return wxS( "Footprint placement" );

    case AI_AGENT_WORKSPACE_CONTEXT_KIND::ZoneCreation:
        return wxS( "Zone creation" );
    case AI_AGENT_WORKSPACE_CONTEXT_KIND::ShapeCreation:
        return wxS( "Graphic placement" );

    case AI_AGENT_WORKSPACE_CONTEXT_KIND::SelectionEdit:
        return wxS( "Selection edit" );
    }

    return wxS( "General" );
}


AI_AGENT_WORKSPACE_CONTEXT_KIND AiAgentWorkspaceContextForToolState( AI_TOOL_STATE_KIND aKind )
{
    switch( aKind )
    {
    case AI_TOOL_STATE_KIND::RoutingTrack:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::Routing;

    case AI_TOOL_STATE_KIND::PlacingVia:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::ViaPlacement;

    case AI_TOOL_STATE_KIND::PlacingFootprint:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::FootprintPlacement;

    case AI_TOOL_STATE_KIND::DrawingZone:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::ZoneCreation;
    case AI_TOOL_STATE_KIND::DrawingShape:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::ShapeCreation;

    case AI_TOOL_STATE_KIND::MovingSelection:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::SelectionEdit;

    case AI_TOOL_STATE_KIND::Unknown:
    case AI_TOOL_STATE_KIND::Idle:
    case AI_TOOL_STATE_KIND::Selecting:
        return AI_AGENT_WORKSPACE_CONTEXT_KIND::General;
    }

    return AI_AGENT_WORKSPACE_CONTEXT_KIND::General;
}


std::vector<AI_AGENT_TIMELINE_ITEM> AiAgentTimelineItemsFromMessages(
        const std::vector<AI_AGENT_MESSAGE>& aMessages )
{
    std::vector<AI_AGENT_TIMELINE_ITEM> items;
    size_t ordinal = 0;

    for( const AI_AGENT_MESSAGE& message : aMessages )
    {
        if( ( message.m_Role == wxS( "user" ) || message.m_Role == wxS( "assistant" )
              || message.m_Role == wxS( "runtime" ) ) && !message.m_Text.IsEmpty() )
        {
            AI_AGENT_TIMELINE_ITEM item;
            item.m_Id = wxString::Format( wxS( "history-%llu" ),
                                         static_cast<unsigned long long>( ++ordinal ) );
            item.m_Kind = message.m_Role == wxS( "user" )
                                  ? AI_AGENT_TIMELINE_ITEM_KIND::User
                                  : AI_AGENT_TIMELINE_ITEM_KIND::Assistant;
            if( message.m_Role == wxS( "runtime" ) )
                item.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::System;
            item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
            item.m_Title = timelineKindLabel( item.m_Kind );
            item.m_Text = message.m_Text;
            items.push_back( std::move( item ) );
        }

        for( const AI_TOOL_CALL_RECORD& toolCall : message.m_ToolCalls )
        {
            AI_AGENT_TIMELINE_ITEM toolItem;
            toolItem.m_Id = wxString::Format(
                    wxS( "history-tool-%llu" ),
                    static_cast<unsigned long long>( ++ordinal ) );
            toolItem.m_RequestId = toolCall.m_RequestId;
            toolItem.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::Tool;
            toolItem.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Running;
            toolItem.m_Title = toolCall.m_ToolName.IsEmpty() ? wxString( wxS( "Unknown tool" ) ) : toolCall.m_ToolName;
            toolItem.m_ToolCallId = toolCall.m_ToolCallId;
            items.push_back( std::move( toolItem ) );
        }

        if( message.m_Role == wxS( "tool" ) && message.m_ToolResult )
        {
            const AI_TOOL_CALL_RECORD& result = *message.m_ToolResult;
            AI_AGENT_TIMELINE_ITEM*    item = timelineToolItem( items, result.m_RequestId, result.m_ToolCallId );

            if( !item )
            {
                AI_AGENT_TIMELINE_ITEM toolItem;
                toolItem.m_Id =
                        wxString::Format( wxS( "history-tool-%llu" ), static_cast<unsigned long long>( ++ordinal ) );
                toolItem.m_RequestId = result.m_RequestId;
                toolItem.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::Tool;
                toolItem.m_Title = result.m_ToolName.IsEmpty() ? wxString( wxS( "Unknown tool" ) ) : result.m_ToolName;
                toolItem.m_ToolCallId = result.m_ToolCallId;
            items.push_back( std::move( toolItem ) );
            item = &items.back();
        }
            const bool succeeded = result.m_Allowed
                    && result.m_Executed;
            item->m_Status = succeeded ? AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded
                                       : AI_AGENT_TIMELINE_ITEM_STATUS::Failed;
        }
    }

    return items;
}


std::vector<AI_AGENT_TIMELINE_ITEM> AiAgentTimelineItemsAfterEvent(
        std::vector<AI_AGENT_TIMELINE_ITEM> aItems,
        const AI_RUNTIME_STREAM_EVENT& aEvent )
{
    switch( aEvent.m_Kind )
    {
    case AI_RUNTIME_STREAM_EVENT_KIND::RequestStarted:
        break;

    case AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundStarted:
    {
        AI_AGENT_TIMELINE_ITEM* item = appendStreamingTimelineItem(
                aItems, aEvent.m_RequestId,
                AI_AGENT_TIMELINE_ITEM_KIND::Reasoning, wxString() );
        item->m_ProviderRound = aEvent.m_ProviderRound;
        item->m_Title = wxS( "Thinking" );
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ProviderFirstOutput:
    {
        if( AI_AGENT_TIMELINE_ITEM* item = timelineProviderRoundItem(
                    aItems, aEvent.m_RequestId, aEvent.m_ProviderRound ) )
        {
            item->m_FirstOutputMilliseconds = aEvent.m_ElapsedMilliseconds;
        }
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundFinished:
    {
        AI_AGENT_TIMELINE_ITEM* item = timelineProviderRoundItem(
                aItems, aEvent.m_RequestId, aEvent.m_ProviderRound );

        if( !item )
        {
            AI_RUNTIME_STREAM_EVENT started = aEvent;
            started.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundStarted;
            aItems = AiAgentTimelineItemsAfterEvent( std::move( aItems ), started );
            item = &aItems.back();
        }

        item->m_ElapsedMilliseconds = aEvent.m_ElapsedMilliseconds;
        item->m_ProviderRetryCount = aEvent.m_ProviderRetryCount;
        switch( aEvent.m_Response.m_Outcome )
        {
        case AI_PROVIDER_OUTCOME::Failed:    item->m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Failed; break;
        case AI_PROVIDER_OUTCOME::Cancelled: item->m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Stopped; break;
        case AI_PROVIDER_OUTCOME::Completed: item->m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete; break;
        }

        if( item->m_Text.IsEmpty() )
            item->m_Expanded = false;
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ReasoningDelta:
    {
        if( aEvent.m_TextDelta.IsEmpty() )
            break;

        if( AI_AGENT_TIMELINE_ITEM* text = activeTimelineItem(
                    aItems, aEvent.m_RequestId,
                    AI_AGENT_TIMELINE_ITEM_KIND::Assistant ) )
        {
            text->m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
        }

        AI_AGENT_TIMELINE_ITEM* reasoning = activeTimelineItem(
                aItems, aEvent.m_RequestId,
                AI_AGENT_TIMELINE_ITEM_KIND::Reasoning );

        if( reasoning )
            reasoning->m_Text << aEvent.m_TextDelta;
        else
            appendStreamingTimelineItem( aItems, aEvent.m_RequestId,
                                         AI_AGENT_TIMELINE_ITEM_KIND::Reasoning,
                                         aEvent.m_TextDelta );
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::TextDelta:
    {
        if( aEvent.m_TextDelta.IsEmpty() )
            break;

        if( AI_AGENT_TIMELINE_ITEM* reasoning = activeTimelineItem(
                    aItems, aEvent.m_RequestId,
                    AI_AGENT_TIMELINE_ITEM_KIND::Reasoning ) )
        {
            reasoning->m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
            reasoning->m_Expanded = false;
        }

        AI_AGENT_TIMELINE_ITEM* text = activeTimelineItem(
                aItems, aEvent.m_RequestId,
                AI_AGENT_TIMELINE_ITEM_KIND::Assistant );

        if( text )
            text->m_Text << aEvent.m_TextDelta;
        else
            appendStreamingTimelineItem( aItems, aEvent.m_RequestId,
                                         AI_AGENT_TIMELINE_ITEM_KIND::Assistant,
                                         aEvent.m_TextDelta );
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ProviderResponse:
    {
        if( aEvent.m_Response.m_Outcome != AI_PROVIDER_OUTCOME::Completed )
            break;

        if( !aEvent.m_Response.m_Reasoning.IsEmpty() )
        {
            AI_AGENT_TIMELINE_ITEM* reasoning = activeTimelineItem(
                    aItems, aEvent.m_RequestId,
                    AI_AGENT_TIMELINE_ITEM_KIND::Reasoning );

            if( !reasoning )
            {
                for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
                {
                    if( it->m_RequestId != aEvent.m_RequestId )
                        continue;

                    if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool )
                        break;

                    if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning
                        && it->m_Text == aEvent.m_Response.m_Reasoning )
                    {
                        reasoning = &*it;
                        break;
                    }
                }
            }

            if( reasoning )
                reasoning->m_Text = aEvent.m_Response.m_Reasoning;
            else
                appendStreamingTimelineItem(
                        aItems, aEvent.m_RequestId,
                        AI_AGENT_TIMELINE_ITEM_KIND::Reasoning,
                        aEvent.m_Response.m_Reasoning );
        }

        if( !isProviderPlaceholderText( aEvent.m_Response.m_Body ) )
        {
            AI_AGENT_TIMELINE_ITEM* text = activeTimelineItem(
                    aItems, aEvent.m_RequestId,
                    AI_AGENT_TIMELINE_ITEM_KIND::Assistant );

            if( !text )
            {
                for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
                {
                    if( it->m_RequestId != aEvent.m_RequestId )
                        continue;

                    if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool )
                        break;

                    if( it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant
                        && it->m_Text == aEvent.m_Response.m_Body )
                    {
                        text = &*it;
                        break;
                    }
                }
            }

            if( text )
                text->m_Text = aEvent.m_Response.m_Body;
            else
                appendStreamingTimelineItem(
                        aItems, aEvent.m_RequestId,
                        AI_AGENT_TIMELINE_ITEM_KIND::Assistant,
                        aEvent.m_Response.m_Body );
        }

        finalizeStreamingTimelineItems( aItems, aEvent.m_RequestId );
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted:
    {
        AI_AGENT_TIMELINE_ITEM item;
        item.m_RequestId = aEvent.m_RequestId;
        item.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::Tool;
        item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Running;
        item.m_Title = aEvent.m_ToolCall.m_ToolName.IsEmpty()
                               ? wxString( wxS( "Unknown tool" ) )
                               : aEvent.m_ToolCall.m_ToolName;
        item.m_ToolCallId = aEvent.m_ToolCall.m_ToolCallId;
        item.m_Id = timelineEventItemId(
                aEvent.m_RequestId, wxS( "tool" ),
                timelineKindCount( aItems, aEvent.m_RequestId,
                                   AI_AGENT_TIMELINE_ITEM_KIND::Tool ) + 1 );
        aItems.push_back( std::move( item ) );
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished:
    {
        AI_AGENT_TIMELINE_ITEM* item = timelineToolItem(
                aItems, aEvent.m_RequestId, aEvent.m_ToolCall.m_ToolCallId );

        if( !item )
        {
            for( auto it = aItems.rbegin(); it != aItems.rend(); ++it )
            {
                if( it->m_RequestId == aEvent.m_RequestId
                    && it->m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool
                    && it->m_Status == AI_AGENT_TIMELINE_ITEM_STATUS::Running )
                {
                    item = &*it;
                    break;
                }
            }
        }

        if( !item )
        {
            AI_RUNTIME_STREAM_EVENT started = aEvent;
            started.m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted;
            aItems = AiAgentTimelineItemsAfterEvent( std::move( aItems ), started );
            item = &aItems.back();
        }

        item->m_Status = aEvent.m_ToolResult.m_Allowed
                                 && aEvent.m_ToolResult.m_Executed
                                 ? AI_AGENT_TIMELINE_ITEM_STATUS::Succeeded
                                 : AI_AGENT_TIMELINE_ITEM_STATUS::Failed;
        break;
    }

    case AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse:
    {
        const wxString finalText = !aEvent.m_TextDelta.IsEmpty()
                                           ? aEvent.m_TextDelta
                                           : aEvent.m_Response.m_Body;

        finalizeStreamingTimelineItems( aItems, aEvent.m_RequestId );

        if( aEvent.m_Response.m_Outcome != AI_PROVIDER_OUTCOME::Completed )
        {
            AI_AGENT_TIMELINE_ITEM notice;
            notice.m_Id = timelineEventItemId( aEvent.m_RequestId, wxS( "runtime" ), 1 );
            notice.m_RequestId = aEvent.m_RequestId;
            notice.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::System;
            notice.m_Status = aEvent.m_Response.m_Outcome == AI_PROVIDER_OUTCOME::Failed
                                      ? AI_AGENT_TIMELINE_ITEM_STATUS::Failed
                                      : AI_AGENT_TIMELINE_ITEM_STATUS::Stopped;
            notice.m_Text = finalText;
            aItems.push_back( std::move( notice ) );
            break;
        }

        if( isProviderPlaceholderText( finalText ) )
            break;

        size_t lastAssistant = aItems.size();
        size_t lastTool = aItems.size();

        for( size_t ii = 0; ii < aItems.size(); ++ii )
        {
            if( aItems[ii].m_RequestId != aEvent.m_RequestId )
                continue;

            if( aItems[ii].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Assistant )
                lastAssistant = ii;
            else if( aItems[ii].m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool )
                lastTool = ii;
        }

        if( lastAssistant < aItems.size()
            && ( lastTool == aItems.size() || lastAssistant > lastTool ) )
        {
            aItems[lastAssistant].m_Text = finalText;
            aItems[lastAssistant].m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
        }
        else
        {
            AI_AGENT_TIMELINE_ITEM item;
            item.m_Id = timelineEventItemId(
                    aEvent.m_RequestId, wxS( "assistant" ),
                    timelineKindCount( aItems, aEvent.m_RequestId,
                                       AI_AGENT_TIMELINE_ITEM_KIND::Assistant ) + 1 );
            item.m_RequestId = aEvent.m_RequestId;
            item.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::Assistant;
            item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
            item.m_Title = wxS( "Agent" );
            item.m_Text = finalText;
            aItems.push_back( std::move( item ) );
        }
        break;
    }
    }

    return aItems;
}


bool AiAgentToggleTimelineReasoning(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        const wxString& aItemId )
{
    for( AI_AGENT_TIMELINE_ITEM& item : aItems )
    {
        if( item.m_Id == aItemId
            && item.m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning )
        {
            item.m_Expanded = !item.m_Expanded;
            return true;
        }
    }

    return false;
}


wxString AiAgentTimelineHtml(
        const std::vector<AI_AGENT_TIMELINE_ITEM>& aItems )
{
    wxString html;
    html << wxS( "<html><body bgcolor=\"#ffffff\">" );
    html << wxS( "<font face=\"Segoe UI, Microsoft YaHei UI, Arial, sans-serif\" "
                 "size=\"2\">" );

    if( aItems.empty() )
    {
        html << wxS( "<table width=\"100%\" cellspacing=\"0\" cellpadding=\"12\">" )
             << wxS( "<tr><td bgcolor=\"#f8fafc\">" )
             << wxS( "<font color=\"#666666\">" )
             << wxS( "Ask the Agent about the current board or request an edit." )
             << wxS( "</font></td></tr></table>" );
    }

    for( const AI_AGENT_TIMELINE_ITEM& item : aItems )
    {
        if( item.m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning
            && item.m_Text.IsEmpty()
            && item.m_Status != AI_AGENT_TIMELINE_ITEM_STATUS::Streaming )
        {
            continue;
        }

        const wxString label = timelineKindLabel( item.m_Kind );
        const wxString color = timelineBandColor( item.m_Kind );

        html << wxS( "<table width=\"100%\" cellspacing=\"0\" cellpadding=\"10\">" )
             << wxS( "<tr><td bgcolor=\"" ) << color << wxS( "\">" )
             << wxS( "<font color=\"#475467\">" );

        if( item.m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Reasoning )
        {
            const wxString title = item.m_Title.IsEmpty() ? label : item.m_Title;
            wxString state = timelineStatusLabel( item.m_Status );

            if( item.m_ElapsedMilliseconds > 0 )
            {
                state = item.m_Status == AI_AGENT_TIMELINE_ITEM_STATUS::Failed
                                ? wxS( "Failed after " )
                                          + timelineElapsedLabel(
                                                  item.m_ElapsedMilliseconds )
                                : timelineElapsedLabel(
                                          item.m_ElapsedMilliseconds );

                if( item.m_FirstOutputMilliseconds > 0 )
                {
                    state << wxS( " &middot; first output " )
                          << timelineElapsedLabel(
                                     item.m_FirstOutputMilliseconds );
                }
            }

            if( item.m_ProviderRetryCount > 0 )
            {
                state << wxString::Format(
                        wxS( " &middot; %llu provider retry" ),
                        static_cast<unsigned long long>(
                                item.m_ProviderRetryCount ) );

                if( item.m_ProviderRetryCount != 1 )
                    state << wxS( "s" );
            }

            const wxString href = wxS( "kisurf://timeline/reasoning/" ) + item.m_Id;

            if( item.m_Text.IsEmpty() )
            {
                html << wxS( "<b>" ) << htmlEscape( title ) << wxS( "</b>" )
                     << wxS( " &middot; " ) << state << wxS( "</font>" );
            }
            else
            {
                html << wxS( "<a href=\"" ) << htmlEscape( href ) << wxS( "\">" )
                     << wxS( "<b>" ) << htmlEscape( title ) << wxS( "</b>" )
                     << wxS( " &middot; " ) << state
                     << wxS( " &middot; " )
                     << ( item.m_Expanded ? wxS( "Hide" ) : wxS( "Show" ) )
                     << wxS( "</a></font>" );
            }

            if( item.m_Expanded && !item.m_Text.IsEmpty() )
            {
                html << wxS( "<br><font color=\"#667085\">" )
                     << htmlEscape( item.m_Text ) << wxS( "</font>" );
            }
        }
        else if( item.m_Kind == AI_AGENT_TIMELINE_ITEM_KIND::Tool )
        {
            html << wxS( "&#9655; <b>" ) << htmlEscape( item.m_Title )
                 << wxS( "</b> &middot; <font color=\"" )
                 << timelineStatusColor( item.m_Status ) << wxS( "\">" )
                 << htmlEscape( timelineStatusLabel( item.m_Status ) )
                 << wxS( "</font></font>" );
        }
        else
        {
            html << wxS( "<b>" ) << htmlEscape( label )
                 << wxS( "</b></font>" );

            if( !item.m_Text.IsEmpty() )
                html << wxS( "<br>" ) << htmlEscape( item.m_Text );
        }

        html << wxS( "</td></tr></table>" )
             << wxS( "<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\">"
                      "<tr><td height=\"1\" bgcolor=\"#e5e7eb\"></td></tr></table>" );
    }

    html << wxS( "</font></body></html>" );
    return html;
}


wxString AiAgentSuggestionSummary( const AI_SUGGESTION_RECORD& aSuggestion )
{
    wxString summary;
    summary << wxS( "#" ) << aSuggestion.m_Id << wxS( " [" )
            << suggestionStatusText( aSuggestion.m_Status ) << wxS( "] " )
            << ( aSuggestion.m_ContextKind.IsEmpty()
                         ? wxString()
                         : wxS( "[" ) + aSuggestion.m_ContextKind + wxS( "] " ) )
            << aSuggestion.m_Title;
    return summary;
}


wxString AiAgentObservabilityEntryText( const AI_AGENT_OBSERVABILITY_ENTRY& aEntry )
{
    wxString text;
    text << wxS( "#" ) << aEntry.m_Sequence << wxS( " " )
         << observabilityKindText( aEntry.m_Kind ) << wxS( ": " )
         << aEntry.m_Title;

    if( !aEntry.m_ToolCallId.IsEmpty() )
        text << wxS( " (" ) << aEntry.m_ToolCallId << wxS( ")" );

    if( aEntry.m_Allowed || aEntry.m_Executed )
    {
        text << wxS( " [" )
             << ( aEntry.m_Allowed ? wxS( "allowed" ) : wxS( "denied" ) )
             << wxS( "/" )
             << ( aEntry.m_Executed ? wxS( "executed" ) : wxS( "not executed" ) )
             << wxS( "]" );
    }

    if( !aEntry.m_Summary.IsEmpty() )
        text << wxS( "\n" ) << aEntry.m_Summary;

    if( !aEntry.m_ErrorCode.IsEmpty() )
        text << wxS( "\nerror: " ) << aEntry.m_ErrorCode;

    wxString detailLine = observabilityDetailLine( aEntry );

    if( !detailLine.IsEmpty() )
        text << wxS( "\n" ) << detailLine;

    return text;
}


wxString AiAgentComposerStatusText( const AI_AGENT_COMPOSER_STATUS_VIEW& aView )
{
    if( aView.m_ChatAgentBusy )
        return wxS( "Agent thinking" );

    if( aView.m_LatestRequestId != 0 && aView.m_LastRequestCancelled )
    {
        return wxString::Format( wxS( "Stopped request #%llu" ),
                                 static_cast<unsigned long long>(
                                         aView.m_LatestRequestId ) );
    }

    if( aView.m_LatestRequestId != 0 )
    {
        return wxString::Format( wxS( "Last response #%llu" ),
                                 static_cast<unsigned long long>(
                                         aView.m_LatestRequestId ) );
    }

    if( aView.m_HasActiveSuggestion )
        return wxS( "Preview ready" );

    if( aView.m_NextActionAgentBusy )
        return wxS( "Next Action Agent thinking" );

    if( aView.m_NextActionAgentEnabled )
        return wxS( "Next Action Agent on" );

    if( aView.m_InputHasText )
        return wxS( "Ready to send" );

    return wxS( "Ask about the current board" );
}


AI_AGENT_PREVIEW_SHORTCUT_ACTION AiAgentPreviewShortcutAction(
        const AI_AGENT_PREVIEW_SHORTCUT_VIEW& aView, int aKeyCode )
{
    if( !aView.m_NextActionAgentEnabled || !aView.m_HasActiveSuggestion )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore;

    if( aView.m_FocusInsideAgentPanel || aView.m_HasModifier )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore;

    if( aKeyCode == WXK_TAB || aKeyCode == WXK_RETURN || aKeyCode == WXK_NUMPAD_ENTER )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept;

    if( aKeyCode == WXK_ESCAPE )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject;

    return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore;
}


AI_AGENT_PREVIEW_SHORTCUT_ACTION AiAgentPreviewPointerAction(
        const AI_AGENT_PREVIEW_SHORTCUT_VIEW& aView )
{
    if( !aView.m_NextActionAgentEnabled || !aView.m_HasActiveSuggestion )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore;

    if( aView.m_FocusInsideAgentPanel )
        return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore;

    return AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject;
}


bool AiAgentSuggestionTargetsWorkspacePreview( const AI_SUGGESTION_RECORD& aSuggestion )
{
    if( !aSuggestion.m_PreviewObjects.empty() )
        return true;

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( aSuggestion.m_ArgumentsJson );

    return operation && ( operation->IsAnchorFocusPreview()
                          || operation->IsRouteSegmentPreview()
                          || operation->IsPlaceViaPreview()
                          || operation->IsCreateShapePreview()
                          || operation->IsCreateCopperZonePreview() );
}


bool AiAgentSuggestionTargetsAutomaticPreview( const AI_SUGGESTION_RECORD& aSuggestion )
{
    if( AiAgentSuggestionTargetsWorkspacePreview( aSuggestion ) )
        return true;

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( aSuggestion.m_ArgumentsJson );

    return operation && operation->IsPanelFillColumnPreview();
}


bool AiAgentShouldAutoPreviewNextActionSuggestion(
        const AI_AGENT_NEXT_ACTION_PREVIEW_VIEW& aView )
{
    return aView.m_NextActionAgentEnabled && aView.m_HasNewSuggestion
           && aView.m_HasPreviewHandler && aView.m_CanPreviewSuggestion;
}


AI_AGENT_NEXT_ACTION_UPDATE_ACTION AiAgentNextActionUpdateAction(
        const AI_AGENT_NEXT_ACTION_UPDATE_VIEW& aView )
{
    if( !aView.m_NextActionAgentEnabled || !aView.m_HasContextProvider )
        return AI_AGENT_NEXT_ACTION_UPDATE_ACTION::Ignore;

    if( aView.m_UpdateInFlight )
        return AI_AGENT_NEXT_ACTION_UPDATE_ACTION::DropWhileBusy;

    return AI_AGENT_NEXT_ACTION_UPDATE_ACTION::QueueAsync;
}


bool AiAgentActivityIsNextActionSemanticBoundary(
        const AI_ACTIVITY_RECORD& aActivity )
{
    const wxString action = aActivity.m_ActionName.Lower();

    if( action.Contains( wxS( "mouse.move" ) )
        || action.Contains( wxS( "cursor.move" ) )
        || action.Contains( wxS( "pointer.move" ) ) )
    {
        return false;
    }

    return !action.StartsWith( wxS( "common.control.zoom" ) )
           && action != wxS( "common.control.undozoom" )
           && action != wxS( "common.control.redozoom" )
           && !action.StartsWith( wxS( "common.control.pan" ) );
}


bool activeToolStateNeedsNextActionTick( AI_TOOL_STATE_KIND aKind )
{
    return aKind == AI_TOOL_STATE_KIND::PlacingVia
           || aKind == AI_TOOL_STATE_KIND::PlacingFootprint
           || aKind == AI_TOOL_STATE_KIND::DrawingZone
           || aKind == AI_TOOL_STATE_KIND::DrawingShape;
}


bool snapshotHasSelectedFootprint( const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    return std::any_of(
            aSnapshot.m_SelectedObjects.begin(),
            aSnapshot.m_SelectedObjects.end(),
            []( const AI_OBJECT_REF& aObject )
            {
                return aObject.m_Type == PCB_FOOTPRINT_T;
            } );
}


bool panelStateHasFocusSignal( const AI_PANEL_STATE_RECORD& aPanel )
{
    return !aPanel.m_FocusedControlId.IsEmpty()
           || !aPanel.m_FocusedControlLabel.IsEmpty()
           || !aPanel.m_SelectedText.IsEmpty();
}


bool panelStateIsAgentPanelSelfSurface( const AI_PANEL_STATE_RECORD& aPanel )
{
    return aPanel.m_Id == wxS( "agent.panel" );
}


bool panelStateCanTriggerNextActionAgent( const AI_PANEL_STATE_RECORD& aPanel )
{
    return !panelStateIsAgentPanelSelfSurface( aPanel )
           && panelStateHasFocusSignal( aPanel );
}


bool snapshotHasFocusedPanel( const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    for( const AI_PANEL_STATE_RECORD& panel : aSnapshot.m_PanelStates )
    {
        if( panelStateCanTriggerNextActionAgent( panel ) )
            return true;
    }

    return false;
}


wxString semanticPanelFingerprintJson( const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    nlohmann::json panels = nlohmann::json::array();

    for( const AI_PANEL_STATE_RECORD& panel : aSnapshot.m_PanelStates )
    {
        if( !panelStateCanTriggerNextActionAgent( panel ) )
            continue;

        panels.push_back( {
                { "id", toUtf8String( panel.m_Id ) },
                { "title", toUtf8String( panel.m_Title ) },
                { "focused_control_id", toUtf8String( panel.m_FocusedControlId ) },
                { "focused_control_label", toUtf8String( panel.m_FocusedControlLabel ) },
                { "selected_text", toUtf8String( panel.m_SelectedText ) },
                { "summary", toUtf8String( panel.m_Summary ) },
                { "state", toUtf8String( panel.m_StateJson ) }
        } );
    }

    return fromUtf8String( panels.dump() );
}


nlohmann::json stableSemanticModeContext( const AI_TOOL_STATE_SNAPSHOT& aToolState )
{
    nlohmann::json modeContext = nlohmann::json::parse(
            toUtf8String( aToolState.m_ModeContextJson ), nullptr, false );

    if( modeContext.is_discarded() || !modeContext.is_object() )
        return nlohmann::json::object();

    modeContext.erase( "viewport" );

    if( aToolState.m_Kind == AI_TOOL_STATE_KIND::Selecting
        || aToolState.m_Kind == AI_TOOL_STATE_KIND::RoutingTrack
        || aToolState.m_Kind == AI_TOOL_STATE_KIND::PlacingVia
        || aToolState.m_Kind == AI_TOOL_STATE_KIND::PlacingFootprint
        || aToolState.m_Kind == AI_TOOL_STATE_KIND::DrawingZone
        || aToolState.m_Kind == AI_TOOL_STATE_KIND::DrawingShape )
    {
        for( const char* volatileKey : { "cursor", "cursor_region" } )
            modeContext.erase( volatileKey );
    }

    if( aToolState.m_Kind == AI_TOOL_STATE_KIND::RoutingTrack )
        modeContext.erase( "current_end" );

    return modeContext;
}


bool AiAgentSnapshotNeedsNextActionTick( const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    if( aSnapshot.m_EditorKind == AI_EDITOR_KIND::Unknown )
        return false;

    if( aSnapshot.m_ToolState.m_Kind == AI_TOOL_STATE_KIND::PlacingFootprint )
        return stableSemanticModeContext( aSnapshot.m_ToolState ).contains( "pending_footprint" );

    if( aSnapshot.m_ToolState.m_Kind == AI_TOOL_STATE_KIND::RoutingTrack
        && stableSemanticModeContext( aSnapshot.m_ToolState ).contains( "start" ) )
        return true;

    if( activeToolStateNeedsNextActionTick( aSnapshot.m_ToolState.m_Kind ) )
        return true;

    if( aSnapshot.m_ToolState.m_Kind == AI_TOOL_STATE_KIND::Selecting
        && snapshotHasSelectedFootprint( aSnapshot ) )
    {
        return true;
    }

    return snapshotHasFocusedPanel( aSnapshot )
           && AiDynamicContextKind( aSnapshot ) == wxS( "panel" );
}


wxString AiAgentNextActionTickFingerprint( const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    if( !AiAgentSnapshotNeedsNextActionTick( aSnapshot ) )
        return wxString();

    nlohmann::json fingerprint = {
        { "editor", static_cast<int>( aSnapshot.m_EditorKind ) },
        { "document", toUtf8String( aSnapshot.m_DocumentId ) },
        { "project", toUtf8String( aSnapshot.m_ProjectId ) },
        { "document_revision", aSnapshot.m_Version.m_DocumentRevision },
        { "selection_revision", aSnapshot.m_Version.m_SelectionRevision },
        { "dynamic_context", toUtf8String( AiDynamicContextKind( aSnapshot ) ) },
        { "tool_state", toUtf8String( aSnapshot.m_ToolState.KindAsString() ) },
        { "active_action", toUtf8String( aSnapshot.m_ToolState.m_ActiveActionName ) },
        { "shared_context", toUtf8String( aSnapshot.m_ToolState.m_SharedContextJson ) },
        { "mode_context", stableSemanticModeContext( aSnapshot.m_ToolState ) },
        { "panel_states", toUtf8String( semanticPanelFingerprintJson( aSnapshot ) ) }
    };

    if( aSnapshot.m_ToolState.m_Kind == AI_TOOL_STATE_KIND::Selecting && snapshotHasSelectedFootprint( aSnapshot ) )
    {
        // Tool notifications and the cursor can change while the same
        // footprints stay selected. A different footprint is a new boundary.
        std::vector<std::string> footprints;
        for( const AI_OBJECT_REF& item : aSnapshot.m_SelectedObjects )
        {
            if( item.m_Type == PCB_FOOTPRINT_T )
                footprints.push_back( item.m_Uuid.AsStdString() );
        }
        std::sort( footprints.begin(), footprints.end() );
        fingerprint.erase( "active_action" );
        fingerprint["selected_footprints"] = std::move( footprints );
    }

    return fromUtf8String( fingerprint.dump() );
}


AI_NEXT_ACTION_SLOT_CHANGE AiAgentNextActionSlotChange(
        const wxString& aPrevious, const wxString& aCurrent, bool aInFlight )
{
    if( aCurrent == aPrevious )
        return AI_NEXT_ACTION_SLOT_CHANGE::Unchanged;
    if( aInFlight )
        return AI_NEXT_ACTION_SLOT_CHANGE::Supersede;
    return aCurrent.empty() ? AI_NEXT_ACTION_SLOT_CHANGE::Withdraw : AI_NEXT_ACTION_SLOT_CHANGE::Dispatch;
}


AI_AGENT_PANEL::AI_AGENT_PANEL( wxWindow* aParent, AI_EDITOR_KIND aEditorKind,
                                CONTEXT_PROVIDER aContextProvider,
                                std::function<AI_CONTEXT_SNAPSHOT()> aCaptureNextActionSlot ) :
        AI_AGENT_PANEL_BASE( aParent ),
        m_EditorKind( aEditorKind ),
        m_ContextProvider( std::move( aContextProvider ) ),
        m_CaptureNextActionSlot( std::move( aCaptureNextActionSlot ) ),
        m_Model( std::make_shared<AI_AGENT_PANEL_MODEL>( MakeDefaultAiProvider() ) ),
        m_NextActionUpdateState( std::make_shared<NEXT_ACTION_UPDATE_STATE>() ),
        m_ChatSendState( std::make_shared<CHAT_SEND_STATE>() ),
        m_ChatStartTimer( this )
{
    Bind( wxEVT_TIMER, &AI_AGENT_PANEL::OnChatStartTimer, this,
          m_ChatStartTimer.GetId() );

    m_NextActionAgentToggle->SetValue( m_Model->NextActionAgentEnabled() );

    AI_MODEL_PROFILE profile = AI_MODEL_CONFIG_STORE::LoadActiveUserProfile();
    m_Model->SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW::ForProfile( profile ) );

    m_TimelineHistory = AiAgentTimelineItemsFromMessages( m_Model->Messages() );
    updateModeControls();
    RefreshTimeline();
    RefreshSuggestions();
    updateComposerStatus();
}


AI_AGENT_PANEL::~AI_AGENT_PANEL()
{
    if( m_NextActionUpdateState )
    {
        m_NextActionUpdateState->m_Alive.store( false );
        m_NextActionUpdateState->m_Generation.fetch_add( 1 );
    }

    if( m_ChatSendState )
        m_ChatSendState->m_Alive.store( false );

    if( m_ChatStartTimer.IsRunning() )
        m_ChatStartTimer.Stop();

    Unbind( wxEVT_TIMER, &AI_AGENT_PANEL::OnChatStartTimer, this,
            m_ChatStartTimer.GetId() );
}


void AI_AGENT_PANEL::OnModelSettings( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    ShowModelSettingsDialog();
}


void AI_AGENT_PANEL::OnNewChat( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    StartNewChat();
}


void AI_AGENT_PANEL::OnNextActionAgentToggled( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    SetNextActionAgentEnabled( m_NextActionAgentToggle->GetValue() );
}


void AI_AGENT_PANEL::OnPromptTextChanged( wxCommandEvent& aEvent )
{
    aEvent.Skip();
    updateComposerStatus();
}


void AI_AGENT_PANEL::OnPromptEnter( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    SendCurrentText();
}


void AI_AGENT_PANEL::OnSend( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    SendCurrentText();
}


void AI_AGENT_PANEL::OnStop( wxCommandEvent& aEvent )
{
    aEvent.Skip( false );
    stopActiveWork();
}


void AI_AGENT_PANEL::stopActiveWork()
{
    const bool wasInFlight = m_ChatSendInFlight;
    m_ChatStartTimer.Stop();

    if( m_ChatSendState )
        m_ChatSendState->m_Generation.fetch_add( 1 );

    if( m_NextActionUpdateState && nextActionSuggestionUpdateInFlight() )
        m_NextActionUpdateState->m_Generation.fetch_add( 1 );

    m_NextActionSemanticTickPending = false;
    m_NextActionDispatchQueued = false;
    m_DeferredNextActionReason.clear();

    if( wasInFlight )
    {
        m_Model->CancelActiveChatRequest();
        if( m_SessionToolCallHandler )
            m_SessionToolCallHandler->CancelActiveSession( wxS( "chat.stop" ) );
    }
    m_ChatSendInFlight = false;

    if( wasInFlight )
    {
        AI_AGENT_TIMELINE_ITEM item;
        item.m_Id = nextTimelineItemId( wxS( "system" ) );
        item.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::System;
        item.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Stopped;
        item.m_Title = wxS( "System" );
        item.m_Text = wxS( "Request stopped by the user." );
        m_StreamingTimelineItems.push_back( std::move( item ) );
        commitStreamingTimeline();
    }

    m_DeferredChatText.clear();
    m_DeferredChatHandle = {};
    m_DeferredChatGeneration = 0;
    RefreshTimeline();
    updateComposerStatus();
}


void AI_AGENT_PANEL::OnChatStartTimer( wxTimerEvent& aEvent )
{
    aEvent.Skip( false );

    const wxString text = m_DeferredChatText;
    const uint64_t generation = m_DeferredChatGeneration;
    m_DeferredChatText.clear();
    m_DeferredChatGeneration = 0;

    prepareAndRunPendingChatRequest( text, generation );
}


void AI_AGENT_PANEL::StartNewChat()
{
    if( m_ChatSendInFlight )
        return;

    m_Model->StartNewChat();

    if( m_Input )
        m_Input->Clear();

    m_TimelineHistory.clear();
    m_StreamingTimelineItems.clear();
    m_NextTimelineItemId = 1;
    RefreshTimeline();
    RefreshSuggestions();
    updateComposerStatus();
}


void AI_AGENT_PANEL::SendCurrentText()
{
    if( m_ChatSendInFlight )
        return;

    const wxString text = m_Input->GetValue();

    if( !m_Model->CanSend( text ) )
        return;

    m_ChatSendInFlight = true;
    m_DeferredChatHandle = m_Model->BeginChatRequest();
    m_Model->RecordUserMessageForActiveChat( text );
    m_Input->Clear();
    AI_AGENT_TIMELINE_ITEM userItem;
    userItem.m_Id = nextTimelineItemId( wxS( "user" ) );
    userItem.m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::User;
    userItem.m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
    userItem.m_Title = wxS( "You" );
    userItem.m_Text = text;
    m_TimelineHistory.push_back( std::move( userItem ) );
    m_StreamingTimelineItems.clear();

    const uint64_t generation =
            m_ChatSendState ? m_ChatSendState->m_Generation.fetch_add( 1 ) + 1 : 0;

    renderPendingChatRequest();
    updateComposerStatus();

    m_DeferredChatText = text;
    m_DeferredChatGeneration = generation;

    if( !m_ChatStartTimer.StartOnce( CHAT_START_DEFER_MS ) )
        prepareAndRunPendingChatRequest( text, generation );
}


void AI_AGENT_PANEL::prepareAndRunPendingChatRequest(
        wxString aText, uint64_t aGeneration )
{
    if( !m_ChatSendInFlight || !m_ChatSendState
        || !m_ChatSendState->m_Alive.load()
        || m_ChatSendState->m_Generation.load() != aGeneration )
    {
        return;
    }

    auto handle = std::exchange( m_DeferredChatHandle, {} );
    AI_CONTEXT_SNAPSHOT snapshot = contextSnapshotWithPanelState();
    if( handle.IsCancelled() )
        return;

    AI_CHAT_REQUEST_STATE requestState =
            m_Model->PrepareUserTextRequest( aText, m_EditorKind, std::move( snapshot ),
                                             std::move( handle ) );

    if( !m_ChatSendState->m_Alive.load()
        || m_ChatSendState->m_Generation.load() != aGeneration )
    {
        m_Model->DiscardPreparedChatRequest( std::move( requestState ) );
        return;
    }

    renderPendingChatRequest();

    std::shared_ptr<AI_AGENT_PANEL_MODEL> model = m_Model;
    std::shared_ptr<CHAT_SEND_STATE> chatState = m_ChatSendState;

    std::thread(
            [this, model = std::move( model ), chatState = std::move( chatState ),
             state = std::move( requestState ), aGeneration]() mutable
            {
                runPreparedChatRequest( std::move( model ), std::move( chatState ),
                                        std::move( state ), aGeneration );
            } )
            .detach();
}


void AI_AGENT_PANEL::runPreparedChatRequest(
        std::shared_ptr<AI_AGENT_PANEL_MODEL> aModel,
        std::shared_ptr<CHAT_SEND_STATE> aChatState,
        AI_CHAT_REQUEST_STATE aState,
                                             uint64_t aGeneration )
{
    AI_RUNTIME_STREAM_EVENT_SINK eventSink =
            [this, aChatState, aGeneration]( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                if( !wxTheApp )
                    return;

                wxTheApp->CallAfter(
                        [this, chatState = aChatState, aGeneration, aEvent]()
                        {
                            if( !chatState || !chatState->m_Alive.load()
                                || chatState->m_Generation.load() != aGeneration )
                            {
                                return;
                            }

                            handlePreparedChatStreamEvent( aEvent, aGeneration );
                        } );
            };

    AI_RUNTIME_CANCEL_CHECK cancelCheck =
            [aChatState, aGeneration]() -> bool
            {
                return !aChatState || !aChatState->m_Alive.load()
                       || aChatState->m_Generation.load() != aGeneration;
            };

    AI_PROVIDER_RESPONSE response =
            aModel->ExecutePreparedChatRequest( aState, std::move( eventSink ),
                                                std::move( cancelCheck ) );

    if( wxTheApp )
    {
        wxTheApp->CallAfter(
                [this, model = std::move( aModel ), chatState = std::move( aChatState ),
                 state = std::move( aState ), response = std::move( response ),
                 aGeneration]() mutable
                {
                    const bool panelAlive =
                            chatState && chatState->m_Alive.load();
                    const bool generationCurrent =
                            chatState
                            && chatState->m_Generation.load() == aGeneration;

                    if( !panelAlive || !generationCurrent )
                    {
                        model->DiscardPreparedChatRequest( std::move( state ) );
                        return;
                    }

                    model->FinishPreparedChatRequest( std::move( state ),
                                                      std::move( response ) );

                    m_ChatSendInFlight = false;
                    commitStreamingTimeline();
                    RefreshTimeline();
                    RefreshSuggestions();
                    updateComposerStatus();
                } );
        return;
    }

    aModel->FinishPreparedChatRequest( std::move( aState ), std::move( response ) );
}


void AI_AGENT_PANEL::ConfigureActionToolCalls(
        std::function<AI_BOARD_VIEW_RESULT()> aCaptureLiveView,
        AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter,
        AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        AI_SESSION_SHADOW_BOARD_SEEDER* aShadowBoardSeeder,
        AI_SESSION_VALIDATION_SERVICE* aValidationService, CANVAS_INSPECTOR aInspectCanvas )
{
    if( m_NextActionUpdateState )
        m_NextActionUpdateState->m_Generation.fetch_add( 1 );
    m_Model->SetToolExecutor( nullptr );
    m_Model->SetToolRegistry( nullptr, AI_AGENT_PROFILE_KIND::Chat );
    m_ToolExecutor.reset();
    m_MarshalledNextActionPreviewService.reset();
    m_MarshalledNextActionShadowBoardSeeder.reset();
    m_MarshalledNextActionValidationService.reset();

    AI_SESSION_PREVIEW_SERVICE* nextActionPreviewService = aPreviewService;
    AI_SESSION_SHADOW_BOARD_SEEDER* nextActionShadowBoardSeeder =
            aShadowBoardSeeder;
    AI_SESSION_VALIDATION_SERVICE* nextActionValidationService =
            aValidationService;

    auto dispatchToMainThread =
            [this]( std::function<void()> aTask )
            {
                CallAfter( [task = std::move( aTask )]() mutable
                           {
                               task();
                           } );
            };

    auto isMainThread =
            []()
            {
                return wxThread::IsMain();
            };

    if( aPreviewService )
    {
        m_MarshalledNextActionPreviewService =
                std::make_unique<AI_MARSHALLED_SESSION_PREVIEW_SERVICE>(
                        *aPreviewService, dispatchToMainThread, isMainThread );
        nextActionPreviewService =
                m_MarshalledNextActionPreviewService.get();
    }

    if( aShadowBoardSeeder )
    {
        m_MarshalledNextActionShadowBoardSeeder =
                std::make_unique<AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER>(
                        *aShadowBoardSeeder, dispatchToMainThread, isMainThread );
        nextActionShadowBoardSeeder =
                m_MarshalledNextActionShadowBoardSeeder.get();
    }

    if( aValidationService )
    {
        m_MarshalledNextActionValidationService =
                std::make_unique<AI_MARSHALLED_SESSION_VALIDATION_SERVICE>(
                        *aValidationService, dispatchToMainThread, isMainThread );
        nextActionValidationService =
                m_MarshalledNextActionValidationService.get();
    }

    m_Model->ConfigureNextActionServices( nextActionPreviewService,
                                          nextActionValidationService,
                                          nextActionShadowBoardSeeder );
    m_Model->ConfigureNextActionPythonWorker(
            AI_PYTHON_LOCAL_WORKER::CreateDefault() );
    auto sampleCurrentContext =
            [this]()
            {
                return AiNextActionContextVersionFromSnapshot(
                        baseContextSnapshot( AI_WORKSPACE_CAPTURE::Event ), m_NextActionTickSequence );
            };
    std::shared_ptr<NEXT_ACTION_UPDATE_STATE> nextActionLife =
            m_NextActionUpdateState;
    auto onEditor = [nextActionLife]( auto read, std::chrono::seconds timeout )
    {
        using RESULT = decltype( read() );
        if( !nextActionLife || !nextActionLife->m_Alive.load() )
            return RESULT{};
        if( wxThread::IsMain() )
            return read();

        const auto generation = nextActionLife->m_Generation.load();
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        auto current = [nextActionLife, generation, deadline]()
        {
            return nextActionLife->m_Alive.load() && generation == nextActionLife->m_Generation.load()
                   && std::chrono::steady_clock::now() < deadline;
        };
        auto promise = std::make_shared<std::promise<RESULT>>();
        auto future = promise->get_future();
        wxTheApp->CallAfter( [current, promise, read = std::move( read )]()
        {
            try { promise->set_value( current() ? read() : RESULT{} ); }
            catch( ... ) { promise->set_exception( std::current_exception() ); }
        } );
        while( current() )
        {
            if( future.wait_for( std::chrono::milliseconds( 50 ) ) == std::future_status::ready )
                return current() ? future.get() : RESULT{};
        }
        return RESULT{};
    };
    m_Model->ConfigureNextActionCurrentContextSampler( [sampleCurrentContext, onEditor]()
    {
        return onEditor( sampleCurrentContext, std::chrono::seconds( 2 ) );
    } );
    m_Model->ConfigureNextActionInspectionReader( [this, sampleCurrentContext, onEditor, nextActionLife,
                                                   inspect = std::move( aInspectCanvas )](
            const AI_NEXT_ACTION_CONTEXT_VERSION& expected )
            -> std::shared_ptr<const AI_CONTEXT_SNAPSHOT>
    {
        if( inspect )
        {
            const auto fingerprint = expected.DependencyFingerprint();
            const auto generation = nextActionLife->m_Generation.load();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 30 );
            EDITOR_READ read = [=]( std::function<bool()> portion )
            {
                return onEditor( [=, part = std::move( portion )]()
                {
                    return generation == nextActionLife->m_Generation.load()
                           && std::chrono::steady_clock::now() < deadline
                           && sampleCurrentContext().DependencyFingerprint() == fingerprint && part();
                }, std::chrono::seconds( 30 ) );
            };
            auto result = inspect( read );
            if( !result || !read( [this, result]
            {
                AiUpsertPanelStateRecord( *result, SemanticPanelStateRecord() );
                return true;
            } ) )
                return {};
            return result;
        }
        return onEditor( [this, sampleCurrentContext, expected]() -> std::shared_ptr<const AI_CONTEXT_SNAPSHOT>
        {
            if( sampleCurrentContext().DependencyFingerprint() != expected.DependencyFingerprint() )
                return {};
            return std::make_shared<AI_CONTEXT_SNAPSHOT>(
                    contextSnapshotWithPanelState( AI_WORKSPACE_CAPTURE::Inspection ) );
        }, std::chrono::seconds( 30 ) );
    } );
    m_ToolExecutor.reset();
    m_ToolRegistry.reset();
    m_RuntimeToolCallHandler.reset();
    m_ToolCallHandler.reset();
    m_SessionToolCallHandler = nullptr;
    m_Model->SetToolSessionCancelHandler( {} );
    m_HasSessionPreviewService = aPreviewService != nullptr;
    m_HasSessionAcceptAdapter = aAcceptAdapter != nullptr;
    m_AcceptAdapter = aAcceptAdapter;

    auto sessionHandler = std::make_unique<AI_SESSION_TOOL_CALL_HANDLER>(
            AI_PYTHON_LOCAL_WORKER::CreateDefault(), aAcceptAdapter,
            nextActionPreviewService, nextActionShadowBoardSeeder,
            nextActionValidationService );
    sessionHandler->SetDirectLiveApplyAfterMutation( true );
    m_SessionToolCallHandler = sessionHandler.get();

    m_ToolCallHandler = std::move( sessionHandler );
    m_RuntimeToolCallHandler =
            std::make_unique<AI_MARSHALLED_TOOL_CALL_HANDLER>(
                    *m_ToolCallHandler,
                    [this]( std::function<void()> aTask )
                    {
                        CallAfter( [this, task = std::move( aTask )]() mutable
                                   {
                                       task();
                                       updateComposerStatus();
                                   } );
                    },
                    []()
                    {
                        return wxThread::IsMain();
                    } );
    m_ToolRegistry = std::make_unique<AI_TOOL_REGISTRY>();
    registerChatRuntimeTools(
            *m_ToolRegistry, *m_RuntimeToolCallHandler, m_ToolActivityLog,
            dynamic_cast<AI_BOARD_VIEW_SERVICE*>( nextActionPreviewService ),
            std::move( aCaptureLiveView ),
            [this]()
            {
                return SemanticUiTree();
            },
            [this]( const AI_SEMANTIC_UI_ACTION_REQUEST& aRequest )
            {
                return InvokeSemanticUiAction( aRequest );
            },
            [life = m_ChatSendState]( std::function<void()> action )
            {
                auto run = [life, action = std::move( action )]
                {
                    if( !life->m_Alive.load() )
                        return false;

                    action();
                    return true;
                };
                if( wxThread::IsMain() )
                    return run();

                if( !wxTheApp )
                    return false;

                auto task = std::make_shared<std::packaged_task<bool()>>( std::move( run ) );
                auto result = task->get_future();
                wxTheApp->CallAfter( [task = std::move( task )] { (*task)(); } );
                return result.get();
            } );
    m_Model->RegisterMemorySearchTool( *m_ToolRegistry );
    m_Model->RegisterArtifactReadTool( *m_ToolRegistry );
    m_ToolExecutor = std::make_unique<AI_TOOL_EXECUTOR>(
            *m_ToolRegistry, AI_AGENT_PROFILE_KIND::Chat, m_ToolActivityLog );

    m_Model->SetToolRegistry( m_ToolRegistry.get(), AI_AGENT_PROFILE_KIND::Chat );
    m_Model->SetToolExecutor( m_ToolExecutor.get() );
    m_Model->SetToolSessionCancelHandler(
            [this]( const wxString& aReason )
            {
                if( m_SessionToolCallHandler )
                    m_SessionToolCallHandler->CancelActiveSession( aReason );
            } );
}


void AI_AGENT_PANEL::ConfigureSuggestionReview(
        SUGGESTION_PREVIEW_HANDLER aPreviewHandler,
        SUGGESTION_ACCEPT_HANDLER aAcceptHandler,
        SUGGESTION_REJECT_HANDLER aRejectHandler,
        std::function<void()> aWithdrawPreview )
{
    m_PreviewSuggestionHandler = std::move( aPreviewHandler );
    m_AcceptSuggestionHandler = std::move( aAcceptHandler );
    m_RejectSuggestionHandler = std::move( aRejectHandler );
    m_WithdrawPreview = std::move( aWithdrawPreview );
    updateModeControls();
    updateComposerStatus();
}


void AI_AGENT_PANEL::expireWorkspaceSuggestions()
{
    m_Model->ExpireActiveSuggestions();
    if( m_WithdrawPreview )
        m_WithdrawPreview();
}


void AI_AGENT_PANEL::SetNextActionAgentEnabled( bool aEnabled )
{
    m_Model->SetNextActionAgentEnabled( aEnabled );
    m_LastNextActionTickFingerprint.Clear();

    if( m_NextActionAgentToggle && m_NextActionAgentToggle->GetValue() != aEnabled )
        m_NextActionAgentToggle->SetValue( aEnabled );

    if( !aEnabled )
    {
        if( m_NextActionUpdateState )
            m_NextActionUpdateState->m_Generation.fetch_add( 1 );

        m_NextActionSemanticTickPending = false;
        m_NextActionDispatchQueued = false;
        m_DeferredNextActionReason.clear();
        expireWorkspaceSuggestions();
    }

    updateComposerStatus();
}


bool AI_AGENT_PANEL::NextActionAgentEnabled() const
{
    return m_Model->NextActionAgentEnabled();
}


bool AI_AGENT_PANEL::ShowModelSettingsDialog()
{
    wxString        loadError;
    AI_MODEL_CONFIG config = AI_MODEL_CONFIG_STORE::LoadUserConfig( &loadError );

    if( !loadError.IsEmpty() )
    {
        wxMessageBox( loadError, _( "Model Settings" ), wxOK | wxICON_WARNING, this );
    }

    AI_MODEL_SETTINGS_DIALOG dialog( this, config );

    if( dialog.ShowModal() != wxID_OK )
        return false;

    wxString saveError;
    AI_MODEL_CONFIG_STORE store;

    AI_MODEL_CONFIG savedConfig = dialog.Config();

    if( !store.Save( savedConfig, &saveError ) )
    {
        wxMessageBox( saveError, _( "Model Settings" ), wxOK | wxICON_ERROR, this );
        return false;
    }

    const AI_MODEL_PROFILE* activeProfile = savedConfig.ActiveProfile();

    if( !activeProfile )
        return false;

    m_Model->ApplyModelProfile( *activeProfile );
    updateComposerStatus();
    return true;
}


AI_SEMANTIC_UI_TREE AI_AGENT_PANEL::SemanticUiTree() const
{
    AI_AGENT_PANEL_SEMANTIC_VIEW view;
    view.m_NextActionAgentEnabled = m_Model->NextActionAgentEnabled();
    view.m_ChatBusy = m_ChatSendInFlight;
    view.m_NextActionBusy = nextActionSuggestionUpdateInFlight();
    view.m_InputHasText = m_Input && m_Model->CanSend( m_Input->GetValue() );
    std::optional<uint64_t> activeSuggestion = m_Model->LatestActiveSuggestionId();
    view.m_HasActiveSuggestion = activeSuggestion.has_value();
    view.m_CanPreviewSuggestion =
            ( activeSuggestion && m_PreviewSuggestionHandler
              && m_Model->CanPreviewSuggestion( *activeSuggestion ) );
    view.m_CanAcceptSuggestion =
            ( activeSuggestion && m_AcceptSuggestionHandler
              && m_Model->CanAcceptSuggestion( *activeSuggestion ) );
    view.m_MessageCount = m_Model->Messages().size();
    view.m_SuggestionCount = m_Model->Suggestions().size();
    AI_PROVIDER_RECOVERY_POLICY chatRecovery =
            m_Model->LatestChatProviderRecoveryPolicy();
    AI_PROVIDER_RECOVERY_POLICY nextActionRecovery =
            m_Model->LatestNextActionProviderRecoveryPolicy();
    view.m_HasProviderRecovery =
            chatRecovery.m_Available || nextActionRecovery.m_Available;
    view.m_CanExecuteProviderRecovery =
            view.m_HasProviderRecovery && m_AcceptAdapter != nullptr;

    if( view.m_HasProviderRecovery )
    {
        AI_CONTEXT_SNAPSHOT snapshot = baseContextSnapshot( AI_WORKSPACE_CAPTURE::Event );
        AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT recoveryContext;
        recoveryContext.m_DocumentRevision = snapshot.m_Version.m_DocumentRevision;

        const bool useNextAction =
                nextActionRecovery.m_Available
                && ( !chatRecovery.m_Available
                     || nextActionRecovery.m_RequestId > chatRecovery.m_RequestId );

        AI_PROVIDER_RECOVERY_EPISODE episode =
                useNextAction
                        ? m_Model->LatestNextActionProviderRecoveryEpisode(
                                  recoveryContext )
                        : m_Model->LatestChatProviderRecoveryEpisode(
                                  recoveryContext );

        view.m_ProviderRecoveryEpisodeJson = episode.m_EpisodeJson;
    }

    AI_AGENT_COMPOSER_STATUS_VIEW status;
    status.m_NextActionAgentEnabled = view.m_NextActionAgentEnabled;
    status.m_NextActionAgentBusy = view.m_NextActionBusy;
    status.m_ChatAgentBusy = view.m_ChatBusy;
    status.m_InputHasText = view.m_InputHasText;
    status.m_HasActiveSuggestion = view.m_HasActiveSuggestion;
    status.m_LatestRequestId = m_Model->LastRequestId();
    status.m_LastRequestCancelled = m_Model->LastRequestCancelled();
    view.m_ComposerStatusText = AiAgentComposerStatusText( status );
    std::vector<AI_AGENT_OBSERVABILITY_ENTRY> entries =
            m_Model->ObservabilityEntries( 128 );
    view.m_LogEntryCount = entries.size();
    view.m_LogSummary = compactObservabilitySummary( entries, 6 );
    return AiAgentPanelSemanticTree( view );
}


AI_PANEL_STATE_RECORD AI_AGENT_PANEL::SemanticPanelStateRecord() const
{
    return AiAgentPanelSemanticStateRecord( SemanticUiTree() );
}


AI_CONTEXT_SNAPSHOT AI_AGENT_PANEL::baseContextSnapshot( AI_WORKSPACE_CAPTURE aCapture ) const
{
    AI_CONTEXT_SNAPSHOT snapshot;

    if( m_ContextProvider )
        snapshot = m_ContextProvider( aCapture );

    if( snapshot.m_EditorKind == AI_EDITOR_KIND::Unknown )
        snapshot.m_EditorKind = m_EditorKind;

    return snapshot;
}


AI_CONTEXT_SNAPSHOT AI_AGENT_PANEL::contextSnapshotWithPanelState( AI_WORKSPACE_CAPTURE aCapture ) const
{
    AI_CONTEXT_SNAPSHOT snapshot = baseContextSnapshot( aCapture );

    AiUpsertPanelStateRecord( snapshot, SemanticPanelStateRecord() );
    return snapshot;
}


AI_SEMANTIC_UI_ACTION_RESULT AI_AGENT_PANEL::InvokeSemanticUiAction(
        const AI_SEMANTIC_UI_ACTION_REQUEST& aRequest )
{
    const AI_SEMANTIC_UI_TREE tree = SemanticUiTree();
    const AI_SEMANTIC_UI_NODE* node = tree.FindNode( aRequest.m_NodeId );

    if( !node )
        return semanticActionError( wxS( "unknown_node" ), aRequest.m_NodeId );

    if( !node->m_Enabled )
        return semanticActionError( wxS( "disabled_node" ), aRequest.m_NodeId );

    if( aRequest.m_NodeId == wxS( "agent.input" )
        && aRequest.m_Action == wxS( "set_text" ) )
    {
        if( !aRequest.m_HasText )
            return semanticActionError( wxS( "missing_text" ),
                                        wxS( "set_text requires text" ) );

        if( !m_Input )
            return semanticActionError( wxS( "unavailable_node" ), aRequest.m_NodeId );

        m_Input->SetValue( aRequest.m_Text );
        m_Input->SetFocus();
        updateComposerStatus();
        return semanticActionOk( wxS( "agent.input" ) );
    }

    if( aRequest.m_NodeId == wxS( "agent.next_action.toggle" )
        && aRequest.m_Action == wxS( "toggle" ) )
    {
        const bool enabled = aRequest.m_Checked.value_or( !NextActionAgentEnabled() );
        SetNextActionAgentEnabled( enabled );
        return semanticActionOk( wxS( "agent.next_action.toggle" ) );
    }

    if( aRequest.m_Action != wxS( "invoke" ) )
        return semanticActionError( wxS( "unsupported_action" ), aRequest.m_Action );

    if( aRequest.m_NodeId == wxS( "agent.send" ) )
    {
        SendCurrentText();
        return semanticActionOk( wxS( "agent.input" ) );
    }

    if( aRequest.m_NodeId == wxS( "agent.stop" ) )
    {
        stopActiveWork();
        return semanticActionOk();
    }

    if( aRequest.m_NodeId == wxS( "agent.model.settings" ) )
    {
        ShowModelSettingsDialog();
        return semanticActionOk( wxS( "agent.model.settings" ) );
    }

    if( aRequest.m_NodeId == wxS( "agent.recovery.execute" ) )
    {
        if( !aRequest.m_UserConfirmed )
            return semanticActionError(
                    wxS( "confirmation_required" ),
                    wxS( "agent.recovery.execute requires user confirmation" ) );

        return RecoverLatestProviderFailure()
                       ? semanticActionOk()
                       : semanticActionError( wxS( "action_failed" ),
                                              aRequest.m_NodeId );
    }

    return semanticActionError( wxS( "unsupported_action" ), aRequest.m_NodeId );
}


bool AI_AGENT_PANEL::RecoverLatestProviderFailure()
{
    if( !m_AcceptAdapter )
        return false;

    AI_PROVIDER_RECOVERY_POLICY chatRecovery =
            m_Model->LatestChatProviderRecoveryPolicy();
    AI_PROVIDER_RECOVERY_POLICY nextActionRecovery =
            m_Model->LatestNextActionProviderRecoveryPolicy();

    if( !chatRecovery.m_Available && !nextActionRecovery.m_Available )
        return false;

    const bool useNextAction =
            nextActionRecovery.m_Available
            && ( !chatRecovery.m_Available
                 || nextActionRecovery.m_RequestId > chatRecovery.m_RequestId );

    AI_CONTEXT_SNAPSHOT snapshot = contextSnapshotWithPanelState();

    AI_PROVIDER_RECOVERY_PREFLIGHT_CONTEXT recoveryContext;
    recoveryContext.m_DocumentRevision = snapshot.m_Version.m_DocumentRevision;

    AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_OPTIONS options;
    options.m_UserReviewed = true;
    options.m_Reviewer = wxS( "agent.panel" );
    options.m_ReviewNote = wxS( "confirmed semantic provider recovery action" );

    AI_ACTIVITY_RECORD requestRecord;
    requestRecord.m_Kind = AI_ACTIVITY_KIND::UserAction;
    requestRecord.m_EditorKind = m_EditorKind;
    requestRecord.m_ActionName = wxS( "provider_recovery.replay" );
    requestRecord.m_Allowed = true;
    requestRecord.m_Message =
            useNextAction ? wxS( "Next Action provider recovery replay requested." )
                          : wxS( "Chat provider recovery replay requested." );
    m_Model->RecordActivity( std::move( requestRecord ) );

    AI_PROVIDER_RECOVERY_REPLAY_EXECUTION_RESULT result =
            useNextAction
                    ? m_Model->ExecuteNextActionProviderRecoveryReplayRequest(
                              recoveryContext, options, *m_AcceptAdapter )
                    : m_Model->ExecuteChatProviderRecoveryReplayRequest(
                              recoveryContext, options, *m_AcceptAdapter );

    AI_ACTIVITY_RECORD resultRecord;
    resultRecord.m_Kind = AI_ACTIVITY_KIND::ToolResult;
    resultRecord.m_EditorKind = m_EditorKind;
    resultRecord.m_ActionName = wxS( "provider_recovery.replay" );
    resultRecord.m_ResultJson = result.m_ResultJson;
    resultRecord.m_ErrorCode = result.m_ErrorCode;
    resultRecord.m_Allowed = result.m_Ok;
    resultRecord.m_Executed = result.m_Ok;
    resultRecord.m_Message = result.m_Message;
    m_Model->RecordActivity( std::move( resultRecord ) );

    updateComposerStatus();
    return result.m_Ok;
}


bool AI_AGENT_PANEL::PreviewLatestSuggestion()
{
    std::optional<uint64_t> suggestionId = m_Model->LatestActiveSuggestionId();

    if( !suggestionId )
        return false;

    if( !m_PreviewSuggestionHandler )
        return false;

    bool handled = m_PreviewSuggestionHandler( *m_Model, *suggestionId );
    RefreshSuggestions();
    updateComposerStatus();
    return handled;
}


bool AI_AGENT_PANEL::AcceptLatestSuggestion()
{
    std::optional<uint64_t> suggestionId = m_Model->LatestActiveSuggestionId();

    if( !suggestionId )
        return false;

    if( !m_AcceptSuggestionHandler )
        return false;

    AI_NEXT_ACTION_CONTEXT_VERSION contextVersion =
            AiNextActionContextVersionFromSnapshot( baseContextSnapshot( AI_WORKSPACE_CAPTURE::Event ),
                                                    m_NextActionTickSequence );
    bool handled = m_AcceptSuggestionHandler( *m_Model, *suggestionId,
                                              contextVersion );
    if( handled )
        m_LastNextActionTickFingerprint.Clear();

    RefreshSuggestions();
    updateComposerStatus();
    return handled;
}


bool AI_AGENT_PANEL::RejectLatestSuggestion()
{
    std::optional<uint64_t> suggestionId = m_Model->LatestActiveSuggestionId();

    if( !suggestionId )
        return false;

    bool handled = m_RejectSuggestionHandler
                         ? m_RejectSuggestionHandler( *m_Model, *suggestionId )
                         : m_Model->RejectSuggestion( *suggestionId );

    RefreshSuggestions();
    updateComposerStatus();
    return handled;
}


bool AI_AGENT_PANEL::HandlePreviewShortcut( int aKeyCode, bool aHasModifier,
                                            bool aFocusInsideAgentPanel, uint64_t aDisplayedId )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = NextActionAgentEnabled();
    auto active = m_Model->LatestActiveSuggestionId();
    view.m_HasActiveSuggestion = active && ( !aDisplayedId || *active == aDisplayedId );
    view.m_HasModifier = aHasModifier;
    view.m_FocusInsideAgentPanel = aFocusInsideAgentPanel;

    switch( AiAgentPreviewShortcutAction( view, aKeyCode ) )
    {
    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept:
        return AcceptLatestSuggestion();

    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject:
        return RejectLatestSuggestion();

    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore:
        break;
    }

    return false;
}


bool AI_AGENT_PANEL::HandlePreviewPointer( bool aFocusInsideAgentPanel )
{
    AI_AGENT_PREVIEW_SHORTCUT_VIEW view;
    view.m_NextActionAgentEnabled = NextActionAgentEnabled();
    view.m_HasActiveSuggestion = m_Model->LatestActiveSuggestionId().has_value();
    view.m_FocusInsideAgentPanel = aFocusInsideAgentPanel;

    switch( AiAgentPreviewPointerAction( view ) )
    {
    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Reject:
        return RejectLatestSuggestion();

    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Accept:
    case AI_AGENT_PREVIEW_SHORTCUT_ACTION::Ignore:
        break;
    }

    return false;
}


bool AI_AGENT_PANEL::HandleNextActionSemanticEvent( const wxString& aReason )
{
    if( !NextActionAgentEnabled() || !m_ContextProvider )
        return false;

    AI_CONTEXT_SNAPSHOT snapshot = m_CaptureNextActionSlot ? m_CaptureNextActionSlot()
            : baseContextSnapshot( AI_WORKSPACE_CAPTURE::Event );

    const wxString fingerprint = AiAgentNextActionTickFingerprint( snapshot );
    switch( AiAgentNextActionSlotChange( m_LastNextActionTickFingerprint, fingerprint,
                                         nextActionSuggestionUpdateInFlight() ) )
    {
    case AI_NEXT_ACTION_SLOT_CHANGE::Unchanged:
        return false;
    case AI_NEXT_ACTION_SLOT_CHANGE::Supersede:
        if( !m_NextActionSemanticTickPending )
            m_NextActionUpdateState->m_Generation.fetch_add( 1 );
        m_NextActionSemanticTickPending = true;
        m_DeferredNextActionReason = aReason;
        m_LastNextActionTickFingerprint.Clear();
        return false;
    case AI_NEXT_ACTION_SLOT_CHANGE::Withdraw:
        m_LastNextActionTickFingerprint.Clear();
        expireWorkspaceSuggestions();
        RefreshSuggestions();
        return false;
    case AI_NEXT_ACTION_SLOT_CHANGE::Dispatch:
        m_LastNextActionTickFingerprint = fingerprint;
        expireWorkspaceSuggestions();
        break;
    }

    nlohmann::json args = {
        { "schema", { { "name", "kisurf.ai.next_action_semantic_tick" },
                      { "version", 1 } } },
        { "reason", toUtf8String( aReason ) },
        { "fingerprint", toUtf8String( fingerprint ) },
        { "dynamic_context", toUtf8String( AiDynamicContextKind( snapshot ) ) },
        { "tool_state", toUtf8String( snapshot.m_ToolState.KindAsString() ) }
    };

    AI_ACTIVITY_RECORD record;
    record.m_Kind = AI_ACTIVITY_KIND::UserAction;
    record.m_EditorKind = m_EditorKind;
    record.m_ActionName = wxS( "agent.next_action.semantic_tick" );
    record.m_ArgumentsJson = fromUtf8String( args.dump() );
    record.m_Allowed = true;
    record.m_Executed = true;
    record.m_Message = wxS( "Next Action Agent semantic tick." );
    AI_ACTIVITY_RECORD activity = m_Model->RecordActivity( std::move( record ) );
    m_NextActionTickSequence = activity.m_Sequence;
    saveWorkspaceContextStateFromContext( snapshot, activity );

    queueNextActionSuggestionUpdate( std::move( snapshot ), std::move( activity ),
                                     aReason );
    RefreshSuggestions();
    updateComposerStatus();
    return true;
}


void AI_AGENT_PANEL::RefreshTimeline()
{
    if( !m_Timeline )
        return;

    m_Timeline->SetPage( AiAgentTimelineHtml( m_TimelineHistory ) );
    m_Timeline->Refresh();
    m_Timeline->Update();
    m_Timeline->Scroll( 0, m_Timeline->GetScrollRange( wxVERTICAL ) );
}


void AI_AGENT_PANEL::OnTimelineLinkClicked( wxHtmlLinkEvent& aEvent )
{
    const wxString href = aEvent.GetLinkInfo().GetHref();
    const wxString prefix = wxS( "kisurf://timeline/reasoning/" );

    if( !href.StartsWith( prefix ) )
    {
        aEvent.Skip();
        return;
    }

    const wxString itemId = href.Mid( prefix.length() );
    const bool toggled = AiAgentToggleTimelineReasoning(
                                 m_TimelineHistory, itemId )
                         || AiAgentToggleTimelineReasoning(
                                 m_StreamingTimelineItems, itemId );
    aEvent.Skip( false );

    if( !toggled )
        return;

    if( m_ChatSendInFlight )
        renderPendingChatRequest();
    else
        RefreshTimeline();
}


void AI_AGENT_PANEL::renderPendingChatRequest()
{
    if( m_Timeline )
    {
        std::vector<AI_AGENT_TIMELINE_ITEM> pendingMessages = m_TimelineHistory;
        pendingMessages.insert( pendingMessages.end(),
                                m_StreamingTimelineItems.begin(),
                                m_StreamingTimelineItems.end() );

        m_Timeline->SetPage( AiAgentTimelineHtml( pendingMessages ) );
        m_Timeline->Refresh();
        m_Timeline->Update();
        m_Timeline->Scroll( 0, m_Timeline->GetScrollRange( wxVERTICAL ) );
    }

    Layout();
    Update();
}


void AI_AGENT_PANEL::commitStreamingTimeline()
{
    for( AI_AGENT_TIMELINE_ITEM& item : m_StreamingTimelineItems )
        m_TimelineHistory.push_back( std::move( item ) );

    m_StreamingTimelineItems.clear();
}


wxString AI_AGENT_PANEL::nextTimelineItemId( const wxString& aPrefix )
{
    return wxString::Format( wxS( "%s-%llu" ), aPrefix,
                             static_cast<unsigned long long>(
                                     m_NextTimelineItemId++ ) );
}


void AI_AGENT_PANEL::handlePreparedChatStreamEvent(
        const AI_RUNTIME_STREAM_EVENT& aEvent, uint64_t aGeneration )
{
    if( !m_ChatSendInFlight || !m_ChatSendState
        || m_ChatSendState->m_Generation.load() != aGeneration )
    {
        return;
    }

    m_StreamingTimelineItems = AiAgentTimelineItemsAfterEvent(
            std::move( m_StreamingTimelineItems ), aEvent );

    renderPendingChatRequest();
    updateComposerStatus();
}


void AI_AGENT_PANEL::RefreshSuggestions()
{
    updateModeControls();
    updateComposerStatus();
}


void AI_AGENT_PANEL::RecordActivity( AI_ACTIVITY_RECORD aRecord )
{
    AI_ACTIVITY_RECORD activity = m_Model->RecordActivity( std::move( aRecord ) );

    if( m_ContextProvider && NextActionAgentEnabled()
        && AiAgentActivityIsNextActionSemanticBoundary( activity ) )
    {
        QueueNextActionSemanticEvent( wxS( "activity" ) );
    }

    updateComposerStatus();
}


void AI_AGENT_PANEL::updateModeControls()
{
    updateComposerStatus();
    Layout();
}


void AI_AGENT_PANEL::updateComposerStatus()
{
    if( !m_ComposerStatus )
        return;

    AI_AGENT_COMPOSER_STATUS_VIEW view;
    view.m_NextActionAgentEnabled = m_Model->NextActionAgentEnabled();
    view.m_NextActionAgentBusy = nextActionSuggestionUpdateInFlight();
    view.m_ChatAgentBusy = m_ChatSendInFlight;
    view.m_InputHasText = m_Input && m_Model->CanSend( m_Input->GetValue() );
    view.m_HasActiveSuggestion = m_Model->LatestActiveSuggestionId().has_value();
    view.m_LatestRequestId = m_Model->LastRequestId();
    view.m_LastRequestCancelled = m_Model->LastRequestCancelled();

    if( m_SendButton )
        m_SendButton->Enable( view.m_InputHasText && !view.m_ChatAgentBusy );

    if( m_StopButton )
        m_StopButton->Enable( view.m_ChatAgentBusy || nextActionSuggestionUpdateInFlight() );

    m_ComposerStatus->SetLabel( AiAgentComposerStatusText( view ) );
    m_ComposerStatus->Wrap( -1 );
    Layout();
}


void AI_AGENT_PANEL::queueNextActionSuggestionUpdate( AI_CONTEXT_SNAPSHOT aSnapshot,
                                                      AI_ACTIVITY_RECORD aActivity,
                                                      wxString aReason )
{
    if( !m_NextActionUpdateState )
        return;

    std::shared_ptr<NEXT_ACTION_UPDATE_STATE> state = m_NextActionUpdateState;
    const uint64_t generation = state->m_Generation.fetch_add( 1 ) + 1;
    m_NextActionSemanticTickPending = false;

    AI_AGENT_NEXT_ACTION_UPDATE_VIEW view;
    view.m_NextActionAgentEnabled = NextActionAgentEnabled();
    view.m_HasContextProvider = static_cast<bool>( m_ContextProvider );
    view.m_UpdateInFlight = state->m_InFlight.load();

    if( AiAgentNextActionUpdateAction( view )
        != AI_AGENT_NEXT_ACTION_UPDATE_ACTION::QueueAsync )
    {
        return;
    }

    bool expected = false;

    if( !state->m_InFlight.compare_exchange_strong( expected, true ) )
        return;

    std::shared_ptr<AI_AGENT_PANEL_MODEL> model = m_Model;

    std::thread(
            [state, panel = this, model = std::move( model ), generation,
             snapshot = std::move( aSnapshot ),
             activity = std::move( aActivity ),
             reason = std::move( aReason )]() mutable
            {
                std::optional<AI_SUGGESTION_RECORD> suggestion;

                suggestion = model->UpdateNextActionSuggestionsIfEnabled(
                        std::move( snapshot ), std::move( activity ), reason,
                        [state, generation]()
                        {
                            return !state->m_Alive.load()
                                   || generation
                                              != state->m_Generation.load();
                        } );

                if( !state->m_Alive.load() || !wxTheApp )
                {
                    state->m_InFlight.store( false );
                    return;
                }

                wxTheApp->CallAfter(
                        [state, panel, model, generation,
                         suggestion = std::move( suggestion )]() mutable
                        {
                            state->m_InFlight.store( false );

                            if( !state->m_Alive.load() )
                                return;

                            const bool stale =
                                    generation != state->m_Generation.load();

                            if( stale && suggestion && suggestion->m_Id != 0 )
                                model->ExpireSuggestion( suggestion->m_Id );

                            if( !stale )
                            {
                                panel->finishNextActionSuggestionUpdate(
                                        generation, std::move( suggestion ) );
                            }

                            panel->resumeDeferredNextActionSemanticEvent();
                        } );
            } )
            .detach();

    updateComposerStatus();
}


void AI_AGENT_PANEL::QueueNextActionSemanticEvent( const wxString& aReason )
{
    if( !NextActionAgentEnabled() || !m_ContextProvider )
        return;

    m_DeferredNextActionReason = aReason;
    if( m_NextActionDispatchQueued )
        return;

    m_NextActionDispatchQueued = true;
    std::shared_ptr<NEXT_ACTION_UPDATE_STATE> state = m_NextActionUpdateState;
    CallAfter(
            [this, state]()
            {
                if( !state || !state->m_Alive.load()
                    || !m_NextActionDispatchQueued )
                {
                    return;
                }

                m_NextActionDispatchQueued = false;
                wxString reason = m_DeferredNextActionReason;
                m_DeferredNextActionReason.clear();

                if( reason.IsEmpty() )
                    reason = wxS( "semantic_event" );

                HandleNextActionSemanticEvent( reason );
            } );
    updateComposerStatus();
}


void AI_AGENT_PANEL::resumeDeferredNextActionSemanticEvent()
{
    if( !m_NextActionSemanticTickPending )
    {
        updateComposerStatus();
        return;
    }

    const wxString reason = m_DeferredNextActionReason.IsEmpty()
                                    ? wxString( wxS( "activity" ) )
                                    : m_DeferredNextActionReason;
    m_NextActionSemanticTickPending = false;

    if( NextActionAgentEnabled() )
        QueueNextActionSemanticEvent( reason );
    else
        updateComposerStatus();
}


void AI_AGENT_PANEL::finishNextActionSuggestionUpdate(
        uint64_t aGeneration,
        std::optional<AI_SUGGESTION_RECORD> aSuggestion )
{
    wxUnusedVar( aGeneration );

    std::optional<AI_SUGGESTION_RECORD> stored;

    if( aSuggestion )
    {
        if( aSuggestion->m_Id != 0 )
            stored = m_Model->FindSuggestion( aSuggestion->m_Id );

        if( !stored )
            stored = m_Model->AddSuggestion( std::move( *aSuggestion ) );
    }

    AI_AGENT_NEXT_ACTION_PREVIEW_VIEW previewView;
    previewView.m_NextActionAgentEnabled = NextActionAgentEnabled();
    previewView.m_HasNewSuggestion = stored.has_value();
    previewView.m_HasPreviewHandler = static_cast<bool>( m_PreviewSuggestionHandler );

    if( stored )
    {
        previewView.m_CanPreviewSuggestion =
                m_Model->CanPreviewSuggestion( stored->m_Id );
        previewView.m_TargetsWorkspacePreview =
                AiAgentSuggestionTargetsWorkspacePreview( *stored );
        previewView.m_TargetsAutomaticPreview =
                AiAgentSuggestionTargetsAutomaticPreview( *stored );
    }

    if( AiAgentShouldAutoPreviewNextActionSuggestion( previewView ) )
    {
        if( !PreviewLatestSuggestion() && stored )
            m_Model->ExpireSuggestion( stored->m_Id );
    }
    else
        RefreshSuggestions();

    updateComposerStatus();
}


bool AI_AGENT_PANEL::nextActionSuggestionUpdateInFlight() const
{
    return m_NextActionUpdateState
           && m_NextActionUpdateState->m_InFlight.load();
}


void AI_AGENT_PANEL::saveWorkspaceContextStateFromContext( const AI_CONTEXT_SNAPSHOT& aSnapshot,
                                                           const AI_ACTIVITY_RECORD& aActivity )
{
    AI_AGENT_WORKSPACE_CONTEXT_KIND mode = AiAgentWorkspaceContextForToolState( aSnapshot.m_ToolState.m_Kind );
    m_Model->SetActiveWorkspaceContext( mode );

    AI_AGENT_WORKSPACE_CONTEXT_STATE state;
    state.m_ContextKind = mode;
    state.m_Title = AiAgentWorkspaceContextTitle( mode );
    state.m_StateJson = aSnapshot.m_ToolState.m_ModeContextJson;
    state.m_LastActivitySequence = aActivity.m_Sequence;
    m_Model->SaveWorkspaceContextState( std::move( state ) );
    updateModeControls();
    updateComposerStatus();
}
