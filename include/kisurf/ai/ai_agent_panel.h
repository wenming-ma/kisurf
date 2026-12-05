#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_activity_log.h>
#include <kisurf/ai/ai_agent_panel_base.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_model_config.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_semantic_ui.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include <wx/timer.h>

class wxCommandEvent;
class wxHtmlLinkEvent;
class AI_ACCEPT_APPLY_ADAPTER;
class AI_SESSION_TOOL_CALL_HANDLER;
class AI_SESSION_PREVIEW_SERVICE;
class AI_SESSION_SHADOW_BOARD_SEEDER;
class AI_SESSION_VALIDATION_SERVICE;
struct AI_BOARD_VIEW_RESULT;

struct KICOMMON_API AI_AGENT_COMPOSER_STATUS_VIEW
{
    bool                 m_NextActionAgentEnabled = false;
    bool                 m_NextActionAgentBusy = false;
    bool                 m_ChatAgentBusy = false;
    bool                 m_InputHasText = false;
    bool                 m_HasActiveSuggestion = false;
    uint64_t             m_LatestRequestId = 0;
    bool                 m_LastRequestCancelled = false;
};

enum class AI_AGENT_PREVIEW_SHORTCUT_ACTION
{
    Ignore,
    Accept,
    Reject
};

struct KICOMMON_API AI_AGENT_PREVIEW_SHORTCUT_VIEW
{
    bool m_NextActionAgentEnabled = false;
    bool m_HasActiveSuggestion = false;
    bool m_FocusInsideAgentPanel = false;
    bool m_HasModifier = false;
};

struct KICOMMON_API AI_AGENT_NEXT_ACTION_PREVIEW_VIEW
{
    bool m_NextActionAgentEnabled = false;
    bool m_HasNewSuggestion = false;
    bool m_HasPreviewHandler = false;
    bool m_CanPreviewSuggestion = false;
    bool m_TargetsWorkspacePreview = false;
    bool m_TargetsAutomaticPreview = false;
};

enum class AI_AGENT_NEXT_ACTION_UPDATE_ACTION
{
    Ignore,
    QueueAsync,
    DropWhileBusy
};

struct KICOMMON_API AI_AGENT_NEXT_ACTION_UPDATE_VIEW
{
    bool m_NextActionAgentEnabled = false;
    bool m_HasContextProvider = false;
    bool m_UpdateInFlight = false;
};

enum class AI_AGENT_TIMELINE_ITEM_KIND
{
    User,
    Reasoning,
    Assistant,
    Tool,
    System
};

enum class AI_AGENT_TIMELINE_ITEM_STATUS
{
    Complete,
    Streaming,
    Running,
    Succeeded,
    Failed,
    Stopped
};

struct KICOMMON_API AI_AGENT_TIMELINE_ITEM
{
    wxString                      m_Id;
    uint64_t                      m_RequestId = 0;
    AI_AGENT_TIMELINE_ITEM_KIND   m_Kind = AI_AGENT_TIMELINE_ITEM_KIND::Assistant;
    AI_AGENT_TIMELINE_ITEM_STATUS m_Status = AI_AGENT_TIMELINE_ITEM_STATUS::Complete;
    wxString                      m_Title;
    wxString                      m_Text;
    wxString                      m_ToolCallId;
    size_t                        m_ProviderRound = 0;
    uint64_t                      m_ElapsedMilliseconds = 0;
    uint64_t                      m_FirstOutputMilliseconds = 0;
    size_t                        m_ProviderRetryCount = 0;
    bool                          m_Expanded = false;
};

class KICOMMON_API AI_AGENT_PANEL : public AI_AGENT_PANEL_BASE
{
public:
    using CONTEXT_PROVIDER = std::function<AI_CONTEXT_SNAPSHOT( AI_WORKSPACE_CAPTURE )>;
    using EDITOR_READ = std::function<bool( std::function<bool()> )>;
    using CANVAS_INSPECTOR = std::function<std::shared_ptr<AI_CONTEXT_SNAPSHOT>( const EDITOR_READ& )>;
    using SUGGESTION_PREVIEW_HANDLER =
            std::function<bool( AI_AGENT_PANEL_MODEL& aModel, uint64_t aSuggestionId )>;
    using SUGGESTION_ACCEPT_HANDLER =
            std::function<bool( AI_AGENT_PANEL_MODEL& aModel, uint64_t aSuggestionId,
                                const AI_NEXT_ACTION_CONTEXT_VERSION& aCurrentContextVersion )>;
    using SUGGESTION_REJECT_HANDLER =
            std::function<bool( AI_AGENT_PANEL_MODEL& aModel, uint64_t aSuggestionId )>;

