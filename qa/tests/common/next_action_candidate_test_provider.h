#pragma once

#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_provider.h>
#include <nlohmann/json.hpp>

namespace KI_TEST
{
// Script the model's semantic decisions while still exercising the production tool loop.
class CANDIDATE_QUERY_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) final
    {
        if( !m_DeferredBody.empty() && aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision
            && aRequest.m_RequestId == m_RequestId && !aRequest.m_ToolResults.empty()
            && aRequest.m_ToolResults.back().m_ToolCallId == wxS( "qa_candidate_query" ) )
        {
            const auto& result = aRequest.m_ToolResults.back();
            BOOST_REQUIRE_MESSAGE( result.m_Executed && result.m_ErrorCode.empty(), result.m_Message.ToStdString() );
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = aRequest.m_RequestId;
            response.m_Body.swap( m_DeferredBody );
            auto decision = nlohmann::json::parse( response.m_Body.ToStdString() );
            const auto envelope = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
            if( !decision.contains( "selected_candidate_index" )
                && envelope.at( "payload" ).value( "candidate_count", 0 ) > 0 )
            {
                decision["selected_candidate_index"] = 0;
                response.m_Body = wxString::FromUTF8( decision.dump() );
            }
            return response;
        }

        m_DeferredBody.clear();
        return Respond( aRequest );
    }

protected:
    virtual AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& ) = 0;

    void requestCandidates( const AI_PROVIDER_REQUEST& aRequest, AI_PROVIDER_RESPONSE& aResponse )
    {
        if( !aResponse.m_ToolCalls.empty() || aRequest.m_RequestKind != AI_PROVIDER_REQUEST_KIND::NextActionDecision )
            return;
        const auto body = nlohmann::json::parse( aResponse.m_Body.ToStdString(), nullptr, false );
        if( !body.is_object() || body.value( "decision_kind", std::string() ) != "attempt"
            || body.contains( "provider_tool_results" ) )
            return;

        m_RequestId = aRequest.m_RequestId;
        m_DeferredBody.swap( aResponse.m_Body );
        AI_TOOL_CALL_RECORD call;
        call.m_RequestId = aRequest.m_RequestId;
        call.m_ToolCallId = wxS( "qa_candidate_query" );
        call.m_ToolName = wxS( "kisurf_query_candidates" );
        call.m_ArgumentsJson = wxS( "{}" );
        aResponse.m_ToolCalls.push_back( std::move( call ) );
    }

private:
    uint64_t m_RequestId = 0;
    wxString m_DeferredBody;
};
}
