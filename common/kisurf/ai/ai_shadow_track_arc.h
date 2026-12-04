/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <geometry/shape_arc.h>
#include <geometry/shape_segment.h>
#include <kisurf/ai/ai_script_tool_contract.h>
#include <nlohmann/json.hpp>
#include <optional>

inline std::optional<SHAPE_ARC> AiShadowTrackArc( const nlohmann::json& aGeometry )
{
    nlohmann::json fields = nlohmann::json::object();
    for( const char* key : { "start", "mid", "end", "width" } )
    {
        if( !aGeometry.contains( key ) )
            return std::nullopt;
        fields[key] = aGeometry.at( key );
    }
    wxString error;
    if( !KISURF_AI_SCRIPT_TOOL_CONTRACT::ValidateTrackArcGeometryPatch( fields, error ) )
        return std::nullopt;
    auto point = [&]( const char* key )
    {
        const auto& p = fields.at( key );
        return VECTOR2I( p.at( "x" ).get<int>(), p.at( "y" ).get<int>() );
    };
    return SHAPE_ARC( point( "start" ), point( "mid" ), point( "end" ), fields.at( "width" ).get<int>() );
}

inline BOX2I AiShadowTrackArcBounds( const SHAPE_ARC& aArc )
{
    // Match PCB_TRACK::GetBoundingBox's stroked bounds and inclusive last IU.
    BOX2I box = aArc.IsEffectiveLine()
                        ? SHAPE_SEGMENT( aArc.GetStart(), aArc.GetEnd(), aArc.GetWidth() ).BBox()
                        : aArc.BBox();
    const int width = aArc.GetWidth();
    box.Inflate( width / 2 + width % 2 );
    return BOX2ISafe( box.GetOrigin(), VECTOR2L( box.GetWidth(), box.GetHeight() ) + VECTOR2L( 1, 1 ) );
}
