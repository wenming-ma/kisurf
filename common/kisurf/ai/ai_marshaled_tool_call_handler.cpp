#include <kisurf/ai/ai_marshaled_tool_call_handler.h>

#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace
{
AI_TOOL_INVOCATION_RESULT failureResult( const AI_PROVIDER_REQUEST& aRequest,
                                         const AI_TOOL_CALL_RECORD& aToolCall,
                                         const wxString& aCode,
                                         const wxString& aMessage )
{
    AI_TOOL_INVOCATION_RESULT result;
    result.m_RequestId = aRequest.m_RequestId;
    result.m_ToolCallId = aToolCall.m_ToolCallId;
    result.m_ActionName = aToolCall.m_ToolName;
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson =
            wxString::Format( wxS( "{\"status\":\"failed\","
                                   "\"error_code\":\"%s\","
                                   "\"message\":\"%s\"}" ),
                              aCode, aMessage );
    return result;
}


struct MARSHALLED_TOOL_CALL_STATE
{
    std::mutex                m_Mutex;
    std::condition_variable   m_Completed;
    bool                      m_Done = false;
    AI_TOOL_INVOCATION_RESULT m_Result;
};

template<typename ResultT>
struct MARSHALLED_SERVICE_CALL_STATE
{
    std::mutex              m_Mutex;
    std::condition_variable m_Completed;
    bool                    m_Done = false;
    ResultT                 m_Result;
};


struct MARSHALLED_BOUNDARY_CALL_STATE
{
    std::mutex              m_Mutex;
    std::condition_variable m_Completed;
    bool                    m_Done = false;
    bool                    m_Result = false;
    wxString                m_Error;
};


struct MARSHALLED_SEED_CALL_STATE
{
    std::mutex              m_Mutex;
    std::condition_variable m_Completed;
    bool                    m_Done = false;
    std::exception_ptr      m_Exception;
};


AI_SESSION_PREVIEW_RESULT previewFailureResult( const wxString& aCode,
                                                const wxString& aMessage )
{
    AI_SESSION_PREVIEW_RESULT result;
    result.m_Ok = false;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson =
            wxString::Format( wxS( "{\"status\":\"failed\","
                                   "\"error_code\":\"%s\","
                                   "\"message\":\"%s\"}" ),
                              aCode, aMessage );
    return result;
}


AI_BOARD_VIEW_RESULT boardViewFailureResult( const wxString& aCode, const wxString& aMessage )
{
    AI_BOARD_VIEW_RESULT result;
    result.m_Ok = false;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson = wxString::Format( wxS( "{\"status\":\"failed\",\"error_code\":\"%s\",\"message\":\"%s\"}" ),
                                            aCode, aMessage );
    return result;
}


AI_BOARD_VIEW_CONTROL_RESULT boardViewControlFailureResult(
        const wxString& aCode, const wxString& aMessage )
{
    AI_BOARD_VIEW_CONTROL_RESULT result;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson =
            wxString::Format( wxS( "{\"status\":\"failed\",\"error_code\":\"%s\",\"message\":\"%s\"}" ),
                              aCode, aMessage );
    return result;
}


AI_SESSION_VALIDATION_RESULT validationFailureResult( const wxString& aCode,
                                                      const wxString& aMessage )
{
    AI_SESSION_VALIDATION_RESULT result;
    result.m_Ok = false;
    result.m_ErrorCode = aCode;
    result.m_Message = aMessage;
    result.m_ResultJson =
            wxString::Format( wxS( "{\"status\":\"failed\","
                                   "\"error_code\":\"%s\","
                                   "\"message\":\"%s\"}" ),
                              aCode, aMessage );
    return result;
}
} // namespace


