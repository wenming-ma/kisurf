#include <boost/test/unit_test.hpp>
#include <json_common.h>
#include <kisurf/ai/ai_artifact_store.h>
#include <kisurf/ai/ai_marshaled_tool_call_handler.h>
#include <kisurf/ai/ai_prompt_trace_store.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <condition_variable>
#include <algorithm>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/utils.h>

namespace
{
std::string readAiRuntimeSource()
{
    wxFileName sourceFile( wxString::FromUTF8( __FILE__ ) );
    sourceFile.RemoveLastDir(); // common
    sourceFile.RemoveLastDir(); // tests
    sourceFile.RemoveLastDir(); // qa
    sourceFile.AppendDir( wxS( "common" ) );
    sourceFile.AppendDir( wxS( "kisurf" ) );
    sourceFile.AppendDir( wxS( "ai" ) );
    sourceFile.SetFullName( wxS( "ai_runtime.cpp" ) );

    const std::string path = sourceFile.GetFullPath().ToStdString();
    std::ifstream     in( path, std::ios::binary );

    BOOST_REQUIRE_MESSAGE( in.good(), "Unable to read source file: " << path );

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}


std::string readRepoRelativeFile( const wxString& aPath )
{
    wxFileName sourceFile( wxString::FromUTF8( __FILE__ ) );
    sourceFile.RemoveLastDir(); // common
    sourceFile.RemoveLastDir(); // tests
    sourceFile.RemoveLastDir(); // qa

    wxFileName file( sourceFile.GetPath(), wxEmptyString );
    file.Assign( sourceFile.GetPathWithSep() + aPath );

    const std::string path = file.GetFullPath().ToStdString();
    std::ifstream     in( path, std::ios::binary );

    BOOST_REQUIRE_MESSAGE( in.good(), "Unable to read source file: " << path );

    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}


std::string runtimeSourceFunctionBody( const std::string& aSource,
                                       const std::string& aFunctionName,
                                       const std::string& aNextFunctionName )
{
    const size_t start = aSource.find( aFunctionName );
    BOOST_REQUIRE_MESSAGE( start != std::string::npos,
                           "Unable to find function: " << aFunctionName );

    const size_t end = aSource.find( aNextFunctionName, start + aFunctionName.size() );
    BOOST_REQUIRE_MESSAGE( end != std::string::npos,
                           "Unable to find next function: " << aNextFunctionName );

    return aSource.substr( start, end - start );
}


wxString uniqueRuntimePromptTracePath( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "kst" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetFullName( wxString::Format( wxS( "kisurf_runtime_prompt_trace_%s_%lu.jsonl" ),
                                        aSuffix,
                                        static_cast<unsigned long>( wxGetProcessId() ) ) );

    if( wxFileExists( path.GetFullPath() ) )
        wxRemoveFile( path.GetFullPath() );

    return path.GetFullPath();
}


wxString uniqueRuntimeArtifactManifestPath( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "ksa" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetFullName( wxString::Format( wxS( "kisurf_runtime_artifacts_%s_%lu.jsonl" ),
                                        aSuffix,
                                        static_cast<unsigned long>( wxGetProcessId() ) ) );

    if( wxFileExists( path.GetFullPath() ) )
        wxRemoveFile( path.GetFullPath() );

    return path.GetFullPath();
}


wxString singleFunctionToolCatalogJson( const char* aName )
{
    nlohmann::json parameters = {
        { "type", "object" },
        { "properties", nlohmann::json::object() },
        { "additionalProperties", true }
    };

    nlohmann::json tool = {
        { "type", "function" },
        { "function",
          { { "name", aName },
            { "description", "Unit-test tool." },
            { "parameters", std::move( parameters ) } } }
    };

    nlohmann::json catalog = nlohmann::json::array( { std::move( tool ) } );

    return wxString::FromUTF8( catalog.dump().c_str() );
}


class TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Tool Provider" );
        response.m_Body = wxS( "Tool call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_runtime" );
        call.m_ToolName = wxS( "test.runtime_tool" );
        call.m_ArgumentsJson =
                wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" );
        response.m_ToolCalls.push_back( call );

        return response;
    }
};


class CONTINUATION_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Continuation Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Tool result received." );
            return response;
        }

        response.m_Body = wxS( "Tool call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_runtime" );
        call.m_ToolName = wxS( "test.runtime_tool" );
        call.m_ArgumentsJson =
                wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" );
        response.m_ToolCalls.push_back( call );

        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class STREAMING_TEXT_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest,
                                   AI_PROVIDER_STREAM_EVENT_SINK aStreamSink ) override
    {
        AI_PROVIDER_STREAM_EVENT reasoning;
        reasoning.m_Kind = AI_PROVIDER_STREAM_EVENT_KIND::ReasoningDelta;
        reasoning.m_RequestId = aRequest.m_RequestId;
        reasoning.m_TextDelta = wxS( "Plan" );
        aStreamSink( reasoning );

        AI_PROVIDER_STREAM_EVENT first;
        first.m_RequestId = aRequest.m_RequestId;
        first.m_TextDelta = wxS( "Hel" );
        aStreamSink( first );

        AI_PROVIDER_STREAM_EVENT second;
        second.m_RequestId = aRequest.m_RequestId;
        second.m_TextDelta = wxS( "lo" );
        aStreamSink( second );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Streaming Provider" );
        response.m_Reasoning = wxS( "Plan" );
        response.m_Body = wxS( "Hello" );
        response.m_ProviderTraceJson =
                wxS( "{\"retry_history\":[{\"status_code\":502}]}" );
        return response;
    }

    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        return Generate( aRequest, AI_PROVIDER_STREAM_EVENT_SINK() );
    }
};


class STREAM_SINK_TRACKING_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest,
                                   AI_PROVIDER_STREAM_EVENT_SINK aStreamSink ) override
    {
        m_StreamSinkProvided = static_cast<bool>( aStreamSink );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Sink Tracking Provider" );
        response.m_Body = wxS( "Tracked" );
        return response;
    }

    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        return Generate( aRequest, AI_PROVIDER_STREAM_EVENT_SINK() );
    }

    bool m_StreamSinkProvided = false;
};


class SCRIPT_CONTINUATION_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Script Continuation Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Script result received." );
            return response;
        }

        response.m_Body = wxS( "Script call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_script_runtime" );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"metadata\":{\"script_id\":\"cell-large\"},\"script\":\"print('x')\"}" );
        response.m_ToolCalls.push_back( call );

        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class TEXTUAL_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Textual Tool Call Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Tool result received after textual call." );
            return response;
        }

        response.m_Body =
                wxS( "call kisurf_run_script(arguments)="
                     "{\"kind\":\"pcb.create_via\","
                     "\"arguments\":{\"position\":{\"x\":10000000,"
                     "\"y\":10000000},\"diameter\":600000,"
                     "\"drill\":300000}}" );
        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class COLON_TEXTUAL_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Colon Textual Tool Call Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Tool result received after colon textual call." );
            return response;
        }

        response.m_Body =
                wxS( "call:kisurf_run_script{arguments:{kind:pcb.create_via,"
                     "position:{x:10000000,y:10000000},diameter:600000,drill:300000}}" );
        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class NESTED_ATOMIC_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Nested Atomic Tool Call Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Tool result received after nested atomic call." );
            return response;
        }

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "nested_atomic_call" );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"kind\":\"pcb.create_via\","
                     "\"arguments\":{\"arguments\":{\"position\":{\"x\":10000000,"
                     "\"y\":10000000},\"diameter\":600000,\"drill\":300000}}}" );
        response.m_ToolCalls.push_back( call );
        response.m_Body = wxS( "Nested atomic tool call requested." );
        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class MULTI_ROUND_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Multi Round Provider" );

        if( aRequest.m_ToolResults.size() >= 2 )
        {
            response.m_Body = wxS( "All tool results received." );
            return response;
        }

        const uint64_t round = static_cast<uint64_t>( aRequest.m_ToolResults.size() + 1 );
        response.m_Body = wxString::Format( wxS( "Tool round %llu requested." ),
                                            static_cast<unsigned long long>( round ) );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxString::Format( wxS( "call_round_%llu" ),
                                              static_cast<unsigned long long>( round ) );
        call.m_ToolName = wxS( "test.runtime_tool" );
        call.m_ArgumentsJson =
                wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" );
        response.m_ToolCalls.push_back( call );

        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class TOOL_BUDGET_FINALIZATION_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Budget Finalization Provider" );

        if( aRequest.m_DisableDefaultTools )
        {
            response.m_Body = wxS( "Final answer from available tool results." );
            return response;
        }

        response.m_Body = wxS( "Tool call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxString::Format( wxS( "call_budget_%d" ), m_CallCount );
        call.m_ToolName = wxS( "test.runtime_tool" );
        call.m_ArgumentsJson =
                wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class FAKE_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;
        m_LastRequestId = aRequest.m_RequestId;
        m_LastToolCallId = aToolCall.m_ToolCallId;
        m_LastToolName = aToolCall.m_ToolName;
        m_LastArgumentsJson = aToolCall.m_ArgumentsJson;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = wxS( "pcbnew.InteractiveSelectionTool.selectionClear" );
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "fake executed" );
        result.m_ResultJson = wxS( "{\"status\":\"executed\"}" );
        return result;
    }

    int      m_CallCount = 0;
    uint64_t m_LastRequestId = 0;
    wxString m_LastToolCallId;
    wxString m_LastToolName;
    wxString m_LastArgumentsJson;
};


