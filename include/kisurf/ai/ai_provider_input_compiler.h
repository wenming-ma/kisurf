#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_types.h>

KICOMMON_API AI_PROVIDER_REQUEST AiCompileProviderInput(
        const AI_PROVIDER_REQUEST& aRequest );

KICOMMON_API wxString AiBuildModelToolResultContent( const AI_TOOL_CALL_RECORD& aToolCall,
                                                     const AI_CONTEXT_VERSION& aContextVersion = AI_CONTEXT_VERSION() );

KICOMMON_API void AiRefreshCompiledProviderInput( AI_PROVIDER_REQUEST& aRequest );

KICOMMON_API AI_PROVIDER_REQUEST AiAppendProviderToolExchange(
        const AI_PROVIDER_REQUEST& aRequest,
        const std::vector<AI_TOOL_CALL_RECORD>& aCompletedToolCalls );
