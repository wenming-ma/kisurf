#pragma once

#include <kisurf/ai/ai_provider.h>

#include <future>

// Copies share one discovery task. Reading a budget never waits for the network.
class KICOMMON_API AI_MODEL_CONTEXT_WINDOW
{
public:
    AI_MODEL_CONTEXT_WINDOW( size_t aManualTokens = 0 ) : m_ManualTokens( aManualTokens ) {}
    size_t Tokens() const;

    static AI_MODEL_CONTEXT_WINDOW ForProfile( const AI_MODEL_PROFILE& aProfile,
                                               AI_HTTP_HANDLER aHttp = {} );

private:
    size_t                     m_ManualTokens;
    std::shared_future<size_t> m_Discovery;
};