class FAKE_TOOL_EXECUTION_BOUNDARY : public AI_TOOL_EXECUTION_BOUNDARY
{
public:
    bool BeginRequest( const AI_PROVIDER_REQUEST& aRequest,
                       wxString& aError ) override
    {
        wxUnusedVar( aError );
        m_Events.push_back( wxString::Format( wxS( "begin:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastRequestId = aRequest.m_RequestId;
        return true;
    }

    void RecordMutationExecution( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                  const AI_TOOL_BASE& aTool ) override
    {
        m_Events.push_back( wxS( "mutation:" ) + aTool.Name() );
        m_LastExecutionId = aContext.m_ExecutionId;
    }

    bool CommitRequest( const AI_PROVIDER_REQUEST& aRequest,
                        wxString& aError ) override
    {
        wxUnusedVar( aError );
        m_Events.push_back( wxString::Format( wxS( "commit:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastRequestId = aRequest.m_RequestId;
        return true;
    }

    void RollbackRequest( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        m_Events.push_back( wxString::Format( wxS( "rollback:%llu" ),
                                             static_cast<unsigned long long>(
                                                     aRequest.m_RequestId ) ) );
        m_LastRequestId = aRequest.m_RequestId;
    }

    std::vector<wxString> m_Events;
    uint64_t              m_LastExecutionId = 0;
    uint64_t              m_LastRequestId = 0;
};


class RUNTIME_REGISTERED_TOOL : public AI_TOOL_BASE
{
public:
    explicit RUNTIME_REGISTERED_TOOL( wxString aName ) :
            m_Name( std::move( aName ) )
    {
    }

    wxString Name() const override
    {
        return m_Name;
    }

    wxString Description() const override
    {
        return wxS( "Runtime registered test tool." );
    }

    wxString ParametersSchemaJson() const override
    {
        return wxS( "{\"type\":\"object\"}" );
    }

    AI_TOOL_EFFECT_CLASS EffectClass() const override
    {
        return m_EffectClass;
    }

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override
    {
        ++m_CallCount;
        m_LastExecutionId = aContext.m_ExecutionId;
        m_LastArguments = aArguments;

        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Succeeded = true;
        output.m_Status = wxS( "success" );
        output.m_Message = wxS( "runtime executor tool executed" );
        output.m_PayloadJson = wxS( "{\"source\":\"registry\"}" );
        output.m_StateChanged = m_StateChanged;
        return output;
    }

    wxString       m_Name;
    int            m_CallCount = 0;
    uint64_t       m_LastExecutionId = 0;
    nlohmann::json m_LastArguments;
    AI_TOOL_EFFECT_CLASS m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    bool                 m_StateChanged = false;
};


class RUNTIME_HANDLER_ADAPTER_TOOL : public AI_TOOL_BASE
{
public:
    RUNTIME_HANDLER_ADAPTER_TOOL( wxString aName, AI_TOOL_CALL_HANDLER& aHandler ) :
            m_Name( std::move( aName ) ),
            m_Handler( aHandler )
    {
    }

    wxString Name() const override
    {
        return m_Name;
    }

    wxString Description() const override
    {
        return wxS( "Test-only registry adapter for a fake tool handler." );
    }

    wxString ParametersSchemaJson() const override
    {
        return wxS( "{\"type\":\"object\",\"additionalProperties\":true}" );
    }

    AI_TOOL_EFFECT_CLASS EffectClass() const override
    {
        if( m_Name.StartsWith( wxS( "kisurf_query_" ) ) )
            return AI_TOOL_EFFECT_CLASS::ReadOnly;

        if( m_Name == wxS( "kisurf_run_script" ) )
        {
            return AI_TOOL_EFFECT_CLASS::LiveMutation;
        }

        return AI_TOOL_EFFECT_CLASS::ReadOnly;
    }

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override
    {
        AI_TOOL_CALL_RECORD call = aContext.m_ToolCall;
        call.m_ArgumentsJson = wxString::FromUTF8( aArguments.dump().c_str() );

        AI_TOOL_INVOCATION_RESULT handled =
                m_Handler.HandleToolCall( aContext.m_Request, call );

        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = handled.m_Allowed;
        output.m_Succeeded = handled.m_Allowed && handled.m_ErrorCode.IsEmpty();
        output.m_Message = handled.m_Message;
        output.m_ErrorCode = handled.m_ErrorCode;
        output.m_PayloadJson = handled.m_ResultJson;

        nlohmann::json payload = nlohmann::json::parse(
                handled.m_ResultJson.ToStdString(), nullptr, false );

        if( payload.is_object() )
        {
            if( payload.contains( "status" ) && payload["status"].is_string() )
            {
                output.m_Status =
                        wxString::FromUTF8(
                                payload["status"].get_ref<const std::string&>().c_str() );
            }

            if( payload.contains( "board_mutated" )
                && payload["board_mutated"].is_boolean() )
            {
                output.m_StateChanged = payload["board_mutated"].get<bool>();
            }
        }

        return output;
    }

private:
    wxString              m_Name;
    AI_TOOL_CALL_HANDLER& m_Handler;
};


class RUNTIME_HANDLER_TOOL_FIXTURE
{
public:
    explicit RUNTIME_HANDLER_TOOL_FIXTURE(
            AI_TOOL_CALL_HANDLER& aHandler,
            std::vector<wxString> aNames = {
                    wxS( "test.runtime_tool" ),
                    wxS( "kisurf_query_items" ),
                    wxS( "kisurf_query_board_summary" ),
                    wxS( "kisurf_run_script" ) } ) :
            m_Log( 64 )
    {
        for( const wxString& name : aNames )
        {
            BOOST_REQUIRE( m_Registry.Register(
                    std::make_unique<RUNTIME_HANDLER_ADAPTER_TOOL>(
                            name, aHandler ) ) );
        }

        m_Executor = std::make_unique<AI_TOOL_EXECUTOR>(
                m_Registry, AI_AGENT_PROFILE_KIND::Chat, m_Log );
    }

    void Install( AI_RUNTIME& aRuntime )
    {
        aRuntime.SetToolExecutor( m_Executor.get() );
    }

private:
    AI_TOOL_REGISTRY                  m_Registry;
    AI_ACTIVITY_LOG                   m_Log;
    std::unique_ptr<AI_TOOL_EXECUTOR> m_Executor;
};


class FAKE_SESSION_PREVIEW_SERVICE : public AI_SESSION_PREVIEW_SERVICE
{
public:
    AI_SESSION_PREVIEW_RESULT RenderPreview(
            const AI_EXECUTION_SESSION& aSession,
            const wxString& aArgumentsJson ) override
    {
        ++m_RenderCount;
        m_LastSessionId = aSession.SessionId();
        m_LastArgumentsJson = aArgumentsJson;

        AI_SESSION_PREVIEW_RESULT result;
        result.m_Ok = true;
        result.m_PreviewId = 77;
        result.m_RenderedItemCount = 3;
        result.m_ResultJson = wxS( "{\"status\":\"preview_rendered\"}" );
        return result;
    }

    void ClearPreview( uint64_t aSessionId ) override
    {
        ++m_ClearCount;
        m_LastClearedSessionId = aSessionId;
    }

    int      m_RenderCount = 0;
    int      m_ClearCount = 0;
    uint64_t m_LastSessionId = 0;
    uint64_t m_LastClearedSessionId = 0;
    wxString m_LastArgumentsJson;
};


class FAKE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION& aSession,
            const wxString& aArgumentsJson,
            const wxString& aCurrentResultJson ) override
    {
        ++m_CallCount;
        m_LastSessionId = aSession.SessionId();
        m_LastArgumentsJson = aArgumentsJson;
        m_LastCurrentResultJson = aCurrentResultJson;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\"}}" );
        return result;
    }

    int      m_CallCount = 0;
    uint64_t m_LastSessionId = 0;
    wxString m_LastArgumentsJson;
    wxString m_LastCurrentResultJson;
};


class FAKE_SESSION_SHADOW_BOARD_SEEDER : public AI_SESSION_SHADOW_BOARD_SEEDER
{
public:
    void Seed( AI_EXECUTION_SESSION& aSession ) override
    {
        ++m_SeedCount;
        m_LastSessionId = aSession.SessionId();
    }

    void Seed( AI_EXECUTION_SESSION& aSession,
               const AI_PROVIDER_REQUEST& aRequest ) override
    {
        Seed( aSession );
        m_LastRequestId = aRequest.m_RequestId;
    }

    int      m_SeedCount = 0;
    uint64_t m_LastSessionId = 0;
    uint64_t m_LastRequestId = 0;
};


AI_EXECUTION_SESSION makeRuntimeTestSession( uint64_t aSessionId = 9 )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = aSessionId;
    options.m_BoardId = wxS( "runtime-test-board" );
    options.m_BaseHash = wxS( "base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    return AI_EXECUTION_SESSION( options );
}


class RECOVERABLE_SESSION_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "fake session mutation executed" );
        result.m_ResultJson =
                wxS( "{\"status\":\"executed\","
                     "\"session_id\":\"chat-session-7\","
                     "\"checkpoint_id\":42,"
                     "\"session_journal\":{\"operations\":["
                     "{\"kind\":\"pcb.create_via\"},"
                     "{\"kind\":\"session.render_preview\"}]}}" );
        return result;
    }

    int m_CallCount = 0;
};


class DUPLICATE_MUTATION_RETRY_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Duplicate Mutation Retry Provider" );

        if( aRequest.m_DisableDefaultTools )
        {
            response.m_Body = wxS( "Final answer from duplicate failure." );
            return response;
        }

        response.m_Body = wxS( "Tool call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId =
                wxString::Format( wxS( "call_duplicate_%d" ), m_CallCount );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"arguments\":{\"diameter\":0.6,\"drill\":0.3,"
                     "\"net\":\"GND\",\"position\":[180,90]},"
                     "\"kind\":\"pcb.create_via\"}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class DUPLICATE_MUTATION_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;

        if( m_CallCount == 1 )
        {
            result.m_Allowed = true;
            result.m_Executed = true;
            result.m_Message = wxS( "Applied directly to the current board." );
            result.m_ResultJson =
                    wxS( "{\"status\":\"atomic_operation_executed\","
                         "\"kind\":\"pcb.create_via\","
                         "\"board_mutated\":true}" );
            return result;
        }

        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "duplicate_mutation_blocked" );
        result.m_Message =
                wxS( "Equivalent pcb.create_via mutation has already been applied." );
        result.m_ResultJson =
                wxS( "{\"status\":\"duplicate_mutation_blocked\","
                     "\"kind\":\"pcb.create_via\","
                     "\"board_mutated\":false,"
                     "\"error_code\":\"duplicate_mutation_blocked\","
                     "\"message\":\"Equivalent mutation has already been applied.\"}" );
        return result;
    }

    int m_CallCount = 0;
};


class PYTHON_EVENT_TOOL_CALL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Python Event Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Python events received." );
            return response;
        }

        response.m_Body = wxS( "Run a Python script." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_run_script" );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"metadata\":{\"script_id\":\"script-a\"},\"script\":\"run()\"}" );
        response.m_ToolCalls.push_back( call );

        return response;
    }
};


class PYTHON_EVENT_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = wxS( "kisurf_run_script" );
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "script executed" );
        result.m_ResultJson =
                wxS( "{\"status\":\"script_executed\",\"recorded_events\":["
                     "{\"sequence\":1,\"script_id\":\"script-a\",\"source\":\"stream\","
                     "\"kind\":\"progress\",\"message\":\"routed first segment\","
                     "\"payload\":{\"segment\":1}},"
                     "{\"sequence\":2,\"script_id\":\"script-a\",\"source\":\"script_result\","
                     "\"kind\":\"inspection\",\"message\":\"needs clearance review\","
                     "\"payload\":{\"severity\":\"warning\"}}]}" );
        return result;
    }
};


class LARGE_RESULT_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "large result executed" );

        wxString payload;

        for( int i = 0; i < 70000; ++i )
            payload << wxS( "r" );

        result.m_ResultJson = wxS( "{\"stdout\":\"" ) + payload + wxS( "\"}" );
        m_LastResultJson = result.m_ResultJson;
        return result;
    }

    wxString m_LastResultJson;
};


class ERROR_RESPONSE_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "AI Provider Error" );
        response.m_Body = wxS( "AI provider request failed with HTTP 502." );
        return response;
    }
};


class PROVIDER_TRACE_RESPONSE_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "AI Provider" );
        response.m_Body = wxS( "response after retry" );
        response.m_ProviderTraceJson =
                wxS( "{\"retry_history\":[{\"reason\":\"context_limit\","
                     "\"action\":\"shrunk_retry\"}]}" );
        return response;
    }
};


class CONTINUATION_ERROR_AFTER_TOOL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Title = wxS( "AI Provider Error" );
            response.m_Body = wxS( "AI provider request failed after tool execution." );
            response.m_ProviderTraceJson =
                    wxS( "{\"retry_history\":[{\"reason\":\"transient_gateway\","
                         "\"action\":\"failed_after_retry\"}]}" );
            return response;
        }

        response.m_Title = wxS( "Continuation Provider" );
        response.m_Body = wxS( "Tool call requested before provider failure." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_before_failure" );
        call.m_ToolName = wxS( "test.runtime_tool" );
        call.m_ArgumentsJson =
                wxS( "{\"action\":\"pcbnew.InteractiveSelectionTool.selectionClear\"}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int m_CallCount = 0;
};


class CONTINUATION_PROVIDER_ERROR_AFTER_LIVE_MUTATION : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Title = wxS( "AI Provider Error" );
            response.m_Body =
                    wxS( "AI provider network error: Timeout was reached" );
            return response;
        }

        response.m_Title = wxS( "Continuation Provider" );
        response.m_Body = wxS( "Tool call requested before provider failure." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_live_mutation_before_failure" );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"kind\":\"pcb.create_via\","
                     "\"arguments\":{\"position\":{\"x\":10000000,\"y\":10000000},"
                     "\"net\":\"GND\",\"diameter\":600000,\"drill\":300000,"
                     "\"alias\":\"gui-smoke-via-1\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int m_CallCount = 0;
};


class RECORDING_CHAT_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_LastRequest = aRequest;

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Recording Provider" );
        response.m_Body = wxS( "recorded" );
        return response;
    }

    int                 m_CallCount = 0;
    AI_PROVIDER_REQUEST m_LastRequest;
};


class BOARD_EDIT_GUESS_THEN_TOOL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Edit Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Tool result received." );
            return response;
        }

        bool forcedToolFollowUp = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.tool_required.followup" ) )
            {
                forcedToolFollowUp = true;
                break;
            }
        }

        if( forcedToolFollowUp )
        {
            response.m_Body = wxS( "Tool call requested after runtime follow-up." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_query_tracks" );
            call.m_ToolName = wxS( "kisurf_query_items" );
            call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"routing\"}}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        response.m_Body =
                wxS( "I checked the board and found no tracks or vias." );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class BOARD_EDIT_ALWAYS_GUESS_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Edit Provider" );
        response.m_Body =
                wxS( "I checked the board and found no tracks or vias." );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class BOARD_EDIT_QUERY_THEN_CONTRADICT_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Edit Provider" );

        bool groundingCorrection = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.tool_grounding_conflict.followup" ) )
            {
                groundingCorrection = true;
                break;
            }
        }

        if( groundingCorrection )
        {
            response.m_Body =
                    wxS( "工具结果显示当前板子上有 376 个 routing items，"
                         "其中包含 track/via 类布线对象。请按这个事实继续处理。" );
            return response;
        }

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "已检查当前电路板，未发现任何布线（Tracks）或过孔（Vias）。"
                         "因此无需执行删除操作。" );
            return response;
        }

        response.m_Body = wxS( "Tool call requested." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_query_routing" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"routing\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class ROUTING_ITEMS_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = false;
        result.m_Message = wxS( "Current board items returned." );
        result.m_ResultJson =
                wxS( "{\"status\":\"items\",\"total_count\":376,"
                     "\"returned_count\":376,\"filter\":{\"type\":\"routing\"},"
                     "\"items\":[{\"handle\":{\"id\":1},\"type\":\"track_segment\"}]}" );
        return result;
    }

    int m_CallCount = 0;
};


