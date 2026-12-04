#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_model_context_window.h>
#include <kisurf/ai/ai_types.h>

#include <cstddef>
#include <cstdint>
#include <vector>
#include <wx/string.h>

using AI_AGENT_MESSAGE = AI_MODEL_MESSAGE;

struct KICOMMON_API AI_CHAT_TRANSCRIPT_ARCHIVE
{
    uint64_t m_ConversationId = 0;
    size_t   m_MessageCount = 0;
    wxString m_Summary;
    wxString m_PayloadJson;
    wxString m_MetadataJson;
};

class KICOMMON_API AI_AGENT_SESSION_RUNTIME
{
public:
    uint64_t ActiveConversationId() const { return m_ActiveConversationId; }
    void SetActiveConversationId( uint64_t aConversationId );

    const std::vector<AI_AGENT_MESSAGE>& Messages() const { return m_Messages; }
    bool Empty() const { return m_Messages.empty(); }
    size_t MessageCount() const { return m_Messages.size(); }
    size_t MessageTextChars() const;
    size_t ModelOutputTokens() const;
    wxString TranscriptSummary() const;
    AI_CHAT_TRANSCRIPT_ARCHIVE BuildTranscriptArchive() const;

    void SetModelContextWindow( AI_MODEL_CONTEXT_WINDOW aWindow ) { m_Window = std::move( aWindow ); }
    const AI_MODEL_CONTEXT_WINDOW& ModelContextWindow() const { return m_Window; }
    size_t EffectiveContextLengthTokens() const;
    size_t ContextOutputTokenLimit() const;
    bool ShouldCompactMessages() const;
    AI_PROVIDER_INPUT_BLOCK BuildRecentTurnsBlock( size_t aOutputTokenLimit ) const;
    std::vector<AI_MODEL_MESSAGE>        BuildModelMessages(
            size_t aOutputTokenLimit ) const;
    static AI_PROVIDER_INPUT_BLOCK BuildRecentTurnsBlock(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            size_t aOutputTokenLimit );
    static wxString                      BuildHistorySummary(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            size_t aOutputTokenLimit,
            const wxString& aContextLabel );
    static std::vector<AI_MODEL_MESSAGE> BuildModelMessages(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            size_t aOutputTokenLimit );
    static wxString TranscriptSummary(
            const std::vector<AI_AGENT_MESSAGE>& aMessages );
    static AI_CHAT_TRANSCRIPT_ARCHIVE BuildTranscriptArchive(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            uint64_t aConversationId );

    bool LastMessageIs( const wxString& aRole, const wxString& aText ) const;
    bool RecordUserMessage( const wxString& aText );
    void RecordAssistantMessage( const wxString& aText, size_t aOutputTokens = 0 );
    void RecordProviderReply( const AI_PROVIDER_RESPONSE& aResponse );
    void RecordToolCallMessages( const AI_TOOL_CALL_RECORD& aToolCall );
    void RecordToolCallMessages( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls );
    void StartNewConversation( uint64_t aConversationId );

private:
    uint64_t                      m_ActiveConversationId = 1;
    AI_MODEL_CONTEXT_WINDOW       m_Window;
    std::vector<AI_AGENT_MESSAGE> m_Messages;
};