    AI_AGENT_PANEL( wxWindow* aParent, AI_EDITOR_KIND aEditorKind,
                    CONTEXT_PROVIDER aContextProvider = {},
                    std::function<AI_CONTEXT_SNAPSHOT()> aCaptureNextActionSlot = {} );
    ~AI_AGENT_PANEL() override;

    void SendCurrentText();
    void StartNewChat();
    void RefreshTimeline();
    void RefreshSuggestions();
    void RecordActivity( AI_ACTIVITY_RECORD aRecord );
    void SetNextActionAgentEnabled( bool aEnabled );
    bool NextActionAgentEnabled() const;
    bool ShowModelSettingsDialog();
    AI_SEMANTIC_UI_TREE SemanticUiTree() const;
    AI_PANEL_STATE_RECORD SemanticPanelStateRecord() const;
    AI_SEMANTIC_UI_ACTION_RESULT InvokeSemanticUiAction(
            const AI_SEMANTIC_UI_ACTION_REQUEST& aRequest );
    void ConfigureActionToolCalls(
            std::function<AI_BOARD_VIEW_RESULT()> aCaptureLiveView,
            AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter = nullptr,
            AI_SESSION_PREVIEW_SERVICE* aPreviewService = nullptr,
            AI_SESSION_SHADOW_BOARD_SEEDER* aShadowBoardSeeder = nullptr,
            AI_SESSION_VALIDATION_SERVICE* aValidationService = nullptr,
            CANVAS_INSPECTOR aInspectCanvas = {} );
    void ConfigureSuggestionReview( SUGGESTION_PREVIEW_HANDLER aPreviewHandler,
                                    SUGGESTION_ACCEPT_HANDLER aAcceptHandler,
                                    SUGGESTION_REJECT_HANDLER aRejectHandler =
                                            SUGGESTION_REJECT_HANDLER(),
                                    std::function<void()> aWithdrawPreview = {} );
    bool PreviewLatestSuggestion();
    bool AcceptLatestSuggestion();
    bool RejectLatestSuggestion();
    bool RecoverLatestProviderFailure();
    bool HandlePreviewShortcut( int aKeyCode, bool aHasModifier = false,
                                bool aFocusInsideAgentPanel = false, uint64_t aDisplayedId = 0 );
    bool HandlePreviewPointer( bool aFocusInsideAgentPanel = false );
    bool HandleNextActionSemanticEvent(
            const wxString& aReason = wxS( "semantic_event" ) );
    void QueueNextActionSemanticEvent(
            const wxString& aReason = wxS( "semantic_event" ) );

private:
    struct CHAT_SEND_STATE
    {
        std::atomic_bool      m_Alive{ true };
        std::atomic<uint64_t> m_Generation{ 0 };
    };

    void OnModelSettings( wxCommandEvent& aEvent ) override;
    void OnNewChat( wxCommandEvent& aEvent ) override;
    void OnNextActionAgentToggled( wxCommandEvent& aEvent ) override;
    void OnPromptTextChanged( wxCommandEvent& aEvent ) override;
    void OnPromptEnter( wxCommandEvent& aEvent ) override;
    void OnSend( wxCommandEvent& aEvent ) override;
    void OnStop( wxCommandEvent& aEvent ) override;
    void stopActiveWork();
    void OnTimelineLinkClicked( wxHtmlLinkEvent& aEvent ) override;
    void OnChatStartTimer( wxTimerEvent& aEvent );