class BOARD_EDIT_WRONG_FILTER_THEN_VERIFY_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Edit Provider" );

        bool absenceVerification = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.routing_absence_verify.followup" ) )
            {
                absenceVerification = true;
                break;
            }
        }

        if( absenceVerification )
        {
            response.m_Body = wxS( "Verifying routing absence with summary." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_summary_after_zero" );
            call.m_ToolName = wxS( "kisurf_query_board_summary" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        bool sawSummary = false;

        for( const AI_TOOL_CALL_RECORD& toolResult : aRequest.m_ToolResults )
        {
            if( toolResult.m_ToolName == wxS( "kisurf_query_board_summary" ) )
            {
                sawSummary = true;
                break;
            }
        }

        if( sawSummary )
        {
            response.m_Body =
                    wxS( "工具复核显示当前板子上有 376 个 routing items，"
                         "必须继续按 routing 对象存在来处理。" );
            return response;
        }

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "已检查当前电路板，未发现任何布线（Tracks）或过孔（Vias）。"
                         "因此无需执行删除操作。" );
            return response;
        }

        response.m_Body = wxS( "Trying a narrow item query." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_query_wrong_type" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"wire\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class BOARD_EDIT_FAILED_QUERY_THEN_ABSENCE_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Edit Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "已检查当前电路板，未发现任何布线（Tracks）或过孔（Vias）。"
                         "因此无需执行删除操作。" );
            return response;
        }

        response.m_Body = wxS( "Trying a routing item query." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_query_bad_type" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"tracks\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class ZERO_THEN_SUMMARY_ROUTING_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = false;

        if( aToolCall.m_ToolName == wxS( "kisurf_query_board_summary" ) )
        {
            result.m_Message = wxS( "Current board summary returned." );
            result.m_ResultJson =
                    wxS( "{\"status\":\"summary\",\"summary\":{\"track_segments\":300,"
                         "\"vias\":76,\"total_items\":1000},\"board_mutated\":false}" );
            return result;
        }

        result.m_Message = wxS( "Current board items returned." );
        result.m_ResultJson =
                wxS( "{\"status\":\"items\",\"total_count\":0,\"returned_count\":0,"
                     "\"filter\":{\"type\":\"wire\"},\"items\":[],"
                     "\"board_mutated\":false}" );
        return result;
    }

    int m_CallCount = 0;
};


class FAILED_ROUTING_QUERY_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "malformed_arguments" );
        result.m_Message =
                wxS( "kisurf_query_items filter type does not accept 'tracks'; "
                     "use only the current filter schema." );
        result.m_ResultJson =
                wxS( "{\"ok\":false,\"status\":\"invalid\","
                     "\"error_code\":\"malformed_arguments\","
                     "\"message\":\"kisurf_query_items filter type does not accept "
                     "'tracks'\",\"board_mutated\":false}" );
        return result;
    }

    int m_CallCount = 0;
};


class BOARD_COUNT_QUERY_ITEMS_THEN_SUMMARY_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Count Provider" );

        bool summaryRequired = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.board_count_summary.followup" ) )
            {
                summaryRequired = true;
                break;
            }
        }

        if( summaryRequired )
        {
            response.m_Body = wxS( "Querying board summary." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_count_summary" );
            call.m_ToolName = wxS( "kisurf_query_board_summary" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        bool sawSummary = false;

        for( const AI_TOOL_CALL_RECORD& toolResult : aRequest.m_ToolResults )
        {
            if( toolResult.m_ToolName == wxS( "kisurf_query_board_summary" ) )
            {
                sawSummary = true;
                break;
            }
        }

        if( sawSummary )
        {
            if( m_ReturnZeroAfterSummary )
            {
                response.m_Body =
                        wxS( "已检查当前电路板，未发现任何布线（Tracks）或过孔（Vias）。" );
                return response;
            }

            if( m_ReturnFuzzyAfterSummary )
            {
                response.m_Body =
                        wxS( "The board has 376 routing items." );
                return response;
            }

            response.m_Body =
                    wxS( "Track Segments: 370; Vias: 6." );
            return response;
        }

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "The board has 376 routing items." );
            return response;
        }

        response.m_Body = wxS( "Querying routing items." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_count_routing" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"routing\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    bool                             m_ReturnZeroAfterSummary = false;
    bool                             m_ReturnFuzzyAfterSummary = false;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class ROUTING_ITEMS_THEN_SUMMARY_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = false;

        if( aToolCall.m_ToolName == wxS( "kisurf_query_board_summary" ) )
        {
            result.m_Message = wxS( "Current board summary returned." );
            result.m_ResultJson =
                    wxS( "{\"status\":\"summary\",\"summary\":{\"track_segments\":370,"
                         "\"vias\":6,\"total_items\":1000},\"board_mutated\":false}" );
            return result;
        }

        result.m_Message = wxS( "Current board items returned." );
        result.m_ResultJson =
                wxS( "{\"status\":\"items\",\"total_count\":376,"
                     "\"returned_count\":376,\"filter\":{\"type\":\"routing\"},"
                     "\"items\":[{\"handle\":{\"id\":1},\"type\":\"track_segment\"}],"
                     "\"board_mutated\":false}" );
        return result;
    }

    int m_CallCount = 0;
};


class BOARD_MUTATION_QUERY_ONLY_THEN_MUTATE_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Board Mutation Provider" );

        bool mutationRequired = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.mutation_required.followup" ) )
            {
                mutationRequired = true;
                break;
            }
        }

        bool sawMutation = false;

        for( const AI_TOOL_CALL_RECORD& toolResult : aRequest.m_ToolResults )
        {
            if( toolResult.m_ToolName == wxS( "kisurf_run_script" )
                && toolResult.m_Executed )
            {
                sawMutation = true;
                break;
            }
        }

        if( sawMutation )
        {
            response.m_Body = wxS( "Deleted the routing items." );
            return response;
        }

        if( mutationRequired )
        {
            response.m_Body = wxS( "Deleting routing items." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_delete_routing" );
            call.m_ToolName = wxS( "kisurf_run_script" );
            call.m_ArgumentsJson =
                    wxS( "{\"script\":\"session.delete_items("
                         "filter={'type': 'routing'})\"}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "I found 376 routing items, but I have not changed the board." );
            return response;
        }

        response.m_Body = wxS( "Querying routing items." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_query_routing_for_delete" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"routing\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class CUSTOM_LIVE_MUTATION_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Custom Live Mutation Provider" );

        bool mutationRequired = false;

        for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
        {
            if( block.m_Id == wxS( "runtime.mutation_required.followup" ) )
            {
                mutationRequired = true;
                break;
            }
        }

        bool sawLiveMutation = false;

        for( const AI_TOOL_CALL_RECORD& toolResult : aRequest.m_ToolResults )
        {
            nlohmann::json envelope = nlohmann::json::parse(
                    toolResult.m_ResultJson.ToStdString(), nullptr, false );

            if( !envelope.is_object() )
                continue;

            if( toolResult.m_Executed
                && envelope.value( "effect", std::string() ) == "live_mutation"
                && envelope.value( "state_changed", false ) )
            {
                sawLiveMutation = true;
                break;
            }
        }

        if( sawLiveMutation )
        {
            response.m_Body = wxS( "Custom live mutation applied." );
            return response;
        }

        if( mutationRequired )
        {
            response.m_Body = wxS( "Applying custom live mutation." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_custom_live_mutation" );
            call.m_ToolName = wxS( "test.custom_live_mutation" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "I inspected the board but have not changed it yet." );
            return response;
        }

        response.m_Body = wxS( "Inspecting routing items." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_query_routing_before_custom_mutation" );
        call.m_ToolName = wxS( "kisurf_query_items" );
        call.m_ArgumentsJson = wxS( "{\"filter\":{\"type\":\"routing\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class QUERY_THEN_MUTATION_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;

        if( aToolCall.m_ToolName == wxS( "kisurf_run_script" ) )
        {
            ++m_MutationCallCount;
            result.m_Executed = true;
            result.m_Message = wxS( "Current-board script applied." );
            result.m_ResultJson =
                    wxS( "{\"status\":\"operation\",\"kind\":\"pcb.delete_items\","
                         "\"board_mutated\":true,\"deleted_count\":376}" );
            return result;
        }

        result.m_Executed = false;
        result.m_Message = wxS( "Current board items returned." );
        result.m_ResultJson =
                wxS( "{\"status\":\"items\",\"total_count\":376,"
                     "\"returned_count\":376,\"filter\":{\"type\":\"routing\"},"
                     "\"items\":[{\"handle\":{\"id\":1},\"type\":\"track_segment\"}],"
                     "\"board_mutated\":false}" );
        return result;
    }

    int m_CallCount = 0;
    int m_MutationCallCount = 0;
};


class MUTATION_FAILURE_THEN_MANUAL_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Kind = AI_SUGGESTION_KIND::Chat;
        response.m_Title = wxS( "Mutation Failure Manual Provider" );

        if( !aRequest.m_ToolResults.empty() )
        {
            response.m_Body =
                    wxS( "Use the KiCad array dialog manually to create the vias." );
            return response;
        }

        response.m_Body = wxS( "Creating vias." );

        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "call_create_via_array" );
        call.m_ToolName = wxS( "kisurf_run_script" );
        call.m_ArgumentsJson =
                wxS( "{\"kind\":\"pcb.create_via\","
                     "\"arguments\":{\"position\":[100,100],\"net\":\"GND\"}}" );
        response.m_ToolCalls.push_back( call );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class FAILED_MUTATION_STATUS_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "Python runtime failed before applying the mutation." );
        result.m_ResultJson =
                wxS( "{\"status\":\"failed\","
                     "\"error_code\":\"python_internal_error\","
                     "\"message\":\"Python runtime failed before applying the mutation.\","
                     "\"board_mutated\":false}" );
        return result;
    }

    int m_CallCount = 0;
};


class FAILED_MUTATION_ENVELOPE_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_TOOL_INVOCATION_RESULT HandleToolCall( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall ) override
    {
        ++m_CallCount;

        AI_TOOL_INVOCATION_RESULT result;
        result.m_RequestId = aRequest.m_RequestId;
        result.m_ToolCallId = aToolCall.m_ToolCallId;
        result.m_ActionName = aToolCall.m_ToolName;
        result.m_Allowed = true;
        result.m_Executed = true;
        result.m_Message = wxS( "Mutation failed but only the envelope reports failure." );
        result.m_ResultJson =
                wxS( "{\"tool\":\"kisurf_run_script\","
                     "\"ok\":false,"
                     "\"status\":\"failed\","
                     "\"effect\":\"no_state_change\","
                     "\"execution_id\":7,"
                     "\"error_code\":\"\","
                     "\"message\":\"Mutation failed before applying changes.\","
                     "\"payload\":{\"attempted\":true}}" );
        return result;
    }

    int m_CallCount = 0;
};
} // namespace

BOOST_AUTO_TEST_SUITE( AiNativeRuntime )


