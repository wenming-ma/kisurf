#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_activity_log.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_types.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

class KICOMMON_API AI_TOOL_CALL_HANDLER
{
public:
    virtual ~AI_TOOL_CALL_HANDLER() = default;

    virtual AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall ) = 0;
};

class AI_PROMPT_TRACE_STORE;
class AI_ARTIFACT_STORE;
class AI_TOOL_EXECUTOR;

class KICOMMON_API AI_AGENT_PROFILE_POLICY
{
public:
    virtual ~AI_AGENT_PROFILE_POLICY() = default;

    virtual wxString SystemPrompt() const;
};

enum class AI_RUNTIME_STREAM_EVENT_KIND
{
    RequestStarted,
    ProviderRoundStarted,
    ProviderFirstOutput,
    ProviderRoundFinished,
    ProviderResponse,
    ReasoningDelta,
    TextDelta,
    ToolCallStarted,
    ToolCallFinished,
    FinalResponse
};

struct KICOMMON_API AI_RUNTIME_STREAM_EVENT
{
    AI_RUNTIME_STREAM_EVENT_KIND m_Kind = AI_RUNTIME_STREAM_EVENT_KIND::RequestStarted;
    uint64_t                     m_RequestId = 0;
    size_t                       m_ProviderRound = 0;
    uint64_t                     m_ElapsedMilliseconds = 0;
    size_t                       m_ProviderRetryCount = 0;
    wxString                     m_Message;
    wxString                     m_TextDelta;
    AI_TOOL_CALL_RECORD          m_ToolCall;
    AI_TOOL_INVOCATION_RESULT    m_ToolResult;
    AI_PROVIDER_RESPONSE         m_Response;
};

using AI_RUNTIME_STREAM_EVENT_SINK =
        std::function<void( const AI_RUNTIME_STREAM_EVENT& )>;
using AI_RUNTIME_CANCEL_CHECK = std::function<bool()>;
using AI_AGENT_CORE_TOOL_RESULT_HOOK =
        std::function<void( AI_TOOL_CALL_RECORD&, AI_TOOL_INVOCATION_RESULT& )>;
using AI_AGENT_CORE_TOOL_ROUND_HOOK =
        std::function<void( const std::vector<AI_TOOL_CALL_RECORD>&, size_t )>;
struct KICOMMON_API AI_AGENT_CORE_CONTEXT
{
    AI_ACTIVITY_LOG*              m_ActivityLog = nullptr;
    AI_TOOL_EXECUTOR*             m_ToolExecutor = nullptr;
    const void*                   m_ToolProfileContext = nullptr;
    AI_AGENT_PROFILE_POLICY*      m_ProfilePolicy = nullptr;
    AI_AGENT_CORE_TOOL_RESULT_HOOK m_AfterToolResult;
    AI_AGENT_CORE_TOOL_ROUND_HOOK  m_AfterToolRound;
    AI_RUNTIME_STREAM_EVENT_SINK  m_EventSink;
    AI_RUNTIME_CANCEL_CHECK       m_CancelCheck;
    AI_PROMPT_TRACE_STORE*        m_PromptTraceStore = nullptr;
    AI_ARTIFACT_STORE*            m_ArtifactStore = nullptr;
    bool                          m_ProviderReceivesCompiledInput = true;
    wxString                      m_AgentKind;
    wxString                      m_RuntimeName;
};

struct KICOMMON_API AI_AGENT_CORE_RESULT
{
    AI_PROVIDER_RESPONSE m_Response;
    AI_TRACE_RECORD      m_TraceRecord;
};

class KICOMMON_API AI_AGENT_CORE
{
public:
    AI_AGENT_CORE_RESULT Run( AI_PROVIDER& aProvider,
                              AI_PROVIDER_REQUEST aRequest,
                              AI_AGENT_CORE_CONTEXT aContext );
};

class AI_RUNTIME_REQUEST_HANDLE
{
public:
    AI_RUNTIME_REQUEST_HANDLE() = default;
    uint64_t Id() const { return m_Id; }
    bool IsCancelled() const { return m_Cancelled && m_Cancelled->load(); }
    void Cancel() const { if( m_Cancelled ) m_Cancelled->store( true ); }
    size_t ContextOutputTokenLimit() const { return m_ContextOutputTokenLimit; }

private:
    friend class AI_RUNTIME;
    AI_RUNTIME_REQUEST_HANDLE( uint64_t aId, std::shared_ptr<AI_PROVIDER> aProvider,
                               size_t aContextOutputTokenLimit ) :
            m_Id( aId ), m_Cancelled( std::make_shared<std::atomic_bool>( false ) ),
            m_Provider( std::move( aProvider ) ), m_ContextOutputTokenLimit( aContextOutputTokenLimit ) {}

    uint64_t                          m_Id = 0;
    std::shared_ptr<std::atomic_bool> m_Cancelled;
    std::shared_ptr<AI_PROVIDER>      m_Provider;
    size_t                            m_ContextOutputTokenLimit = 0;
};

class KICOMMON_API AI_RUNTIME
{
public:
    explicit AI_RUNTIME( std::unique_ptr<AI_PROVIDER> aProvider );
    AI_RUNTIME( std::unique_ptr<AI_PROVIDER> aProvider, AI_ACTIVITY_LOG& aActivityLog );

    AI_RUNTIME_REQUEST_HANDLE NewRequest( size_t aContextOutputTokenLimit = 0 );
    AI_PROVIDER_RESPONSE Submit( AI_PROVIDER_REQUEST aRequest );
    AI_PROVIDER_RESPONSE Submit( AI_PROVIDER_REQUEST aRequest,
                                 AI_RUNTIME_STREAM_EVENT_SINK aEventSink );
    AI_PROVIDER_RESPONSE Submit( AI_PROVIDER_REQUEST aRequest,
                                 AI_RUNTIME_STREAM_EVENT_SINK aEventSink,
                                 AI_RUNTIME_CANCEL_CHECK aCancelCheck,
                                 AI_RUNTIME_REQUEST_HANDLE aHandle = {} );

    void SetProvider( std::unique_ptr<AI_PROVIDER> aProvider );
    void SetToolExecutor( AI_TOOL_EXECUTOR* aExecutor );
    void SetStreamEventSink( AI_RUNTIME_STREAM_EVENT_SINK aSink );
    void SetPromptTraceStore( AI_PROMPT_TRACE_STORE* aStore );
    void SetArtifactStore( AI_ARTIFACT_STORE* aStore );
    std::vector<AI_TRACE_RECORD> TraceRecords() const;
    std::vector<AI_ACTIVITY_RECORD> ActivityRecords() const;

private:
    std::shared_ptr<AI_PROVIDER> m_Provider;
    std::atomic<uint64_t>        m_NextRequestId;
    AI_ACTIVITY_LOG              m_OwnedActivityLog;
    AI_ACTIVITY_LOG*             m_ActivityLog = nullptr;
    AI_TOOL_EXECUTOR*            m_ToolExecutor = nullptr;
    AI_RUNTIME_STREAM_EVENT_SINK m_StreamEventSink;
    AI_PROMPT_TRACE_STORE*       m_PromptTraceStore = nullptr;
    AI_ARTIFACT_STORE*           m_ArtifactStore = nullptr;
    mutable std::mutex           m_Mutex;
    std::vector<AI_TRACE_RECORD> m_TraceRecords;
};
