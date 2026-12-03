/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#pragma once

#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_provider.h>
#include <kisurf_ai_pcb_session_preview_service.h>
#include <wx/image.h>

namespace KI_TEST
{
class SCRIPTED_PLACEMENT_PROVIDER : public AI_PROVIDER
{
public:
    wxString m_ScriptArgs;
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& req ) override
    {
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = req.m_RequestId;
        if( req.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
            response.m_Body = wxS( R"({"decision_kind":"attempt","opportunity_type":"placement"})" );
        else
        {
            const size_t turn = req.m_ToolResults.size();
            if( turn )
            {
                const auto& result = req.m_ToolResults.back();
                BOOST_REQUIRE_MESSAGE( result.m_Executed && result.m_ErrorCode.IsEmpty(),
                                       result.m_Message.ToStdString() );
            }
            if( turn < 3 )
            {
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = req.m_RequestId;
                call.m_ToolCallId = wxString::Format( wxS( "placement_%zu" ), turn );
                call.m_ToolName = turn == 0 ? wxS( "kisurf_run_script" )
                                    : turn == 1 ? wxS( "kisurf_get_board_view" )
                                                : wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = turn == 0 ? m_ScriptArgs : wxString( wxS( "{}" ) );
                response.m_ToolCalls.push_back( std::move( call ) );
            }
            else
                response.m_Body = wxS( R"({"decision_kind":"publish","review_basis":{"render_valid":true,"validation_passed":true,"budget_within_limits":true,"self_review_passed":true}})" );
        }
        return response;
    }
};


inline void configureTestFrameCapture( KISURF_AI_PCB_SESSION_PREVIEW_SERVICE& aPreview )
{
    // Supply capture pixels without requiring an on-screen canvas in this fixture.
    aPreview.SetPreviewFrameCaptureProvider( []( uint64_t id, const AI_EXECUTION_SESSION& )
    {
        wxImage image( 8, 8 );
        AI_VISUAL_CONTEXT_FRAME_REQUEST request;
        request.m_FrameId = wxString::Format( wxS( "placement_%llu" ), static_cast<unsigned long long>( id ) );
        request.m_FrameKind = wxS( "preview_after" );
        request.m_Source = wxS( "qa.placement_frame" );
        return BuildAiVisualContextFrameFromImage( image, request ).m_Snapshot;
    } );
}
}