BOOST_AUTO_TEST_CASE( RuntimeSubmitDelegatesProviderToolLoopToSharedAgentCore )
{
    const std::string source = readAiRuntimeSource();
    const std::string submitBody = runtimeSourceFunctionBody(
            source,
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest,",
            "bool AI_RUNTIME::Cancel" );

    BOOST_CHECK( source.find( "AI_AGENT_CORE::Run(" ) != std::string::npos );
    BOOST_CHECK( submitBody.find( "AI_AGENT_CORE core" ) != std::string::npos );
    BOOST_CHECK( submitBody.find( "core.Run(" ) != std::string::npos );
    BOOST_CHECK( submitBody.find( "m_TraceRecords.push_back( run.m_TraceRecord )" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( RuntimeInjectsChatSystemPromptBeforeProviderCompilation )
{
    auto* provider = new RECORDING_CHAT_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello" );

    runtime.Submit( request );

    BOOST_REQUIRE_EQUAL( provider->m_CallCount, 1 );
    BOOST_CHECK( provider->m_LastRequest.m_ContextCompiled );
    BOOST_CHECK( provider->m_LastRequest.m_SystemPromptOverride.Contains(
            wxS( "KiSurf's native KiCad assistant" ) ) );
    BOOST_CHECK( provider->m_LastRequest.m_PromptTraceJson.Contains(
            wxS( "system_prompt_chars" ) ) );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreDoesNotApplySeparateImmutableInputBudget )
{
    RECORDING_CHAT_PROVIDER provider;
    AI_ACTIVITY_LOG         log( 8 );
    AI_AGENT_CORE           core;

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 777;
    request.m_SystemPromptOverride = wxString( 350, wxS( 's' ) );
    request.m_ToolCatalogJson =
            wxS( "[{\"type\":\"function\",\"function\":{\"name\":\"fixed_tool\","
                 "\"description\":\"" )
            + wxString( 350, wxS( 't' ) )
            + wxS( "\",\"parameters\":{\"type\":\"object\"}}}]" );
    request.m_UserText = wxS( "sent" );

    AI_AGENT_CORE_CONTEXT context;
    context.m_ActivityLog = &log;

    AI_AGENT_CORE_RESULT result = core.Run( provider, request, context );

    BOOST_CHECK_EQUAL( provider.m_CallCount, 1 );
    BOOST_CHECK( !result.m_TraceRecord.m_Request.m_PromptTraceJson.Contains(
            wxS( "fixed_input_overflow" ) ) );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreDelegatesChatGroundingPolicy )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string submitBody = runtimeSourceFunctionBody(
            source,
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest,",
            "bool AI_RUNTIME::Cancel" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK( coreContextBody.find( "AI_AGENT_PROFILE_POLICY*" )
                 != std::string::npos );
    BOOST_CHECK( submitBody.find( "AI_CHAT_PROFILE_POLICY chatPolicy" )
                 != std::string::npos );
    BOOST_CHECK( submitBody.find( "context.m_ProfilePolicy = &chatPolicy" )
                 != std::string::npos );
    BOOST_CHECK( coreBody.find( "AI_AGENT_PROFILE_POLICY* profilePolicy" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "AI_CHAT_PROFILE_POLICY chatPolicy" ),
                       std::string::npos );
    BOOST_CHECK( coreBody.find( "profilePolicy->NeedsToolFollowUp" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "chatRequestNeedsAtLeastOneToolCall" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "boardCountAnswerNeedsSummary" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "routingAbsenceNeedsVerification" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "toolGroundingConflictDetected" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "guardPostToolBoardStateAnswer" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreUsesContextAgentKindForArtifacts )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK( coreContextBody.find( "wxString" ) != std::string::npos );
    BOOST_CHECK( coreContextBody.find( "m_AgentKind" ) != std::string::npos );
    BOOST_CHECK( coreBody.find( "aContext.m_AgentKind" ) != std::string::npos );
    BOOST_CHECK_EQUAL(
            coreBody.find(
                    "archiveVisualObservationForProviderInput( artifactStore, aRequest, wxS( \"chat\" ) )" ),
            std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreUsesInjectedRuntimeIdentity )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string nextActionSource = readRepoRelativeFile(
            wxS( "common/kisurf/ai/ai_next_action_runtime.cpp" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );
    const std::string submitBody = runtimeSourceFunctionBody(
            source,
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest,",
            "bool AI_RUNTIME::Cancel(" );

    BOOST_CHECK( coreContextBody.find( "m_RuntimeName" ) != std::string::npos );
    BOOST_CHECK( coreBody.find( "aContext.m_RuntimeName" ) != std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "agentKind == wxS( \"next_action\" )" ),
                       std::string::npos );
    BOOST_CHECK( submitBody.find(
                         "context.m_RuntimeName = wxS( \"AI_RUNTIME\" )" )
                 != std::string::npos );
    BOOST_CHECK( nextActionSource.find(
                         "coreContext.m_RuntimeName = wxS( \"AI_NEXT_ACTION_RUNTIME\" )" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreOnlyDependsOnToolExecutor )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK( coreContextBody.find( "AI_TOOL_EXECUTOR*" )
                 != std::string::npos );
    BOOST_CHECK_EQUAL( coreContextBody.find( "AI_TOOL_CALL_HANDLER*" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "AI_TOOL_CALL_HANDLER*" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "handler->HandleToolCall" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreDoesNotImplementToolSpecificFallbacks )
{
    const std::string source = readAiRuntimeSource();
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK_EQUAL( source.find( "strictTextualToolCall" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "colonTextualToolCall" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "promoteStrictTextualToolCall" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "normalizeToolCallArguments" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( coreBody.find( "kisurf_run_script" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( ChatRuntimeFollowUpBlocksAvoidRetryStrategyTerminology )
{
    const std::string source = readAiRuntimeSource();
    const std::string followUpRegion = runtimeSourceFunctionBody(
            source,
            "AI_PROVIDER_INPUT_BLOCK toolRequiredFollowUpBlock()",
            "AI_PROVIDER_RESPONSE requiredToolCallMissingResponse(" );

    BOOST_CHECK_EQUAL( followUpRegion.find( ".retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "RetryBlock" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "Retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "fallback" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "You must" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "must now" ), std::string::npos );
    BOOST_CHECK_EQUAL( followUpRegion.find( "Produce a corrected" ), std::string::npos );
    BOOST_CHECK( followUpRegion.find( "runtime_followup_fact" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCorePassesWorkflowProfileContextToExecutor )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK( coreContextBody.find( "m_ToolProfileContext" )
                 != std::string::npos );
    BOOST_CHECK( coreBody.find( "executor->HandleToolCall( providerRequest, toolCall" )
                 != std::string::npos );
    BOOST_CHECK( coreBody.find( "aContext.m_ToolProfileContext" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreAllowsWorkflowToolResultHooks )
{
    const std::string source = readAiRuntimeSource();
    const std::string runtimeHeader = readRepoRelativeFile(
            wxS( "include/kisurf/ai/ai_runtime.h" ) );
    const std::string coreContextBody = runtimeSourceFunctionBody(
            runtimeHeader,
            "struct KICOMMON_API AI_AGENT_CORE_CONTEXT",
            "struct KICOMMON_API AI_AGENT_CORE_RESULT" );
    const std::string coreBody = runtimeSourceFunctionBody(
            source,
            "AI_AGENT_CORE_RESULT AI_AGENT_CORE::Run(",
            "AI_PROVIDER_RESPONSE AI_RUNTIME::Submit( AI_PROVIDER_REQUEST aRequest," );

    BOOST_CHECK( coreContextBody.find( "AI_AGENT_CORE_TOOL_RESULT_HOOK" )
                 != std::string::npos );
    BOOST_CHECK( coreContextBody.find( "m_AfterToolResult" )
                 != std::string::npos );
    BOOST_CHECK( coreContextBody.find( "AI_AGENT_CORE_TOOL_ROUND_HOOK" )
                 != std::string::npos );
    BOOST_CHECK( coreContextBody.find( "m_AfterToolRound" )
                 != std::string::npos );
    BOOST_CHECK( coreBody.find( "aContext.m_AfterToolResult" )
                 != std::string::npos );
    BOOST_CHECK( coreBody.find( "aContext.m_AfterToolRound" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( SharedAgentCoreCarriesInitialToolResults )
{
    CONTINUATION_TOOL_CALL_PROVIDER provider;
    AI_ACTIVITY_LOG                 log( 16 );
    AI_AGENT_CORE                   core;

    AI_TOOL_CALL_RECORD previous;
    previous.m_RequestId = 42;
    previous.m_ToolCallId = wxS( "seed_call" );
    previous.m_ToolName = wxS( "kisurf_previous_tool" );
    previous.m_ResultJson = wxS( "{\"status\":\"seeded\"}" );
    previous.m_Executed = true;

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 42;
    request.m_ToolResults.push_back( previous );

    AI_AGENT_CORE_CONTEXT context;
    context.m_ActivityLog = &log;

    AI_AGENT_CORE_RESULT result = core.Run( provider, request, context );

    BOOST_CHECK_EQUAL( provider.m_CallCount, 1 );
    BOOST_REQUIRE_EQUAL( result.m_Response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( result.m_Response.m_ToolCalls.front().m_ToolCallId
                 == wxS( "seed_call" ) );
    BOOST_CHECK( result.m_Response.m_ToolCalls.front().m_ResultJson
                 == wxS( "{\"status\":\"seeded\"}" ) );
}


BOOST_AUTO_TEST_CASE( MarshalledToolCallHandlerRunsDirectlyOnTargetThread )
{
    FAKE_TOOL_CALL_HANDLER target;
    bool                   dispatchCalled = false;

    AI_MARSHALLED_TOOL_CALL_HANDLER handler(
            target,
            [&]( std::function<void()> )
            {
                dispatchCalled = true;
            },
            []()
            {
                return true;
            } );

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_direct" );
    call.m_ToolName = wxS( "test.runtime_tool" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result =
            handler.HandleToolCall( AI_PROVIDER_REQUEST(), call );

    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( !dispatchCalled );
    BOOST_CHECK_EQUAL( target.m_CallCount, 1 );
}


BOOST_AUTO_TEST_CASE( MarshalledToolCallHandlerQueuesAndWaitsOffTargetThread )
{
    FAKE_TOOL_CALL_HANDLER target;
    std::mutex             mutex;
    std::condition_variable queued;
    std::vector<std::function<void()>> tasks;

    AI_MARSHALLED_TOOL_CALL_HANDLER handler(
            target,
            [&]( std::function<void()> aTask )
            {
                {
                    std::lock_guard<std::mutex> lock( mutex );
                    tasks.push_back( std::move( aTask ) );
                }

                queued.notify_one();
            },
            []()
            {
                return false;
            } );

    AI_TOOL_CALL_RECORD call;
    call.m_ToolCallId = wxS( "call_queued" );
    call.m_ToolName = wxS( "test.runtime_tool" );
    call.m_ArgumentsJson = wxS( "{}" );

    std::optional<AI_TOOL_INVOCATION_RESULT> result;
    std::thread worker(
            [&]()
            {
                result = handler.HandleToolCall( AI_PROVIDER_REQUEST(), call );
            } );

    std::function<void()> task;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        task = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_CHECK_EQUAL( target.m_CallCount, 0 );

    task();
    worker.join();

    BOOST_REQUIRE( result.has_value() );
    BOOST_CHECK( result->m_Executed );
    BOOST_CHECK_EQUAL( target.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( target.m_LastToolCallId, wxString( wxS( "call_queued" ) ) );
}


BOOST_AUTO_TEST_CASE( MarshalledToolExecutionBoundaryQueuesAndWaitsOffTargetThread )
{
    FAKE_TOOL_EXECUTION_BOUNDARY target;
    RUNTIME_REGISTERED_TOOL      tool( wxS( "kisurf_run_script" ) );
    std::mutex                   mutex;
    std::condition_variable      queued;
    std::vector<std::function<void()>> tasks;

    AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY boundary(
            target,
            [&]( std::function<void()> aTask )
            {
                {
                    std::lock_guard<std::mutex> lock( mutex );
                    tasks.push_back( std::move( aTask ) );
                }

                queued.notify_one();
            },
            []()
            {
                return false;
            } );

    AI_TOOL_EXECUTION_CONTEXT context;
    context.m_ExecutionId = 123;
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 77;

    auto runQueuedBool =
            [&]( const std::function<bool()>& aCall ) -> bool
            {
                std::optional<bool> result;
                std::thread worker( [&]() { result = aCall(); } );

                std::function<void()> task;

                {
                    std::unique_lock<std::mutex> lock( mutex );
                    BOOST_REQUIRE( queued.wait_for(
                            lock, std::chrono::seconds( 5 ),
                            [&]() { return !tasks.empty(); } ) );
                    task = std::move( tasks.front() );
                    tasks.clear();
                }

                BOOST_CHECK( !result.has_value() );

                task();
                worker.join();

                BOOST_REQUIRE( result.has_value() );
                return *result;
            };

    wxString beginError;
    BOOST_CHECK( runQueuedBool(
            [&]() { return boundary.BeginRequest( request, beginError ); } ) );
    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 1 );
    BOOST_CHECK_EQUAL( target.m_Events.front(),
                       wxString( wxS( "begin:77" ) ) );

    std::thread mutationWorker(
            [&]()
            {
                boundary.RecordMutationExecution( context, tool );
            } );

    std::function<void()> mutationTask;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        mutationTask = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 1 );
    mutationTask();
    mutationWorker.join();
    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 2 );
    BOOST_CHECK_EQUAL( target.m_Events.back(),
                       wxString( wxS( "mutation:kisurf_run_script" ) ) );
    BOOST_CHECK_EQUAL( target.m_LastExecutionId, 123 );

    wxString commitError;
    BOOST_CHECK( runQueuedBool(
            [&]() { return boundary.CommitRequest( request, commitError ); } ) );
    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 3 );
    BOOST_CHECK_EQUAL( target.m_Events.back(),
                       wxString( wxS( "commit:77" ) ) );

    std::thread rollbackWorker(
            [&]()
            {
                boundary.RollbackRequest( request );
            } );

    std::function<void()> rollbackTask;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        rollbackTask = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 3 );

    rollbackTask();
    rollbackWorker.join();

    BOOST_REQUIRE_EQUAL( target.m_Events.size(), 4 );
    BOOST_CHECK_EQUAL( target.m_Events.back(),
                       wxString( wxS( "rollback:77" ) ) );
}


BOOST_AUTO_TEST_CASE( MarshalledSessionPreviewServiceQueuesAndWaitsOffTargetThread )
{
    FAKE_SESSION_PREVIEW_SERVICE target;
    AI_EXECUTION_SESSION         session = makeRuntimeTestSession( 42 );
    std::mutex                   mutex;
    std::condition_variable      queued;
    std::vector<std::function<void()>> tasks;

    AI_MARSHALLED_SESSION_PREVIEW_SERVICE service(
            target,
            [&]( std::function<void()> aTask )
            {
                {
                    std::lock_guard<std::mutex> lock( mutex );
                    tasks.push_back( std::move( aTask ) );
                }

                queued.notify_one();
            },
            []()
            {
                return false;
            } );

    std::optional<AI_SESSION_PREVIEW_RESULT> result;
    std::thread worker(
            [&]()
            {
                result = service.RenderPreview(
                        session, wxS( "{\"mode\":\"hidden_attempt\"}" ) );
            } );

    std::function<void()> task;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        task = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_CHECK_EQUAL( target.m_RenderCount, 0 );

    task();
    worker.join();

    BOOST_REQUIRE( result.has_value() );
    BOOST_CHECK( result->m_Ok );
    BOOST_CHECK_EQUAL( result->m_PreviewId, 77 );
    BOOST_CHECK_EQUAL( target.m_RenderCount, 1 );
    BOOST_CHECK_EQUAL( target.m_LastSessionId, 42 );
}


BOOST_AUTO_TEST_CASE( MarshalledSessionShadowBoardSeederQueuesAndWaitsOffTargetThread )
{
    FAKE_SESSION_SHADOW_BOARD_SEEDER target;
    AI_EXECUTION_SESSION             session = makeRuntimeTestSession( 44 );
    std::mutex                       mutex;
    std::condition_variable          queued;
    std::vector<std::function<void()>> tasks;

    AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER seeder(
            target,
            [&]( std::function<void()> aTask )
            {
                {
                    std::lock_guard<std::mutex> lock( mutex );
                    tasks.push_back( std::move( aTask ) );
                }

                queued.notify_one();
            },
            []()
            {
                return false;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 1234;

    std::thread worker(
            [&]()
            {
                seeder.Seed( session, request );
            } );

    std::function<void()> task;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        task = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_CHECK_EQUAL( target.m_SeedCount, 0 );

    task();
    worker.join();

    BOOST_CHECK_EQUAL( target.m_SeedCount, 1 );
    BOOST_CHECK_EQUAL( target.m_LastSessionId, 44 );
    BOOST_CHECK_EQUAL( target.m_LastRequestId, 1234 );
}


BOOST_AUTO_TEST_CASE( MarshalledSessionValidationServiceQueuesAndWaitsOffTargetThread )
{
    FAKE_SESSION_VALIDATION_SERVICE target;
    AI_EXECUTION_SESSION            session = makeRuntimeTestSession( 43 );
    std::mutex                      mutex;
    std::condition_variable         queued;
    std::vector<std::function<void()>> tasks;

    AI_MARSHALLED_SESSION_VALIDATION_SERVICE service(
            target,
            [&]( std::function<void()> aTask )
            {
                {
                    std::lock_guard<std::mutex> lock( mutex );
                    tasks.push_back( std::move( aTask ) );
                }

                queued.notify_one();
            },
            []()
            {
                return false;
            } );

    std::optional<AI_SESSION_VALIDATION_RESULT> result;
    std::thread worker(
            [&]()
            {
                result = service.RunValidation(
                        session, wxS( "{\"level\":\"drc_lite\"}" ),
                        wxS( "{\"attempt\":\"facts\"}" ) );
            } );

    std::function<void()> task;

    {
        std::unique_lock<std::mutex> lock( mutex );
        BOOST_REQUIRE( queued.wait_for(
                lock, std::chrono::seconds( 5 ),
                [&]() { return !tasks.empty(); } ) );
        task = std::move( tasks.front() );
        tasks.clear();
    }

    BOOST_CHECK_EQUAL( target.m_CallCount, 0 );

    task();
    worker.join();

    BOOST_REQUIRE( result.has_value() );
    BOOST_CHECK( result->m_Ok );
    BOOST_CHECK_EQUAL( target.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( target.m_LastSessionId, 43 );
    BOOST_CHECK_EQUAL( target.m_LastCurrentResultJson,
                       wxString( wxS( "{\"attempt\":\"facts\"}" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeStreamEventSinkReportsRequestToolAndFinalEvents )
{
    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    std::vector<AI_RUNTIME_STREAM_EVENT> events;
    runtime.SetStreamEventSink(
            [&]( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                events.push_back( aEvent );
            } );

    AI_PROVIDER_REQUEST request;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "clear selection" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Tool result received." ) ) );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_REQUIRE_GE( events.size(), 5 );

    BOOST_CHECK_EQUAL( static_cast<int>( events.at( 0 ).m_Kind ),
                       static_cast<int>( AI_RUNTIME_STREAM_EVENT_KIND::RequestStarted ) );
    BOOST_CHECK_EQUAL( events.at( 0 ).m_Message, wxString( wxS( "Request started." ) ) );

    const auto toolStarted = std::find_if(
            events.begin(), events.end(),
            []( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                return aEvent.m_Kind == AI_RUNTIME_STREAM_EVENT_KIND::ToolCallStarted;
            } );

    BOOST_REQUIRE( toolStarted != events.end() );
    BOOST_CHECK_EQUAL( toolStarted->m_ToolCall.m_ToolName,
                       wxString( wxS( "test.runtime_tool" ) ) );
    BOOST_CHECK( toolStarted->m_Message.Contains( wxS( "test.runtime_tool" ) ) );

    const auto toolFinished = std::find_if(
            events.begin(), events.end(),
            []( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                return aEvent.m_Kind == AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished;
            } );

    BOOST_REQUIRE( toolFinished != events.end() );
    BOOST_CHECK( toolFinished->m_ToolResult.m_Executed );
    BOOST_CHECK_EQUAL( toolFinished->m_ToolResult.m_Message,
                       wxString( wxS( "fake executed" ) ) );

    BOOST_CHECK_EQUAL( static_cast<int>( events.back().m_Kind ),
                       static_cast<int>( AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse ) );
    BOOST_CHECK_EQUAL( events.back().m_TextDelta,
                       wxString( wxS( "Tool result received." ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeUsesConfiguredToolExecutor )
{
    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_TOOL_REGISTRY registry;
    auto tool = std::make_unique<RUNTIME_REGISTERED_TOOL>( wxS( "test.runtime_tool" ) );
    RUNTIME_REGISTERED_TOOL* toolPtr = tool.get();
    BOOST_REQUIRE( registry.Register( std::move( tool ) ) );

    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat,
                               executorLog );
    runtime.SetToolExecutor( &executor );

    AI_PROVIDER_REQUEST request;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "clear selection" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Tool result received." ) ) );
    BOOST_CHECK_EQUAL( toolPtr->m_CallCount, 1 );
    BOOST_CHECK_EQUAL( toolPtr->m_LastExecutionId, 1 );
    BOOST_CHECK_EQUAL( toolPtr->m_LastArguments["action"].get<std::string>(),
                       "pcbnew.InteractiveSelectionTool.selectionClear" );

    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );

    nlohmann::json result = nlohmann::json::parse(
            response.m_ToolCalls.front().m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( result["tool"].get<std::string>(), "test.runtime_tool" );
    BOOST_CHECK_EQUAL( result["payload"]["source"].get<std::string>(), "registry" );
}


BOOST_AUTO_TEST_CASE( RuntimeKeepsToolCompletionVisibleWhenProviderFailsAfterLiveMutation )
{
    auto* provider = new CONTINUATION_PROVIDER_ERROR_AFTER_LIVE_MUTATION();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_TOOL_REGISTRY registry;
    auto tool = std::make_unique<RUNTIME_REGISTERED_TOOL>(
            wxS( "kisurf_run_script" ) );
    RUNTIME_REGISTERED_TOOL* toolPtr = tool.get();
    toolPtr->m_EffectClass = AI_TOOL_EFFECT_CLASS::LiveMutation;
    toolPtr->m_StateChanged = true;
    BOOST_REQUIRE( registry.Register( std::move( tool ) ) );

    AI_ACTIVITY_LOG  executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat,
                               executorLog );
    runtime.SetToolExecutor( &executor );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "create a smoke-test via" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( toolPtr->m_CallCount, 1 );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );

    nlohmann::json envelope = nlohmann::json::parse(
            response.m_ToolCalls.front().m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "live_mutation" );
    BOOST_CHECK_GT( envelope["execution_id"].get<uint64_t>(), 0 );

    BOOST_CHECK( response.m_Body.Contains( wxS( "Tool execution completed" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "provider follow-up failed" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "execution_id" ) ) );
    BOOST_CHECK( response.m_Body.Contains(
            wxString::Format( wxS( "%llu" ),
                              static_cast<unsigned long long>(
                                      envelope["execution_id"].get<uint64_t>() ) ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "effect=live_mutation" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "state_changed=true" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "retry" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "re-run" ) ) );
    BOOST_CHECK( !response.m_Body.Contains(
            wxS( "AI provider network error: Timeout was reached" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "do_not_blindly_reexecute_tools" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRunsFollowUpWhenChatBoardEditSkipsRequiredTools )
{
    auto* provider = new BOARD_EDIT_GUESS_THEN_TOOL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "检查所有的布线" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 2 );

    bool sawFollowUpFact = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 1 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.tool_required.followup" ) )
        {
            sawFollowUpFact = true;
            BOOST_CHECK_EQUAL( block.m_Kind,
                               wxString( wxS( "runtime_followup_fact" ) ) );
            BOOST_CHECK( block.m_Text.Contains(
                    wxS( "require_tool_call=true" ) ) );
            BOOST_CHECK( !block.m_Text.Lower().Contains( wxS( "retry" ) ) );
            BOOST_CHECK( !block.m_Text.Contains( wxS( "You must" ) ) );
        }
    }

    BOOST_CHECK( sawFollowUpFact );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_RequireToolCall );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequireToolCall );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( handler.m_LastToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_CHECK( !provider->m_Requests.at( 2 ).m_RequireToolCall );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksConcreteBoardAnswerWhenRequiredToolIsMissing )
{
    auto* provider = new BOARD_EDIT_ALWAYS_GUESS_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "检查当前是否没有布线" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 2 );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequireToolCall );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Required tool call missing" ) ) );
    BOOST_CHECK( response.m_Body.Contains(
            wxS( "provider did not return a required KiSurf tool call" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "retry" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "no tracks" ) ) );
    BOOST_CHECK( response.m_ToolCalls.empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeRequiresToolBeforeAnsweringChineseFootprintArrangementRequest )
{
    auto* provider = new BOARD_EDIT_ALWAYS_GUESS_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "将所有的封装按照大小从小到大排列" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 2 );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequireToolCall );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Required tool call missing" ) ) );
    BOOST_CHECK( response.m_Body.Contains(
            wxS( "provider did not return a required KiSurf tool call" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "retry" ) ) );
    BOOST_CHECK( response.m_ToolCalls.empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPostToolBoardStateContradiction )
{
    auto* provider = new BOARD_EDIT_QUERY_THEN_CONTRADICT_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    ROUTING_ITEMS_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "检查当前是否没有布线" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Board Edit Provider" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "376" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "未发现任何布线" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    bool sawGroundingCorrection = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 2 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.tool_grounding_conflict.followup" ) )
        {
            sawGroundingCorrection = true;
            BOOST_CHECK( block.m_Text.Contains( wxS( "tool result" ) ) );
            BOOST_CHECK( block.m_Text.Contains( wxS( "376" ) ) );
        }
    }

    BOOST_CHECK( sawGroundingCorrection );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRequiresSummaryBeforeAcceptingZeroRoutingClaim )
{
    auto* provider = new BOARD_EDIT_WRONG_FILTER_THEN_VERIFY_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    ZERO_THEN_SUMMARY_ROUTING_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "检查当前是否没有布线" );
    request.m_MaxToolRounds = 3;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "376" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "未发现任何布线" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_query_board_summary" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    bool sawAbsenceVerification = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 2 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.routing_absence_verify.followup" ) )
        {
            sawAbsenceVerification = true;
            BOOST_CHECK( block.m_Text.Contains( wxS( "kisurf_query_board_summary" ) ) );
        }
    }

    BOOST_CHECK( sawAbsenceVerification );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksRoutingAbsenceClaimAfterFailedRoutingQuery )
{
    auto* provider = new BOARD_EDIT_FAILED_QUERY_THEN_ABSENCE_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAILED_ROUTING_QUERY_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "检查当前是否没有布线" );
    request.m_MaxToolRounds = 3;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_GE( provider->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Tool-grounding conflict" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "tool result" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "未发现任何布线" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "retry" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRequiresMutationToolAfterQueryOnlyForMutationRequest )
{
    auto* provider = new BOARD_MUTATION_QUERY_ONLY_THEN_MUTATE_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    QUERY_THEN_MUTATION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "删除所有的布线" );
    request.m_MaxToolRounds = 4;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_MutationCallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Deleted the routing items." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_RequireToolCall );

    bool sawMutationRequired = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 2 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.mutation_required.followup" ) )
        {
            sawMutationRequired = true;
            BOOST_CHECK( block.m_Text.Contains( wxS( "mutation" ) ) );
            BOOST_CHECK( block.m_Text.Contains( wxS( "kisurf_run_script" ) ) );
        }
    }

    BOOST_CHECK( sawMutationRequired );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotRequireMutationWhenRequestExplicitlyForbidsIt )
{
    auto* provider = new BOARD_MUTATION_QUERY_ONLY_THEN_MUTATE_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    QUERY_THEN_MUTATION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "获取当前板子信息，不要修改板子" );
    request.m_MaxToolRounds = 4;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( handler.m_MutationCallCount, 0 );
    BOOST_CHECK_EQUAL(
            response.m_Body,
            wxString( wxS( "I found 376 routing items, but I have not changed the board." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );

    for( const AI_PROVIDER_REQUEST& submittedRequest : provider->m_Requests )
    {
        for( const AI_PROVIDER_INPUT_BLOCK& block :
             submittedRequest.m_ProviderInputBlocks )
        {
            BOOST_CHECK_NE( block.m_Id,
                            wxString( wxS( "runtime.mutation_required.followup" ) ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( RuntimeRecognizesLiveMutationByToolEnvelopeNotToolName )
{
    auto* provider = new CUSTOM_LIVE_MUTATION_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_TOOL_REGISTRY registry;
    auto queryTool =
            std::make_unique<RUNTIME_REGISTERED_TOOL>( wxS( "kisurf_query_items" ) );
    BOOST_REQUIRE( registry.Register( std::move( queryTool ) ) );

    auto mutationTool = std::make_unique<RUNTIME_REGISTERED_TOOL>(
            wxS( "test.custom_live_mutation" ) );
    RUNTIME_REGISTERED_TOOL* mutationToolPtr = mutationTool.get();
    mutationToolPtr->m_EffectClass = AI_TOOL_EFFECT_CLASS::LiveMutation;
    mutationToolPtr->m_StateChanged = true;
    BOOST_REQUIRE( registry.Register( std::move( mutationTool ) ) );

    AI_ACTIVITY_LOG  executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat,
                               executorLog );
    runtime.SetToolExecutor( &executor );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "删除所有的布线" );
    request.m_MaxToolRounds = 4;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( mutationToolPtr->m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Custom live mutation applied." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "test.custom_live_mutation" ) ) );

    nlohmann::json envelope = nlohmann::json::parse(
            response.m_ToolCalls.back().m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(), "live_mutation" );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( RuntimeRequiresMutationToolForChineseFootprintArrangementRequest )
{
    auto* provider = new BOARD_MUTATION_QUERY_ONLY_THEN_MUTATE_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    QUERY_THEN_MUTATION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "将所有的封装按照大小从小到大排列" );
    request.m_MaxToolRounds = 4;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_MutationCallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Deleted the routing items." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_RequireToolCall );

    bool sawMutationRequired = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 2 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.mutation_required.followup" ) )
            sawMutationRequired = true;
    }

    BOOST_CHECK( sawMutationRequired );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksManualUiFallbackAfterFailedMutationTool )
{
    auto* provider = new MUTATION_FAILURE_THEN_MANUAL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAILED_MUTATION_STATUS_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "创建一个 via 的 3x3 阵列" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_REQUIRE_GE( provider->m_CallCount, 2 );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 2 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 1 ).m_ToolResults.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Required mutation tool missing" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "factual tool result" ) ) );
    BOOST_CHECK( response.m_Body.Contains(
            wxS( "No successful mutation-capable KiSurf tool execution" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "retry" ) ) );
    BOOST_CHECK( !response.m_Body.Lower().Contains( wxS( "model must call" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "KiCad array dialog" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksManualUiFallbackWhenEnvelopeTopLevelFails )
{
    auto* provider = new MUTATION_FAILURE_THEN_MANUAL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAILED_MUTATION_ENVELOPE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "创建一个 via 的 3x3 阵列" );
    request.m_MaxToolRounds = 1;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Required mutation tool missing" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "factual tool result" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "KiCad array dialog" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRequiresBoardSummaryForTrackViaCountQuestions )
{
    auto* provider = new BOARD_COUNT_QUERY_ITEMS_THEN_SUMMARY_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    ROUTING_ITEMS_THEN_SUMMARY_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText =
            wxS( "当前板子有多少条 Track Segments 和 Vias？" );
    request.m_MaxToolRounds = 3;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "370" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "6" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_query_board_summary" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    bool sawSummaryFollowUp = false;

    for( const AI_PROVIDER_INPUT_BLOCK& block :
         provider->m_Requests.at( 2 ).m_ProviderInputBlocks )
    {
        if( block.m_Id == wxS( "runtime.board_count_summary.followup" ) )
        {
            sawSummaryFollowUp = true;
            BOOST_CHECK( block.m_Text.Contains( wxS( "kisurf_query_board_summary" ) ) );
        }
    }

    BOOST_CHECK( sawSummaryFollowUp );
}


BOOST_AUTO_TEST_CASE( RuntimeGroundsFuzzyTrackViaCountAnswerInSummaryFields )
{
    auto* provider = new BOARD_COUNT_QUERY_ITEMS_THEN_SUMMARY_PROVIDER();
    provider->m_ReturnFuzzyAfterSummary = true;
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    ROUTING_ITEMS_THEN_SUMMARY_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText =
            wxS( "当前板子有多少条 Track Segments 和 Vias？" );
    request.m_MaxToolRounds = 3;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Tool-grounded board summary" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Track Segments: 370" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Vias: 6" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "376 routing" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "模型最终回答" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_query_board_summary" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeGroundsContradictoryTrackViaCountAnswerInSummaryFields )
{
    auto* provider = new BOARD_COUNT_QUERY_ITEMS_THEN_SUMMARY_PROVIDER();
    provider->m_ReturnZeroAfterSummary = true;
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    ROUTING_ITEMS_THEN_SUMMARY_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::Chat;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText =
            wxS( "当前板子有多少条 Track Segments 和 Vias？" );
    request.m_MaxToolRounds = 3;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK_EQUAL( response.m_Title,
                       wxString( wxS( "Tool-grounded board summary" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Track Segments: 370" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Vias: 6" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "未发现任何布线" ) ) );
    BOOST_CHECK( !response.m_Body.Contains( wxS( "模型最终回答" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ToolName,
                       wxString( wxS( "kisurf_query_items" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ToolName,
                       wxString( wxS( "kisurf_query_board_summary" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeEmitsProviderTextDeltaStreamEvents )
{
    wxUnsetEnv( wxS( "KISURF_AI_ENABLE_PROVIDER_STREAMING" ) );

    AI_RUNTIME runtime( std::make_unique<STREAMING_TEXT_PROVIDER>() );

    std::vector<AI_RUNTIME_STREAM_EVENT> events;
    runtime.SetStreamEventSink(
            [&]( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                events.push_back( aEvent );
            } );

    AI_PROVIDER_REQUEST request;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "say hello" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Hello" ) ) );

    std::vector<wxString> deltas;
    std::vector<wxString> reasoningDeltas;

    for( const AI_RUNTIME_STREAM_EVENT& event : events )
    {
        if( event.m_Kind == AI_RUNTIME_STREAM_EVENT_KIND::TextDelta )
            deltas.push_back( event.m_TextDelta );
        else if( event.m_Kind == AI_RUNTIME_STREAM_EVENT_KIND::ReasoningDelta )
            reasoningDeltas.push_back( event.m_TextDelta );
    }

    BOOST_REQUIRE_EQUAL( reasoningDeltas.size(), 1 );
    BOOST_CHECK_EQUAL( reasoningDeltas.front(), wxString( wxS( "Plan" ) ) );
    BOOST_REQUIRE_EQUAL( deltas.size(), 2 );
    BOOST_CHECK_EQUAL( deltas.at( 0 ), wxString( wxS( "Hel" ) ) );
    BOOST_CHECK_EQUAL( deltas.at( 1 ), wxString( wxS( "lo" ) ) );

    const auto roundStarted = std::find_if(
            events.begin(), events.end(),
            []( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                return aEvent.m_Kind
                       == AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundStarted;
            } );
    const auto firstOutput = std::find_if(
            events.begin(), events.end(),
            []( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                return aEvent.m_Kind
                       == AI_RUNTIME_STREAM_EVENT_KIND::ProviderFirstOutput;
            } );
    const auto roundFinished = std::find_if(
            events.begin(), events.end(),
            []( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                return aEvent.m_Kind
                       == AI_RUNTIME_STREAM_EVENT_KIND::ProviderRoundFinished;
            } );

    BOOST_REQUIRE( roundStarted != events.end() );
    BOOST_REQUIRE( firstOutput != events.end() );
    BOOST_REQUIRE( roundFinished != events.end() );
    BOOST_CHECK( roundStarted < firstOutput );
    BOOST_CHECK( firstOutput < roundFinished );
    BOOST_CHECK_EQUAL( roundStarted->m_ProviderRound, 1 );
    BOOST_CHECK_EQUAL( firstOutput->m_ProviderRound, 1 );
    BOOST_CHECK_EQUAL( roundFinished->m_ProviderRound, 1 );
    BOOST_CHECK_EQUAL( roundFinished->m_ProviderRetryCount, 1 );
    BOOST_CHECK_EQUAL( static_cast<int>( events.back().m_Kind ),
                       static_cast<int>( AI_RUNTIME_STREAM_EVENT_KIND::FinalResponse ) );
}


BOOST_AUTO_TEST_CASE( RuntimeKeepsProviderStreamingWhenToolsAreAvailable )
{
    auto* provider = new STREAM_SINK_TRACKING_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    std::vector<AI_RUNTIME_STREAM_EVENT> events;
    runtime.SetStreamEventSink(
            [&]( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                events.push_back( aEvent );
            } );

    AI_PROVIDER_REQUEST request;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_UserText = wxS( "use a tool" );
    request.m_ToolCatalogJson = wxS( "[]" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Tracked" ) ) );
    BOOST_CHECK( provider->m_StreamSinkProvided );
}


BOOST_AUTO_TEST_CASE( RuntimeAssignsRequestIdsAndStoresTrace )
{
    AI_RUNTIME runtime( std::make_unique<AI_STUB_PROVIDER>() );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 1 );
    BOOST_CHECK_EQUAL( runtime.TraceRecords().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.TraceRecords().front().m_Response.m_Body, response.m_Body );
}


BOOST_AUTO_TEST_CASE( RuntimeWritesPromptTraceForSubmittedRequest )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "submit" ) );

    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME            runtime( std::make_unique<AI_STUB_PROVIDER>() );
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello trace store" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_CHECK_EQUAL( response.m_RequestId, 1 );
    BOOST_REQUIRE_EQUAL( entries.size(), 1 );
    BOOST_CHECK_EQUAL( entries.front().m_RequestId, 1 );
    BOOST_CHECK_EQUAL( entries.front().m_ProviderStatus,
                       wxString( wxS( "provider_response" ) ) );
    BOOST_CHECK( entries.front().m_PromptTraceJson.Contains( wxS( "user.request" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeUsesOneOutputTokenLimitAcrossRequestKinds )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "budgeted_submit" ) );

    auto* provider = new RECORDING_CHAT_PROVIDER();
    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_RequestKind = AI_PROVIDER_REQUEST_KIND::NextActionDecision;
    request.m_UserText = wxS( "bounded runtime provider input" );
    request.m_ContextOutputTokenLimit = 50000;
    request.m_ToolCatalogJson =
            singleFunctionToolCatalogJson( "observation_read" );

    for( int i = 0; i < 40; ++i )
    {
        AI_ACTIVITY_RECORD activity;
        activity.m_Sequence = static_cast<uint64_t>( i + 1 );
        activity.m_ActionName = wxString::Format( wxS( "activity-%02d" ), i );
        activity.m_Message = wxS( "runtime next action activity" );
        request.m_ContextSnapshot.m_RecentActivity.push_back( activity );
    }

    AI_TOOL_CALL_RECORD result;
    result.m_RequestId = 1;
    result.m_ToolCallId = wxS( "call_runtime_large" );
    result.m_ToolName = wxS( "observation.read" );

    wxString rawPayload;
    for( int i = 0; i < 25000; ++i )
        rawPayload << wxS( "r" );

    result.m_ResultJson = wxS( "{\"observation\":\"" ) + rawPayload
                          + wxS( "RUNTIME_RAW_TOOL_RESULT_NEEDLE\"}" );
    request.m_ToolResults.push_back( result );

    runtime.Submit( request );

    BOOST_REQUIRE_EQUAL( provider->m_CallCount, 1 );
    BOOST_CHECK( provider->m_LastRequest.m_ContextCompiled );
    BOOST_CHECK_EQUAL( provider->m_LastRequest.m_ContextOutputTokenLimit, 50000 );
    BOOST_CHECK( !provider->m_LastRequest.m_CompiledUserMessageText.Contains(
            wxS( "activity-00" ) ) );
    BOOST_CHECK( !provider->m_LastRequest.m_CompiledUserMessageText.Contains(
            wxS( "activity-39" ) ) );
    BOOST_CHECK( provider->m_LastRequest.m_CompiledUserMessageText.Contains(
            wxS( "observation_read" ) ) );
    BOOST_CHECK( !provider->m_LastRequest.m_CompiledUserMessageText.Contains( wxS( "kisurf_get_board_view" ) ) );
    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( !provider->m_LastRequest.m_ToolResults.front().m_ResultJson.Contains(
            wxS( "compressed_tool_result" ) ) );
    BOOST_CHECK( provider->m_LastRequest.m_ToolResults.front().m_ResultJson.Contains(
            wxS( "RUNTIME_RAW_TOOL_RESULT_NEEDLE" ) ) );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 1 );
    BOOST_CHECK( entries.front().m_PromptTraceJson.Contains(
            wxS( "\"counted_toward_context_limit\":false" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeCanCancelKnownRequest )
{
    AI_RUNTIME runtime( std::make_unique<AI_STUB_PROVIDER>() );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "cancel me" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK( runtime.Cancel( response.m_RequestId ) );
    BOOST_CHECK( runtime.TraceRecords().front().m_Cancelled );
    BOOST_CHECK( !runtime.Cancel( 999 ) );
}


BOOST_AUTO_TEST_CASE( RuntimeStoresProviderToolCallsInTrace )
{
    AI_RUNTIME runtime( std::make_unique<TOOL_CALL_PROVIDER>() );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a tool" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( runtime.TraceRecords().size(), 1 );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().front().m_Response.m_ToolCalls.size(), 1 );
    BOOST_CHECK_EQUAL( runtime.TraceRecords().front().m_Response.m_ToolCalls.front().m_ToolCallId,
                       wxString( wxS( "call_runtime" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRecordsToolCallActivityWithoutHandler )
{
    AI_RUNTIME runtime( std::make_unique<TOOL_CALL_PROVIDER>() );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a tool" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );
    std::vector<AI_ACTIVITY_RECORD> records = runtime.ActivityRecords();

    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( !response.m_ToolCalls.front().m_Allowed );
    BOOST_CHECK( !response.m_ToolCalls.front().m_Executed );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.front().m_ErrorCode,
                       wxString( wxS( "no_tool_handler" ) ) );
    BOOST_CHECK( response.m_ToolCalls.front().m_Message.Contains( wxS( "No tool handler" ) ) );
    nlohmann::json resultJson =
            nlohmann::json::parse( response.m_ToolCalls.front().m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( resultJson["tool"].get<std::string>(), "test.runtime_tool" );
    BOOST_CHECK( !resultJson["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( resultJson["status"].get<std::string>(), "blocked" );
    BOOST_CHECK_EQUAL( resultJson["effect"].get<std::string>(), "no_state_change" );
    BOOST_CHECK_EQUAL( resultJson["error_code"].get<std::string>(), "no_tool_handler" );
    BOOST_CHECK( !resultJson["state_changed"].get<bool>() );
    BOOST_CHECK( !resultJson["board_changed"].get<bool>() );
    BOOST_REQUIRE_EQUAL( records.size(), 2 );
    BOOST_CHECK( records.front().m_Kind == AI_ACTIVITY_KIND::ModelToolRequest );
    BOOST_CHECK_EQUAL( records.front().m_ToolCallId, wxString( wxS( "call_runtime" ) ) );
    BOOST_CHECK( records.back().m_Kind == AI_ACTIVITY_KIND::ToolResult );
    BOOST_CHECK_EQUAL( records.back().m_ToolCallId, wxString( wxS( "call_runtime" ) ) );
    BOOST_CHECK_EQUAL( records.back().m_ErrorCode, wxString( wxS( "no_tool_handler" ) ) );
    BOOST_CHECK( !records.back().m_Allowed );
    BOOST_CHECK( !records.back().m_Executed );
}


BOOST_AUTO_TEST_CASE( RuntimeContinuesAfterHandledToolResults )
{
    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a tool" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Tool result received." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    nlohmann::json envelope = nlohmann::json::parse(
            response.m_ToolCalls.front().m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "test.runtime_tool" );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "executed" );
    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK_EQUAL( provider->m_LastRequest.m_ToolResults.front().m_ToolCallId,
                       wxString( wxS( "call_runtime" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.TraceRecords().front().m_Response.m_Body,
                       wxString( wxS( "Tool result received." ) ) );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().front().m_Response.m_ToolCalls.size(), 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeCancelPredicateStopsAfterCompletedToolRound )
{
    auto* provider = new MULTI_ROUND_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "run a cancellable tool loop" );
    request.m_ToolCatalogJson = singleFunctionToolCatalogJson( "test.runtime_tool" );
    request.m_MaxToolRounds = 4;

    bool cancel = false;
    AI_PROVIDER_RESPONSE response = runtime.Submit(
            request,
            [&]( const AI_RUNTIME_STREAM_EVENT& aEvent )
            {
                if( aEvent.m_Kind == AI_RUNTIME_STREAM_EVENT_KIND::ToolCallFinished )
                    cancel = true;
            },
            [&cancel]() { return cancel; } );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 1 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "Request cancelled." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().size(), 1 );
    BOOST_CHECK( runtime.TraceRecords().front().m_Cancelled );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPromoteTextualToolCallEvenWhenCatalogContainsName )
{
    auto provider = std::make_unique<TEXTUAL_TOOL_CALL_PROVIDER>();
    TEXTUAL_TOOL_CALL_PROVIDER* providerPtr = provider.get();
    AI_RUNTIME runtime( std::move( provider ) );
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello" );
    request.m_MaxToolRounds = 2;
    request.m_DisableDefaultTools = true;
    request.m_ToolCatalogJson =
            singleFunctionToolCatalogJson( "kisurf_run_script" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 0 );
    BOOST_CHECK_EQUAL( providerPtr->m_CallCount, 1 );
    BOOST_CHECK( providerPtr->m_LastRequest.m_ToolResults.empty() );
    BOOST_CHECK( response.m_ToolCalls.empty() );
    BOOST_CHECK( response.m_Body.Contains( wxS( "call kisurf_run_script" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPromoteTextualToolCallWithoutCatalog )
{
    auto provider = std::make_unique<TEXTUAL_TOOL_CALL_PROVIDER>();
    TEXTUAL_TOOL_CALL_PROVIDER* providerPtr = provider.get();
    AI_RUNTIME runtime( std::move( provider ) );
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello" );
    request.m_MaxToolRounds = 2;
    request.m_DisableDefaultTools = true;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 0 );
    BOOST_CHECK_EQUAL( providerPtr->m_CallCount, 1 );
    BOOST_CHECK( response.m_ToolCalls.empty() );
    BOOST_CHECK( response.m_Body.Contains( wxS( "kisurf_run_script" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPromoteColonTextualToolCallFallback )
{
    auto provider = std::make_unique<COLON_TEXTUAL_TOOL_CALL_PROVIDER>();
    COLON_TEXTUAL_TOOL_CALL_PROVIDER* providerPtr = provider.get();
    AI_RUNTIME runtime( std::move( provider ) );
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello" );
    request.m_MaxToolRounds = 2;
    request.m_DisableDefaultTools = true;
    request.m_ToolCatalogJson =
            singleFunctionToolCatalogJson( "kisurf_run_script" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 0 );
    BOOST_CHECK_EQUAL( providerPtr->m_CallCount, 1 );
    BOOST_CHECK( providerPtr->m_LastRequest.m_ToolResults.empty() );
    BOOST_CHECK( response.m_ToolCalls.empty() );
    BOOST_CHECK( response.m_Body.Contains( wxS( "call:kisurf_run_script" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeLeavesToolCallArgumentsToExecutorAndToolContract )
{
    auto provider = std::make_unique<NESTED_ATOMIC_TOOL_CALL_PROVIDER>();
    NESTED_ATOMIC_TOOL_CALL_PROVIDER* providerPtr = provider.get();
    AI_RUNTIME runtime( std::move( provider ) );
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "create a via preview" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );

    const nlohmann::json arguments =
            nlohmann::json::parse( handler.m_LastArgumentsJson.ToStdString() );

    BOOST_CHECK_EQUAL( arguments["kind"].get<std::string>(), "pcb.create_via" );
    BOOST_REQUIRE( arguments["arguments"].is_object() );
    BOOST_CHECK( arguments["arguments"].contains( "arguments" ) );
    BOOST_CHECK( arguments["arguments"]["arguments"].contains( "position" ) );
    BOOST_CHECK_EQUAL(
            arguments["arguments"]["arguments"]["position"]["x"].get<int>(),
            10000000 );
    BOOST_CHECK_EQUAL( providerPtr->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Tool result received after nested atomic call." ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeForcesFinalAnswerWhenToolBudgetIsExhausted )
{
    auto* provider = new TOOL_BUDGET_FINALIZATION_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "keep using tools until finalization is required" );
    request.m_MaxToolRounds = 1;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Body,
                       wxString( wxS( "Final answer from available tool results." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 3 );
    BOOST_CHECK( !provider->m_Requests.at( 1 ).m_DisableDefaultTools );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_DisableDefaultTools );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_ToolCatalogJson.IsEmpty() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_CompiledUserMessageText.Contains(
            wxS( "Tool round budget was exhausted" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeWritesPromptTraceForToolContinuationRequest )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "continuation" ) );

    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a tool and continue" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 2 );
    BOOST_CHECK_EQUAL( entries.at( 0 ).m_RequestId, 1 );
    BOOST_CHECK_EQUAL( entries.at( 1 ).m_RequestId, 1 );
    BOOST_CHECK( entries.at( 1 ).m_PromptTraceJson.Contains( wxS( "tool_result" ) ) );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeKeepsLargeToolResultContinuationOutsideOutputTokenLimit )
{
    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    LARGE_RESULT_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a verbose tool and continue" );
    request.m_ContextOutputTokenLimit = 12000;
    request.m_ToolCatalogJson = singleFunctionToolCatalogJson(
            "test.runtime_tool" );

    runtime.Submit( request );

    BOOST_REQUIRE_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( provider->m_LastRequest.m_PromptTraceJson.Contains(
            wxS( "counted_toward_context_limit" ) ) );
    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( nlohmann::json::parse(
                         provider->m_LastRequest.m_ToolResults.front()
                                 .m_ResultJson.ToStdString(), nullptr, false )
                         .is_object() );
}


BOOST_AUTO_TEST_CASE( RuntimeMarksProviderFailureAfterExecutedToolAsAmbiguous )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "post_side_effect" ) );

    auto* provider = new CONTINUATION_ERROR_AFTER_TOOL_PROVIDER();
    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "run tool then provider fails" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( response.m_Title, wxString( wxS( "AI Provider Error" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );
    BOOST_CHECK( response.m_ProviderTraceJson.Contains( wxS( "call_before_failure" ) ) );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 2 );
    BOOST_CHECK_EQUAL( entries.back().m_ProviderStatus,
                       wxString( wxS( "provider_error" ) ) );
    BOOST_CHECK( entries.back().m_ProviderTraceJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeProviderFailureAfterExecutedToolRecordsRecoveryBasis )
{
    auto* provider = new CONTINUATION_ERROR_AFTER_TOOL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    RECOVERABLE_SESSION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "run recoverable session tool then provider fails" );
    request.m_ContextVersion.m_DocumentRevision = 12;
    request.m_ContextVersion.m_SelectionRevision = 3;
    request.m_ContextVersion.m_ViewRevision = 5;
    request.m_ContextSnapshot.m_Version = request.m_ContextVersion;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );

    nlohmann::json trace = nlohmann::json::parse(
            response.m_ProviderTraceJson.ToStdString() );
    BOOST_REQUIRE( trace.contains( "runtime_guard" ) );
    const nlohmann::json& guard = trace["runtime_guard"];
    BOOST_REQUIRE( guard.contains( "recovery_basis" ) );
    const nlohmann::json& recovery = guard["recovery_basis"];

    BOOST_CHECK( recovery["requires_checkpoint_resume"].get<bool>() );
    BOOST_CHECK_EQUAL( recovery["executed_tool_result_count"].get<int>(), 1 );
    BOOST_REQUIRE_EQUAL( recovery["tool_results"].size(), 1 );
    BOOST_CHECK_EQUAL( recovery["tool_results"].at( 0 )["tool_call_id"].get<std::string>(),
                       "call_before_failure" );
    BOOST_CHECK_EQUAL( recovery["tool_results"].at( 0 )["session_id"].get<std::string>(),
                       "chat-session-7" );
    BOOST_CHECK_EQUAL( recovery["tool_results"].at( 0 )["checkpoint_id"].get<int>(), 42 );
    BOOST_CHECK_EQUAL( recovery["tool_results"].at( 0 )["journal_operation_count"].get<int>(),
                       2 );
    BOOST_CHECK_EQUAL( recovery["board_state_version"]["document_revision"].get<int>(), 12 );
    BOOST_CHECK_EQUAL( recovery["board_state_version"]["selection_revision"].get<int>(), 3 );
    BOOST_CHECK_EQUAL( recovery["board_state_version"]["view_revision"].get<int>(), 5 );
}


BOOST_AUTO_TEST_CASE( RuntimeProviderFailureAfterExecutedToolArchivesRecoveryArtifact )
{
    wxString manifestPath = uniqueRuntimeArtifactManifestPath( wxS( "provider_recovery" ) );

    auto* provider = new CONTINUATION_ERROR_AFTER_TOOL_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( manifestPath );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    RECOVERABLE_SESSION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );
    runtime.SetArtifactStore( &artifactStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "run recoverable session tool then provider fails" );
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );
    request.m_ContextVersion.m_DocumentRevision = 12;
    request.m_ContextSnapshot.m_Version = request.m_ContextVersion;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    nlohmann::json trace = nlohmann::json::parse(
            response.m_ProviderTraceJson.ToStdString() );
    BOOST_REQUIRE( trace.contains( "runtime_guard" ) );
    BOOST_REQUIRE( trace["runtime_guard"].contains( "recovery_artifact_ref" ) );

    wxString error;
    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "provider_recovery" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind, wxString( wxS( "chat" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "provider_recovery" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "recovery_basis" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "checkpoint_id" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "chat-session-7" ) ) );

    wxRemoveFile( manifestPath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesLargeToolResultsBeforeContinuation )
{
    wxString manifestPath = uniqueRuntimeArtifactManifestPath( wxS( "continuation" ) );

    auto* provider = new CONTINUATION_TOOL_CALL_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( manifestPath );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    LARGE_RESULT_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );
    runtime.SetArtifactStore( &artifactStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a verbose tool" );
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_ARTIFACT_RECORD> artifacts = artifactStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind, wxString( wxS( "tool_result" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind, wxString( wxS( "chat" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_RetentionClass, wxString( wxS( "trace" ) ) );

    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 1 );
    nlohmann::json providerResult = nlohmann::json::parse(
            provider->m_LastRequest.m_ToolResults.front().m_ResultJson.ToStdString() );
    BOOST_CHECK( providerResult.contains( "payload" ) );
    BOOST_CHECK( !providerResult.contains( "artifact_ref" ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    nlohmann::json archivedEnvelope =
            nlohmann::json::parse( archivedPayload.ToStdString() );
    BOOST_CHECK( archivedEnvelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( archivedEnvelope["payload"]["stdout"].get<std::string>(),
                       nlohmann::json::parse(
                               handler.m_LastResultJson.ToStdString() )["stdout"].get<std::string>() );

    wxRemoveFile( manifestPath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesLargeScriptOutputBeforeContinuation )
{
    wxString manifestPath = uniqueRuntimeArtifactManifestPath( wxS( "script_output" ) );

    auto* provider = new SCRIPT_CONTINUATION_TOOL_CALL_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( manifestPath );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    LARGE_RESULT_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );
    runtime.SetArtifactStore( &artifactStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "run a verbose script cell" );
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_ARTIFACT_RECORD> artifacts = artifactStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind, wxString( wxS( "script_output" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind, wxString( wxS( "chat" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_Source, wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains( wxS( "cell-large" ) ) );

    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 1 );
    nlohmann::json providerResult = nlohmann::json::parse(
            provider->m_LastRequest.m_ToolResults.front().m_ResultJson.ToStdString() );
    BOOST_CHECK( providerResult.contains( "payload" ) );
    BOOST_CHECK( !providerResult.contains( "artifact_ref" ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    nlohmann::json archivedEnvelope =
            nlohmann::json::parse( archivedPayload.ToStdString() );
    BOOST_CHECK( archivedEnvelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( archivedEnvelope["tool"].get<std::string>(),
                       "kisurf_run_script" );
    BOOST_CHECK_EQUAL( archivedEnvelope["payload"]["stdout"].get<std::string>(),
                       nlohmann::json::parse(
                               handler.m_LastResultJson.ToStdString() )["stdout"].get<std::string>() );

    wxRemoveFile( manifestPath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesVisualObservationWithoutDefaultPromptInjection )
{
    wxString manifestPath = uniqueRuntimeArtifactManifestPath( wxS( "visual" ) );

    auto* provider = new RECORDING_CHAT_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( manifestPath );
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetArtifactStore( &artifactStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "inspect the visual frame" );
    request.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    request.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );
    request.m_ContextSnapshot.m_Visual.m_Source = wxS( "pcbnew.canvas.roi" );
    request.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    request.m_ContextSnapshot.m_Visual.m_DataUri =
            wxS( "data:image/png;base64,abcdefghijklmnopqrstuvwxyz0123456789" );
    request.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "frame-chat-1" );
    request.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "roi_raw" );
    request.m_ContextSnapshot.m_Visual.m_WidthPx = 640;
    request.m_ContextSnapshot.m_Visual.m_HeightPx = 480;
    request.m_ContextSnapshot.m_Visual.m_ByteSize = 4096;
    request.m_ContextSnapshot.m_Visual.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-chat-1\",\"frame_kind\":\"roi_raw\","
                 "\"anchors\":[{\"anchor_id\":\"A1\"}]}" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_ARTIFACT_RECORD> artifacts = artifactStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind,
                       wxString( wxS( "visual_observation" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind, wxString( wxS( "chat" ) ) );

    BOOST_CHECK( provider->m_LastRequest.m_ContextSnapshot.m_Visual.HasPixels() );
    BOOST_CHECK( !provider->m_LastRequest.m_PromptTraceJson.Contains(
            artifacts.front().m_Uri ) );
    BOOST_CHECK( provider->m_LastRequest.m_ContextSnapshot.m_Visual.m_SidecarJson
                         .Contains( artifacts.front().m_Uri ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains(
            wxS( "data:image/png;base64,abcdefghijklmnopqrstuvwxyz0123456789" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "frame-chat-1" ) ) );

    wxRemoveFile( manifestPath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeMarksPromptTraceProviderErrors )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "provider_error" ) );

    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME runtime( std::make_unique<ERROR_RESPONSE_PROVIDER>() );
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "trigger provider error" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 1 );
    BOOST_CHECK_EQUAL( entries.front().m_ProviderStatus,
                       wxString( wxS( "provider_error" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeWritesProviderTraceToPromptTraceStore )
{
    wxString path = uniqueRuntimePromptTracePath( wxS( "provider_trace" ) );

    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_RUNTIME runtime( std::make_unique<PROVIDER_TRACE_RESPONSE_PROVIDER>() );
    runtime.SetPromptTraceStore( &traceStore );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "trigger provider retry trace" );

    runtime.Submit( request );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 1 );
    BOOST_CHECK( entries.front().m_ProviderTraceJson.Contains( wxS( "retry_history" ) ) );
    BOOST_CHECK( entries.front().m_ProviderTraceJson.Contains( wxS( "shrunk_retry" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeContinuesUntilMaxToolRounds )
{
    auto* provider = new MULTI_ROUND_TOOL_CALL_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use tools until done" );
    request.m_MaxToolRounds = 2;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "All tool results received." ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.at( 0 ).m_ToolCallId,
                       wxString( wxS( "call_round_1" ) ) );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.at( 1 ).m_ToolCallId,
                       wxString( wxS( "call_round_2" ) ) );
    BOOST_REQUIRE_EQUAL( provider->m_LastRequest.m_ToolResults.size(), 2 );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().size(), 1 );
    BOOST_REQUIRE_EQUAL( runtime.TraceRecords().front().m_Response.m_ToolCalls.size(), 2 );
}


BOOST_AUTO_TEST_CASE( RuntimeStopsRepeatedFailedToolRetryWithNewToolCallIds )
{
    auto* provider = new DUPLICATE_MUTATION_RETRY_PROVIDER();
    AI_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    DUPLICATE_MUTATION_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "create one via only once" );
    request.m_MaxToolRounds = 12;

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );

    BOOST_CHECK_LT( provider->m_CallCount, 6 );
    BOOST_CHECK_EQUAL( handler.m_CallCount, 2 );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 2 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    BOOST_CHECK_EQUAL( response.m_ToolCalls.back().m_ErrorCode,
                       wxString( wxS( "duplicate_mutation_blocked" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeCopiesHandlerResultToToolCallRecord )
{
    AI_RUNTIME             runtime( std::make_unique<TOOL_CALL_PROVIDER>() );
    FAKE_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "use a tool" );

    AI_PROVIDER_RESPONSE response = runtime.Submit( request );
    std::vector<AI_ACTIVITY_RECORD> records = runtime.ActivityRecords();

    BOOST_CHECK_EQUAL( handler.m_CallCount, 1 );
    BOOST_CHECK_EQUAL( handler.m_LastRequestId, response.m_RequestId );
    BOOST_CHECK_EQUAL( handler.m_LastToolCallId, wxString( wxS( "call_runtime" ) ) );
    BOOST_REQUIRE_EQUAL( response.m_ToolCalls.size(), 1 );
    BOOST_CHECK( response.m_ToolCalls.front().m_Allowed );
    BOOST_CHECK( response.m_ToolCalls.front().m_Executed );
    nlohmann::json envelope = nlohmann::json::parse(
            response.m_ToolCalls.front().m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "executed" );
    BOOST_REQUIRE_EQUAL( records.size(), 2 );
    BOOST_CHECK( records.front().m_Kind == AI_ACTIVITY_KIND::ModelToolRequest );
    BOOST_CHECK( records.back().m_Kind == AI_ACTIVITY_KIND::ToolResult );
    BOOST_CHECK( records.back().m_Executed );
}


BOOST_AUTO_TEST_CASE( RuntimeRecordsPythonWorkerEventsAsActivity )
{
    AI_RUNTIME runtime( std::make_unique<PYTHON_EVENT_TOOL_CALL_PROVIDER>() );
    PYTHON_EVENT_TOOL_CALL_HANDLER handler;
    RUNTIME_HANDLER_TOOL_FIXTURE tools( handler );
    tools.Install( runtime );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "route this with a script" );

    runtime.Submit( request );

    std::vector<AI_ACTIVITY_RECORD> records = runtime.ActivityRecords();

    BOOST_REQUIRE_EQUAL( records.size(), 4 );
    BOOST_CHECK( records.at( 0 ).m_Kind == AI_ACTIVITY_KIND::ModelToolRequest );
    BOOST_CHECK( records.at( 1 ).m_Kind == AI_ACTIVITY_KIND::ToolResult );

    const AI_ACTIVITY_RECORD& progress = records.at( 2 );
    BOOST_CHECK( progress.m_Kind == AI_ACTIVITY_KIND::ToolResult );
    BOOST_CHECK_EQUAL( progress.m_ToolCallId, wxString( wxS( "call_run_script" ) ) );
    BOOST_CHECK_EQUAL( progress.m_ActionName, wxString( wxS( "kisurf_run_script.progress" ) ) );
    BOOST_CHECK_EQUAL( progress.m_Message, wxString( wxS( "routed first segment" ) ) );
    BOOST_CHECK( progress.m_Allowed );
    BOOST_CHECK( progress.m_Executed );

    nlohmann::json progressJson = nlohmann::json::parse( progress.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( progressJson["source"].get<std::string>(), "stream" );
    BOOST_CHECK_EQUAL( progressJson["script_id"].get<std::string>(), "script-a" );
    BOOST_CHECK_EQUAL( progressJson["payload"]["segment"].get<int>(), 1 );

    const AI_ACTIVITY_RECORD& inspection = records.at( 3 );
    BOOST_CHECK( inspection.m_Kind == AI_ACTIVITY_KIND::ToolResult );
    BOOST_CHECK_EQUAL( inspection.m_ActionName,
                       wxString( wxS( "kisurf_run_script.inspection" ) ) );
    BOOST_CHECK_EQUAL( inspection.m_Message,
                       wxString( wxS( "needs clearance review" ) ) );

    nlohmann::json inspectionJson =
            nlohmann::json::parse( inspection.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( inspectionJson["source"].get<std::string>(), "script_result" );
    BOOST_CHECK_EQUAL( inspection.m_ResultJson.Find( wxS( "cell_result" ) ),
                       wxNOT_FOUND );
    BOOST_CHECK_EQUAL( inspectionJson["payload"]["severity"].get<std::string>(), "warning" );
}


BOOST_AUTO_TEST_SUITE_END()