    AI_CONTEXT_SNAPSHOT baseContextSnapshot( AI_WORKSPACE_CAPTURE aCapture ) const;
    AI_CONTEXT_SNAPSHOT contextSnapshotWithPanelState(
            AI_WORKSPACE_CAPTURE aCapture = AI_WORKSPACE_CAPTURE::Inspection ) const;
    void updateModeControls();
    void updateComposerStatus();
    void saveWorkspaceContextStateFromContext( const AI_CONTEXT_SNAPSHOT& aSnapshot,
                                               const AI_ACTIVITY_RECORD& aActivity );
    void queueNextActionSuggestionUpdate( AI_CONTEXT_SNAPSHOT aSnapshot,
                                          AI_ACTIVITY_RECORD aActivity,
                                          wxString aReason );
    void finishNextActionSuggestionUpdate(
            uint64_t aGeneration,
            std::optional<AI_SUGGESTION_RECORD> aSuggestion );
    void resumeDeferredNextActionSemanticEvent();
    bool nextActionSuggestionUpdateInFlight() const;
    void renderPendingChatRequest();
    void commitStreamingTimeline();
    void handlePreparedChatStreamEvent( const AI_RUNTIME_STREAM_EVENT& aEvent,
                                        uint64_t aGeneration );
    wxString nextTimelineItemId( const wxString& aPrefix );
    void prepareAndRunPendingChatRequest( wxString aText, uint64_t aGeneration );
    void runPreparedChatRequest( std::shared_ptr<AI_AGENT_PANEL_MODEL> aModel,
                                 std::shared_ptr<CHAT_SEND_STATE> aChatState,
                                 AI_CHAT_REQUEST_STATE aState,
                                 uint64_t aGeneration );

    AI_EDITOR_KIND                            m_EditorKind;
    CONTEXT_PROVIDER                          m_ContextProvider;
    std::function<AI_CONTEXT_SNAPSHOT()>      m_CaptureNextActionSlot;
    std::shared_ptr<AI_AGENT_PANEL_MODEL>     m_Model;
    AI_ACTIVITY_LOG                           m_ToolActivityLog;
    std::unique_ptr<AI_TOOL_CALL_HANDLER>     m_ToolCallHandler;
    std::unique_ptr<AI_TOOL_CALL_HANDLER>     m_RuntimeToolCallHandler;
    std::unique_ptr<AI_TOOL_REGISTRY>         m_ToolRegistry;
    std::unique_ptr<AI_TOOL_EXECUTOR>         m_ToolExecutor;
    std::unique_ptr<AI_SESSION_PREVIEW_SERVICE>
            m_MarshalledNextActionPreviewService;
    std::unique_ptr<AI_SESSION_SHADOW_BOARD_SEEDER>
            m_MarshalledNextActionShadowBoardSeeder;
    std::unique_ptr<AI_SESSION_VALIDATION_SERVICE>
            m_MarshalledNextActionValidationService;
    AI_SESSION_TOOL_CALL_HANDLER*             m_SessionToolCallHandler = nullptr;
    bool                                      m_HasSessionPreviewService = false;
    bool                                      m_HasSessionAcceptAdapter = false;
    AI_ACCEPT_APPLY_ADAPTER*                  m_AcceptAdapter = nullptr;
    SUGGESTION_PREVIEW_HANDLER                m_PreviewSuggestionHandler;
    SUGGESTION_ACCEPT_HANDLER                 m_AcceptSuggestionHandler;
    SUGGESTION_REJECT_HANDLER                 m_RejectSuggestionHandler;
    std::function<void()>                     m_WithdrawPreview;
    void expireWorkspaceSuggestions();

    struct NEXT_ACTION_UPDATE_STATE
    {
        std::atomic_bool     m_Alive{ true };
        std::atomic_bool     m_InFlight{ false };
        std::atomic<uint64_t> m_Generation{ 0 };
    };

