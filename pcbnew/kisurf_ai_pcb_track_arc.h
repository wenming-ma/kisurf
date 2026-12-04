/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <kisurf/ai/ai_script_tool_contract.h>
#include <pcb_track.h>
#include <nlohmann/json.hpp>

inline nlohmann::json KisurfTrackArcGeometry( const PCB_ARC& aArc )
{
    auto point = []( const VECTOR2I& p ) -> nlohmann::json { return { { "x", p.x }, { "y", p.y } }; };
    return { { "start", point( aArc.GetStart() ) }, { "mid", point( aArc.GetMid() ) },
             { "end", point( aArc.GetEnd() ) }, { "width", aArc.GetWidth() } };
}

inline bool KisurfApplyTrackArcPatch( PCB_ARC& aArc, const nlohmann::json& aPatch, wxString& aError )
{
    if( !KISURF_AI_SCRIPT_TOOL_CONTRACT::ValidateTrackArcGeometryPatch( aPatch, aError ) )
        return false;

    auto point = [&]( const char* key )
    {
        const auto& p = aPatch.at( key );
        return VECTOR2I( p.at( "x" ).get<int>(), p.at( "y" ).get<int>() );
    };
    if( aPatch.contains( "start" ) )
        aArc.SetStart( point( "start" ) );
    if( aPatch.contains( "mid" ) )
        aArc.SetMid( point( "mid" ) );
    if( aPatch.contains( "end" ) )
        aArc.SetEnd( point( "end" ) );
    if( aPatch.contains( "width" ) )
        aArc.SetWidth( aPatch.at( "width" ).get<int>() );
    return true;
}

inline bool KisurfLoadTrackArcPreview( PCB_ARC& aArc, const nlohmann::json& aGeometry )
{
    nlohmann::json patch = nlohmann::json::object();
    for( const char* key : { "start", "mid", "end", "width" } )
    {
        if( !aGeometry.contains( key ) )
            return false;
        patch[key] = aGeometry.at( key );
    }
    wxString error;
    return KisurfApplyTrackArcPatch( aArc, patch, error );
}