AI_MARSHALLED_TOOL_CALL_HANDLER::AI_MARSHALLED_TOOL_CALL_HANDLER(
        AI_TOOL_CALL_HANDLER& aTarget,
        DISPATCH_TO_TARGET_THREAD aDispatchToTargetThread,
        IS_TARGET_THREAD aIsTargetThread ) :
        m_Target( aTarget ),
        m_DispatchToTargetThread( std::move( aDispatchToTargetThread ) ),
        m_IsTargetThread( std::move( aIsTargetThread ) )
{
}


AI_TOOL_INVOCATION_RESULT AI_MARSHALLED_TOOL_CALL_HANDLER::HandleToolCall(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall )
{
    if( m_IsTargetThread && m_IsTargetThread() )
        return m_Target.HandleToolCall( aRequest, aToolCall );

    if( !m_DispatchToTargetThread )
    {
        return failureResult( aRequest, aToolCall, wxS( "marshal_unavailable" ),
                              wxS( "No target-thread dispatcher is available." ) );
    }

    auto state = std::make_shared<MARSHALLED_TOOL_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, aRequest, aToolCall]()
            {
                AI_TOOL_INVOCATION_RESULT result;

                try
                {
                    result = m_Target.HandleToolCall( aRequest, aToolCall );
                }
                catch( const std::exception& e )
                {
                    result = failureResult(
                            aRequest, aToolCall, wxS( "tool_handler_exception" ),
                            wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = failureResult(
                            aRequest, aToolCall, wxS( "tool_handler_exception" ),
                            wxS( "Tool handler raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    return state->m_Result;
}


AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY::AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY(
        AI_TOOL_EXECUTION_BOUNDARY& aTarget,
        DISPATCH_TO_TARGET_THREAD aDispatchToTargetThread,
        IS_TARGET_THREAD aIsTargetThread ) :
        m_Target( aTarget ),
        m_DispatchToTargetThread( std::move( aDispatchToTargetThread ) ),
        m_IsTargetThread( std::move( aIsTargetThread ) )
{
}


bool AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY::BeginRequest(
        const AI_PROVIDER_REQUEST& aRequest, wxString& aError )
{
    if( m_IsTargetThread && m_IsTargetThread() )
        return m_Target.BeginRequest( aRequest, aError );

    if( !m_DispatchToTargetThread )
    {
        aError = wxS( "No target-thread dispatcher is available for execution boundary." );
        return false;
    }

    auto state = std::make_shared<MARSHALLED_BOUNDARY_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aRequest]()
            {
                wxString error;
                bool result = m_Target.BeginRequest( aRequest, error );

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = result;
                    state->m_Error = error;
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    aError = state->m_Error;
    return state->m_Result;
}


void AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY::RecordMutationExecution(
        const AI_TOOL_EXECUTION_CONTEXT& aContext, const AI_TOOL_BASE& aTool )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        m_Target.RecordMutationExecution( aContext, aTool );
        return;
    }

    if( !m_DispatchToTargetThread )
        return;

    auto state = std::make_shared<MARSHALLED_BOUNDARY_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aContext, &aTool]()
            {
                m_Target.RecordMutationExecution( aContext, aTool );

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
}


bool AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY::CommitRequest(
        const AI_PROVIDER_REQUEST& aRequest, wxString& aError )
{
    if( m_IsTargetThread && m_IsTargetThread() )
        return m_Target.CommitRequest( aRequest, aError );

    if( !m_DispatchToTargetThread )
    {
        aError = wxS( "No target-thread dispatcher is available for execution boundary." );
        return false;
    }

    auto state = std::make_shared<MARSHALLED_BOUNDARY_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aRequest]()
            {
                wxString error;
                bool result = m_Target.CommitRequest( aRequest, error );

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = result;
                    state->m_Error = error;
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    aError = state->m_Error;
    return state->m_Result;
}


void AI_MARSHALLED_TOOL_EXECUTION_BOUNDARY::RollbackRequest(
        const AI_PROVIDER_REQUEST& aRequest )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        m_Target.RollbackRequest( aRequest );
        return;
    }

    if( !m_DispatchToTargetThread )
        return;

    auto state = std::make_shared<MARSHALLED_BOUNDARY_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aRequest]()
            {
                m_Target.RollbackRequest( aRequest );

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
}


AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER::AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER(
        AI_SESSION_SHADOW_BOARD_SEEDER& aTarget,
        DISPATCH_TO_TARGET_THREAD aDispatchToTargetThread,
        IS_TARGET_THREAD aIsTargetThread ) :
        m_Target( aTarget ),
        m_DispatchToTargetThread( std::move( aDispatchToTargetThread ) ),
        m_IsTargetThread( std::move( aIsTargetThread ) )
{
}


void AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER::Seed(
        AI_EXECUTION_SESSION& aSession )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        m_Target.Seed( aSession );
        return;
    }

    if( !m_DispatchToTargetThread )
    {
        throw std::runtime_error(
                "No target-thread dispatcher is available for shadow seeding." );
    }

    auto state = std::make_shared<MARSHALLED_SEED_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aSession]()
            {
                try
                {
                    m_Target.Seed( aSession );
                }
                catch( ... )
                {
                    state->m_Exception = std::current_exception();
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );

    if( state->m_Exception )
        std::rethrow_exception( state->m_Exception );
}


void AI_MARSHALLED_SESSION_SHADOW_BOARD_SEEDER::Seed(
        AI_EXECUTION_SESSION& aSession,
        const AI_PROVIDER_REQUEST& aRequest )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        m_Target.Seed( aSession, aRequest );
        return;
    }

    if( !m_DispatchToTargetThread )
    {
        throw std::runtime_error(
                "No target-thread dispatcher is available for shadow seeding." );
    }

    auto state = std::make_shared<MARSHALLED_SEED_CALL_STATE>();

    m_DispatchToTargetThread(
            [this, state, &aSession, aRequest]()
            {
                try
                {
                    m_Target.Seed( aSession, aRequest );
                }
                catch( ... )
                {
                    state->m_Exception = std::current_exception();
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );

    if( state->m_Exception )
        std::rethrow_exception( state->m_Exception );
}


AI_MARSHALLED_SESSION_PREVIEW_SERVICE::AI_MARSHALLED_SESSION_PREVIEW_SERVICE(
        AI_SESSION_PREVIEW_SERVICE& aTarget,
        DISPATCH_TO_TARGET_THREAD aDispatchToTargetThread,
        IS_TARGET_THREAD aIsTargetThread ) :
        m_Target( aTarget ),
        m_DispatchToTargetThread( std::move( aDispatchToTargetThread ) ),
        m_IsTargetThread( std::move( aIsTargetThread ) )
{
}


AI_SESSION_PREVIEW_RESULT AI_MARSHALLED_SESSION_PREVIEW_SERVICE::RenderPreview(
        const AI_EXECUTION_SESSION& aSession, const wxString& aArgumentsJson )
{
    if( m_IsTargetThread && m_IsTargetThread() )
        return m_Target.RenderPreview( aSession, aArgumentsJson );

    if( !m_DispatchToTargetThread )
    {
        return previewFailureResult(
                wxS( "marshal_unavailable" ),
                wxS( "No target-thread dispatcher is available for preview rendering." ) );
    }

    auto state =
            std::make_shared<MARSHALLED_SERVICE_CALL_STATE<AI_SESSION_PREVIEW_RESULT>>();

    m_DispatchToTargetThread(
            [this, state, &aSession, aArgumentsJson]()
            {
                AI_SESSION_PREVIEW_RESULT result;

                try
                {
                    result = m_Target.RenderPreview( aSession, aArgumentsJson );
                }
                catch( const std::exception& e )
                {
                    result = previewFailureResult(
                            wxS( "preview_service_exception" ),
                            wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = previewFailureResult(
                            wxS( "preview_service_exception" ),
                            wxS( "Preview service raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    return state->m_Result;
}


AI_BOARD_VIEW_RESULT
AI_MARSHALLED_SESSION_PREVIEW_SERVICE::CaptureBoardView( const AI_PROVIDER_REQUEST&  aRequest,
                                                         const AI_EXECUTION_SESSION* aHiddenSession )
{
    AI_BOARD_VIEW_SERVICE* target = dynamic_cast<AI_BOARD_VIEW_SERVICE*>( &m_Target );

    if( !target )
    {
        return boardViewFailureResult( wxS( "board_view_service_unavailable" ),
                                       wxS( "The preview service does not implement board-view capture." ) );
    }

    if( m_IsTargetThread && m_IsTargetThread() )
        return target->CaptureBoardView( aRequest, aHiddenSession );

    if( !m_DispatchToTargetThread )
    {
        return boardViewFailureResult( wxS( "marshal_unavailable" ),
                                       wxS( "No target-thread dispatcher is available for board-view capture." ) );
    }

    auto state = std::make_shared<MARSHALLED_SERVICE_CALL_STATE<AI_BOARD_VIEW_RESULT>>();

    m_DispatchToTargetThread(
            [target, state, &aRequest, aHiddenSession]()
            {
                AI_BOARD_VIEW_RESULT result;

                try
                {
                    result = target->CaptureBoardView( aRequest, aHiddenSession );
                }
                catch( const std::exception& e )
                {
                    result = boardViewFailureResult( wxS( "board_view_service_exception" ),
                                                     wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = boardViewFailureResult( wxS( "board_view_service_exception" ),
                                                     wxS( "Board-view service raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock,
                             [&]()
                             {
                                 return state->m_Done;
                             } );
    return state->m_Result;
}


AI_BOARD_VIEW_CONTROL_RESULT
AI_MARSHALLED_SESSION_PREVIEW_SERVICE::SetLayerVisibility(
        const wxString& aArgumentsJson )
{
    AI_BOARD_VIEW_CONTROL_SERVICE* target =
            dynamic_cast<AI_BOARD_VIEW_CONTROL_SERVICE*>( &m_Target );

    if( !target )
    {
        return boardViewControlFailureResult(
                wxS( "board_view_control_service_unavailable" ),
                wxS( "The preview service does not implement board-view control." ) );
    }

    if( m_IsTargetThread && m_IsTargetThread() )
        return target->SetLayerVisibility( aArgumentsJson );

    if( !m_DispatchToTargetThread )
    {
        return boardViewControlFailureResult(
                wxS( "marshal_unavailable" ),
                wxS( "No target-thread dispatcher is available for board-view control." ) );
    }

    auto state = std::make_shared<
            MARSHALLED_SERVICE_CALL_STATE<AI_BOARD_VIEW_CONTROL_RESULT>>();
    m_DispatchToTargetThread(
            [target, state, aArgumentsJson]()
            {
                AI_BOARD_VIEW_CONTROL_RESULT result;

                try
                {
                    result = target->SetLayerVisibility( aArgumentsJson );
                }
                catch( const std::exception& e )
                {
                    result = boardViewControlFailureResult(
                            wxS( "board_view_control_service_exception" ),
                            wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = boardViewControlFailureResult(
                            wxS( "board_view_control_service_exception" ),
                            wxS( "Board-view control raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    return state->m_Result;
}


AI_BOARD_VIEW_CONTROL_RESULT
AI_MARSHALLED_SESSION_PREVIEW_SERVICE::NavigateBoardView(
        const AI_PROVIDER_REQUEST& aRequest, const wxString& aArgumentsJson )
{
    AI_BOARD_VIEW_CONTROL_SERVICE* target =
            dynamic_cast<AI_BOARD_VIEW_CONTROL_SERVICE*>( &m_Target );

    if( !target )
    {
        return boardViewControlFailureResult(
                wxS( "board_view_control_service_unavailable" ),
                wxS( "The preview service does not implement board-view control." ) );
    }

    if( m_IsTargetThread && m_IsTargetThread() )
        return target->NavigateBoardView( aRequest, aArgumentsJson );

    if( !m_DispatchToTargetThread )
    {
        return boardViewControlFailureResult(
                wxS( "marshal_unavailable" ),
                wxS( "No target-thread dispatcher is available for board-view control." ) );
    }

    auto state = std::make_shared<
            MARSHALLED_SERVICE_CALL_STATE<AI_BOARD_VIEW_CONTROL_RESULT>>();
    m_DispatchToTargetThread(
            [target, state, &aRequest, aArgumentsJson]()
            {
                AI_BOARD_VIEW_CONTROL_RESULT result;

                try
                {
                    result = target->NavigateBoardView( aRequest, aArgumentsJson );
                }
                catch( const std::exception& e )
                {
                    result = boardViewControlFailureResult(
                            wxS( "board_view_control_service_exception" ),
                            wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = boardViewControlFailureResult(
                            wxS( "board_view_control_service_exception" ),
                            wxS( "Board-view control raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    return state->m_Result;
}


void AI_MARSHALLED_SESSION_PREVIEW_SERVICE::ClearPreview( uint64_t aSessionId )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        m_Target.ClearPreview( aSessionId );
        return;
    }

    if( !m_DispatchToTargetThread )
        return;

    auto state =
            std::make_shared<MARSHALLED_SERVICE_CALL_STATE<bool>>();

    m_DispatchToTargetThread(
            [this, state, aSessionId]()
            {
                try
                {
                    m_Target.ClearPreview( aSessionId );
                }
                catch( ... )
                {
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = true;
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
}


AI_MARSHALLED_SESSION_VALIDATION_SERVICE::AI_MARSHALLED_SESSION_VALIDATION_SERVICE(
        AI_SESSION_VALIDATION_SERVICE& aTarget,
        DISPATCH_TO_TARGET_THREAD aDispatchToTargetThread,
        IS_TARGET_THREAD aIsTargetThread ) :
        m_Target( aTarget ),
        m_DispatchToTargetThread( std::move( aDispatchToTargetThread ) ),
        m_IsTargetThread( std::move( aIsTargetThread ) )
{
}


AI_SESSION_VALIDATION_RESULT
AI_MARSHALLED_SESSION_VALIDATION_SERVICE::RunValidation(
        const AI_EXECUTION_SESSION& aSession, const wxString& aArgumentsJson,
        const wxString& aCurrentResultJson )
{
    if( m_IsTargetThread && m_IsTargetThread() )
    {
        return m_Target.RunValidation( aSession, aArgumentsJson,
                                       aCurrentResultJson );
    }

    if( !m_DispatchToTargetThread )
    {
        return validationFailureResult(
                wxS( "marshal_unavailable" ),
                wxS( "No target-thread dispatcher is available for validation." ) );
    }

    auto state =
            std::make_shared<MARSHALLED_SERVICE_CALL_STATE<AI_SESSION_VALIDATION_RESULT>>();

    m_DispatchToTargetThread(
            [this, state, &aSession, aArgumentsJson, aCurrentResultJson]()
            {
                AI_SESSION_VALIDATION_RESULT result;

                try
                {
                    result = m_Target.RunValidation( aSession, aArgumentsJson,
                                                     aCurrentResultJson );
                }
                catch( const std::exception& e )
                {
                    result = validationFailureResult(
                            wxS( "validation_service_exception" ),
                            wxString::FromUTF8( e.what() ) );
                }
                catch( ... )
                {
                    result = validationFailureResult(
                            wxS( "validation_service_exception" ),
                            wxS( "Validation service raised an unknown exception." ) );
                }

                {
                    std::lock_guard<std::mutex> lock( state->m_Mutex );
                    state->m_Result = std::move( result );
                    state->m_Done = true;
                }

                state->m_Completed.notify_one();
            } );

    std::unique_lock<std::mutex> lock( state->m_Mutex );
    state->m_Completed.wait( lock, [&]() { return state->m_Done; } );
    return state->m_Result;
}