    std::shared_ptr<NEXT_ACTION_UPDATE_STATE> m_NextActionUpdateState;
    std::shared_ptr<CHAT_SEND_STATE>         m_ChatSendState;
    wxTimer                                  m_ChatStartTimer;
    wxString                                 m_LastNextActionTickFingerprint;
    uint64_t                                 m_NextActionTickSequence = 0;
    wxString                                 m_DeferredNextActionReason;
    bool                                     m_NextActionSemanticTickPending = false;
    bool                                     m_NextActionDispatchQueued = false;
    bool                                     m_ChatSendInFlight = false;
    std::vector<AI_AGENT_TIMELINE_ITEM>      m_TimelineHistory;
    std::vector<AI_AGENT_TIMELINE_ITEM>      m_StreamingTimelineItems;
    uint64_t                                 m_NextTimelineItemId = 1;
    wxString                                 m_DeferredChatText;
    AI_RUNTIME_REQUEST_HANDLE                m_DeferredChatHandle;
    uint64_t                                 m_DeferredChatGeneration = 0;
};

KICOMMON_API wxString AiAgentWorkspaceContextTitle( AI_AGENT_WORKSPACE_CONTEXT_KIND aMode );
KICOMMON_API AI_AGENT_WORKSPACE_CONTEXT_KIND AiAgentWorkspaceContextForToolState(
        AI_TOOL_STATE_KIND aKind );
KICOMMON_API wxString AiAgentTimelineHtml(
        const std::vector<AI_AGENT_TIMELINE_ITEM>& aItems );
KICOMMON_API std::vector<AI_AGENT_TIMELINE_ITEM> AiAgentTimelineItemsFromMessages(
        const std::vector<AI_AGENT_MESSAGE>& aMessages );
KICOMMON_API wxString AiAgentSuggestionSummary( const AI_SUGGESTION_RECORD& aSuggestion );
KICOMMON_API wxString AiAgentObservabilityEntryText(
        const AI_AGENT_OBSERVABILITY_ENTRY& aEntry );
KICOMMON_API wxString AiAgentComposerStatusText(
        const AI_AGENT_COMPOSER_STATUS_VIEW& aView );
KICOMMON_API std::vector<AI_AGENT_TIMELINE_ITEM> AiAgentTimelineItemsAfterEvent(
        std::vector<AI_AGENT_TIMELINE_ITEM> aItems,
        const AI_RUNTIME_STREAM_EVENT& aEvent );
KICOMMON_API bool AiAgentToggleTimelineReasoning(
        std::vector<AI_AGENT_TIMELINE_ITEM>& aItems,
        const wxString& aItemId );
KICOMMON_API AI_AGENT_PREVIEW_SHORTCUT_ACTION AiAgentPreviewShortcutAction(
        const AI_AGENT_PREVIEW_SHORTCUT_VIEW& aView, int aKeyCode );
KICOMMON_API AI_AGENT_PREVIEW_SHORTCUT_ACTION AiAgentPreviewPointerAction(
        const AI_AGENT_PREVIEW_SHORTCUT_VIEW& aView );
KICOMMON_API bool AiAgentSuggestionTargetsWorkspacePreview(
        const AI_SUGGESTION_RECORD& aSuggestion );
KICOMMON_API bool AiAgentSuggestionTargetsAutomaticPreview(
        const AI_SUGGESTION_RECORD& aSuggestion );
KICOMMON_API bool AiAgentShouldAutoPreviewNextActionSuggestion(
        const AI_AGENT_NEXT_ACTION_PREVIEW_VIEW& aView );
KICOMMON_API AI_AGENT_NEXT_ACTION_UPDATE_ACTION AiAgentNextActionUpdateAction(
        const AI_AGENT_NEXT_ACTION_UPDATE_VIEW& aView );
KICOMMON_API bool AiAgentActivityIsNextActionSemanticBoundary(
        const AI_ACTIVITY_RECORD& aActivity );
KICOMMON_API bool AiAgentSnapshotNeedsNextActionTick(
        const AI_CONTEXT_SNAPSHOT& aSnapshot );
KICOMMON_API wxString AiAgentNextActionTickFingerprint(
        const AI_CONTEXT_SNAPSHOT& aSnapshot );
enum class AI_NEXT_ACTION_SLOT_CHANGE { Unchanged, Supersede, Withdraw, Dispatch };
KICOMMON_API AI_NEXT_ACTION_SLOT_CHANGE AiAgentNextActionSlotChange(
        const wxString& aPrevious, const wxString& aCurrent, bool aInFlight );
