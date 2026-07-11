#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_types.h>

#include <cstddef>
#include <cstdint>
#include <vector>
#include <wx/string.h>

struct KICOMMON_API AI_AGENT_MESSAGE
{
    wxString m_Role;
    wxString m_Text;
};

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
    wxString TranscriptSummary() const;
    AI_CHAT_TRANSCRIPT_ARCHIVE BuildTranscriptArchive() const;

    void SetModelContextLengthChars( size_t aContextLengthChars );
    size_t EffectiveContextLengthChars() const;
    size_t ProviderInputBudgetChars() const;
    bool ShouldCompactMessages() const;
    AI_PROVIDER_INPUT_BLOCK BuildRecentTurnsBlock( size_t aMaxProviderInputChars ) const;
    std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> BuildProviderConversationMessages(
            size_t aMaxProviderInputChars ) const;
    static AI_PROVIDER_INPUT_BLOCK BuildRecentTurnsBlock(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            size_t aMaxProviderInputChars );
    static AI_PROVIDER_INPUT_BLOCK BuildCompactionNoticeBlock(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            const std::vector<AI_PROVIDER_CONVERSATION_MESSAGE>& aProjectedMessages,
            size_t aMaxProviderInputChars,
            const wxString& aContextLabel,
            const wxString& aBlockNamespace );
    static std::vector<AI_PROVIDER_CONVERSATION_MESSAGE> BuildProviderConversationMessages(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            size_t aMaxProviderInputChars );
    static wxString TranscriptSummary(
            const std::vector<AI_AGENT_MESSAGE>& aMessages );
    static AI_CHAT_TRANSCRIPT_ARCHIVE BuildTranscriptArchive(
            const std::vector<AI_AGENT_MESSAGE>& aMessages,
            uint64_t aConversationId );

    bool LastMessageIs( const wxString& aRole, const wxString& aText ) const;
    bool RecordUserMessage( const wxString& aText );
    void RecordAssistantMessage( const wxString& aText );
    void RecordToolResultMessage( const AI_TOOL_CALL_RECORD& aToolCall );
    void RecordToolResultMessages( const std::vector<AI_TOOL_CALL_RECORD>& aToolCalls );
    void StartNewConversation( uint64_t aConversationId );

private:
    static constexpr size_t DEFAULT_CONTEXT_LENGTH_CHARS = 200000;

    uint64_t                      m_ActiveConversationId = 1;
    size_t                        m_ContextLengthChars = 0;
    std::vector<AI_AGENT_MESSAGE> m_Messages;
};
