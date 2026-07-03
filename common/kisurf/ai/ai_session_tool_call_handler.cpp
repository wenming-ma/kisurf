/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_accept_applier.h>
#include <kisurf/ai/ai_atomic_operation_executor.h>
#include <kisurf/ai/ai_script_tool_contract.h>
#include <kisurf/ai/ai_shadow_board.h>

#include <core/typeinfo.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr uint64_t DEFAULT_SCRIPT_OPERATION_LIMIT = 256;
constexpr uint64_t DEFAULT_QUERY_ITEM_LIMIT = 200;
constexpr uint64_t MAX_QUERY_ITEM_LIMIT = 1000;

class SCOPE_EXIT
{
public:
    explicit SCOPE_EXIT( std::function<void()> aFn ) :
            m_Fn( std::move( aFn ) )
    {
    }

    ~SCOPE_EXIT()
    {
        if( m_Fn )
            m_Fn();
    }

private:
    std::function<void()> m_Fn;
};

std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromJson( const nlohmann::json& aJson )
{
    return wxString::FromUTF8( aJson.dump().c_str() );
}


AI_EDITOR_KIND effectiveEditorKind( const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_EditorKind != AI_EDITOR_KIND::Unknown )
        return aRequest.m_EditorKind;

    return aRequest.m_ContextSnapshot.m_EditorKind;
}


AI_CONTEXT_VERSION effectiveContextVersion( const AI_PROVIDER_REQUEST& aRequest )
{
    if( aRequest.m_ContextVersion.IsValid() )
        return aRequest.m_ContextVersion;

    return aRequest.m_ContextSnapshot.m_Version;
}


wxString defaultBoardId( AI_EDITOR_KIND aEditorKind )
{
    switch( aEditorKind )
    {
    case AI_EDITOR_KIND::Pcb:
        return wxS( "active-pcb" );

    case AI_EDITOR_KIND::Schematic:
        return wxS( "active-schematic" );

    case AI_EDITOR_KIND::Unknown:
    default:
        return wxS( "active-editor" );
    }
}


bool isSessionTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_open_session" )
           || aToolName == wxS( "kisurf_close_session" )
           || aToolName == wxS( "kisurf_run_cell" )
           || aToolName == wxS( "kisurf_run_atomic_operation" )
           || aToolName == wxS( "kisurf_begin_step" )
           || aToolName == wxS( "kisurf_end_step" )
           || aToolName == wxS( "kisurf_checkpoint" )
           || aToolName == wxS( "kisurf_rollback_to" )
           || aToolName == wxS( "kisurf_cancel_session" )
           || aToolName == wxS( "kisurf_reject_session" )
           || aToolName == wxS( "kisurf_accept_session" )
           || aToolName == wxS( "kisurf_observe_step" )
           || aToolName == wxS( "kisurf_query_board_summary" )
           || aToolName == wxS( "kisurf_query_items" )
           || aToolName == wxS( "kisurf_query_item" )
           || aToolName == wxS( "kisurf_query_unplaced_footprints" )
           || aToolName == wxS( "kisurf_query_selection" )
           || aToolName == wxS( "kisurf_query_nets" )
           || aToolName == wxS( "kisurf_query_layers" )
           || aToolName == wxS( "kisurf_query_design_rules" )
           || aToolName == wxS( "kisurf_query_viewport" )
           || aToolName == wxS( "kisurf_query_activity_timeline" )
           || aToolName == wxS( "kisurf_render_preview" )
           || aToolName == wxS( "kisurf_run_validation" );
}


nlohmann::json sessionToolNamesJson()
{
    return nlohmann::json::array(
            { "kisurf_open_session",
              "kisurf_close_session",
              "kisurf_run_cell",
              "kisurf_run_atomic_operation",
              "kisurf_begin_step",
              "kisurf_end_step",
              "kisurf_checkpoint",
              "kisurf_rollback_to",
              "kisurf_cancel_session",
              "kisurf_reject_session",
              "kisurf_accept_session",
              "kisurf_observe_step",
              "kisurf_query_board_summary",
              "kisurf_query_items",
              "kisurf_query_item",
              "kisurf_query_unplaced_footprints",
              "kisurf_query_selection",
              "kisurf_query_nets",
              "kisurf_query_layers",
              "kisurf_query_design_rules",
              "kisurf_query_viewport",
              "kisurf_query_activity_timeline",
              "kisurf_render_preview",
              "kisurf_run_validation" } );
}


nlohmann::json chatDirectToolNamesJson()
{
    return nlohmann::json::array(
            { "kisurf_run_cell",
              "kisurf_run_atomic_operation",
              "kisurf_query_board_summary",
              "kisurf_query_items",
              "kisurf_query_item",
              "kisurf_query_unplaced_footprints",
              "kisurf_query_selection",
              "kisurf_query_nets",
              "kisurf_query_layers",
              "kisurf_query_design_rules",
              "kisurf_query_viewport",
              "kisurf_query_activity_timeline",
              "kisurf_run_validation" } );
}


bool isChatDirectTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_run_cell" )
           || aToolName == wxS( "kisurf_run_atomic_operation" )
           || aToolName == wxS( "kisurf_query_board_summary" )
           || aToolName == wxS( "kisurf_query_items" )
           || aToolName == wxS( "kisurf_query_item" )
           || aToolName == wxS( "kisurf_query_unplaced_footprints" )
           || aToolName == wxS( "kisurf_query_selection" )
           || aToolName == wxS( "kisurf_query_nets" )
           || aToolName == wxS( "kisurf_query_layers" )
           || aToolName == wxS( "kisurf_query_design_rules" )
           || aToolName == wxS( "kisurf_query_viewport" )
           || aToolName == wxS( "kisurf_query_activity_timeline" )
           || aToolName == wxS( "kisurf_run_validation" );
}


bool chatDirectToolRequiresCurrentBoardAdapter( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_query_board_summary" )
           || aToolName == wxS( "kisurf_query_items" )
           || aToolName == wxS( "kisurf_query_item" )
           || aToolName == wxS( "kisurf_query_nets" );
}


nlohmann::json sessionAtomicOperationSetJson()
{
    return KISURF_AI_SCRIPT_TOOL_CONTRACT::AtomicOperationEntriesJson();
}


nlohmann::json scriptRuntimeContractJson( const char* aExecutionTarget )
{
    return KISURF_AI_SCRIPT_TOOL_CONTRACT::RuntimeContractJson(
            aExecutionTarget );
}


nlohmann::json pythonSdkContractJson( const char* aExecutionTarget )
{
    return KISURF_AI_SCRIPT_TOOL_CONTRACT::PythonSdkContractJson(
            aExecutionTarget );
}


nlohmann::json catalogPointSchema( const char* aDescription )
{
    auto directPoint =
            []( const char* aDescriptionText, bool aUseMillimeterDescription )
            {
                std::string description = aDescriptionText;

                if( aUseMillimeterDescription )
                {
                    description +=
                            " Small numeric x/y values are millimeters; large "
                            "integer values are KiCad internal units.";
                }

                return nlohmann::json{
                    { "type", "object" },
                    { "description", description },
                    { "additionalProperties", false },
                    { "properties",
                      { { "x", { { "type", "number" } } },
                        { "y", { { "type", "number" } } } } },
                    { "required", nlohmann::json::array( { "x", "y" } ) }
                };
            };

    auto pointReference =
            []()
            {
                return nlohmann::json{
                    { "description", "Handle alias, handle id, handle object, or direct point." },
                    { "anyOf",
                      nlohmann::json::array(
                              { { { "type", "string" },
                                  { "description", "Model-readable handle alias." } },
                                { { "type", "integer" },
                                  { "minimum", 1 },
                                  { "description", "Session-local handle id." } },
                                { { "type", "object" },
                                  { "additionalProperties", true },
                                  { "description",
                                    "Handle object such as {alias} or {handle_id,generation}." } },
                                { { "type", "object" },
                                  { "additionalProperties", false },
                                  { "properties",
                                    { { "x", { { "type", "number" } } },
                                      { "y", { { "type", "number" } } } } },
                                  { "required",
                                    nlohmann::json::array( { "x", "y" } ) } } } ) }
                };
            };

    const nlohmann::json offsetPoint =
            directPoint( "Offset point or delta.", false );

    return { { "description", aDescription },
             { "anyOf",
               nlohmann::json::array(
                       { directPoint( "Model-facing point shortcut.",
                                      true ),
                         { { "type", "object" },
                           { "description", "Explicit millimeter point shortcut." },
                           { "additionalProperties", false },
                           { "properties",
                             { { "x_mm", { { "type", "number" } } },
                               { "y_mm", { { "type", "number" } } } } },
                           { "required",
                             nlohmann::json::array( { "x_mm", "y_mm" } ) } },
                         { { "type", "object" },
                           { "description", "Millimeter point with explicit units." },
                           { "additionalProperties", false },
                           { "properties",
                             { { "x", { { "type", "number" } } },
                               { "y", { { "type", "number" } } },
                               { "units",
                                 { { "type", "string" },
                                   { "enum",
                                     nlohmann::json::array(
                                             { "mm", "millimeter", "millimeters" } ) } } } } },
                           { "required",
                             nlohmann::json::array( { "x", "y", "units" } ) } },
                         { { "type", "array" },
                           { "description",
                             "Two-number millimeter shortcut: [x_mm, y_mm]." },
                           { "items", { { "type", "number" } } },
                           { "minItems", 2 },
                           { "maxItems", 2 } },
                         { { "type", "string" },
                           { "description", "Point resolved from a handle alias." } },
                         { { "type", "integer" },
                           { "minimum", 1 },
                           { "description", "Point resolved from a session-local handle id." } },
                         { { "type", "object" },
                           { "description",
                             "Point resolved from a handle or alias plus an optional offset." },
                           { "additionalProperties", false },
                           { "properties",
                             { { "relative_to", pointReference() },
                               { "anchor",
                                 { { "type", "string" },
                                   { "enum",
                                     nlohmann::json::array(
                                             { "center", "position", "start", "end",
                                               "midpoint", "bbox_min", "bbox_max",
                                               "min", "max" } ) } } },
                               { "offset", offsetPoint } } },
                           { "required",
                             nlohmann::json::array( { "relative_to" } ) } },
                         { { "type", "object" },
                           { "description",
                             "Point interpolated between two point expressions." },
                           { "additionalProperties", false },
                           { "properties",
                             { { "between",
                                 { { "type", "array" },
                                   { "items", pointReference() },
                                   { "minItems", 2 },
                                   { "maxItems", 2 } } },
                               { "t", { { "type", "number" } } },
                               { "fraction", { { "type", "number" } } },
                               { "percent", { { "type", "number" } } },
                               { "offset", offsetPoint } } },
                           { "required",
                             nlohmann::json::array( { "between" } ) } } } ) } };
}


[[maybe_unused]]
nlohmann::json catalogLengthSchema( const char* aDescription, double aMinimum )
{
    const std::string description =
            std::string( aDescription )
            + " Accepts internal integer units, or a positive number below "
              "1000 as millimeters.";

    return { { "type", "number" },
             { "minimum", aMinimum },
             { "description", description } };
}


nlohmann::json catalogCoordinateContractJson()
{
    return {
        { "direct_point",
          { { "description",
              "Absolute board coordinate. Prefer {x_mm,y_mm} or [x_mm,y_mm] "
              "when working from human-visible millimeter values; canonical "
              "{x,y} stays in internal units." },
            { "shape",
              { { "x/y", "canonical internal integers" },
                { "x_mm/y_mm", "explicit millimeter numbers" },
                { "[x_mm,y_mm]", "two-number millimeter shortcut" } } } } },
        { "relative_point",
          { { "description",
              "Point resolved from a live session handle before journaling." },
            { "shape",
              { { "relative_to", "handle alias, handle id, or handle object" },
                { "anchor", "center|position|start|end|midpoint|bbox_min|bbox_max" },
                { "offset", { { "x", "integer" }, { "y", "integer" } } } } } } },
        { "between_point",
          { { "description",
              "Interpolated point between two direct or referenced points." },
            { "shape",
              { { "between", "array of two point expressions" },
                { "t", "0.0-1.0 fraction" },
                { "percent", "0-100 percentage alternative to t" },
                { "offset", { { "x", "integer" }, { "y", "integer" } } } } } } },
        { "parallel_track",
          { { "description",
              "pcb.create_track_segment can use parallel_to plus offset; executor "
              "lowers it to absolute start/end before journal replay." },
            { "shape",
              { { "parallel_to", "track segment handle alias, id, or handle object" },
                { "offset", { { "x", "integer" }, { "y", "integer" } } } } } } },
        { "journal_policy",
          "Relative and parallel expressions are lowered to absolute x/y points before "
          "they enter the session journal." }
    };
}


nlohmann::json catalogHandleSchema( const char* aDescription )
{
    return { { "description", aDescription },
             { "anyOf",
               nlohmann::json::array(
                       { { { "type", "string" },
                           { "description", "Session handle alias." } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "alias", { { "type", "string" } } } } },
                           { "required",
                             nlohmann::json::array( { "alias" } ) } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "uuid", { { "type", "string" } } },
                               { "type", { { "type", "string" } } },
                               { "alias", { { "type", "string" } } } } },
                           { "required",
                             nlohmann::json::array( { "uuid" } ) } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "session_id",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "handle_id",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "generation",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "alias", { { "type", "string" } } } } },
                           { "required",
                             nlohmann::json::array( { "handle_id" } ) } } } ) } };
}


[[maybe_unused]]
nlohmann::json catalogHandleArraySchema( const char* aDescription )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", catalogHandleSchema( "Session handle or alias." ) },
             { "minItems", 1 } };
}


nlohmann::json catalogQueryHandleFilterSchema()
{
    return { { "description",
               "Handle filter as an alias, session-local handle id, or handle object." },
             { "anyOf",
               nlohmann::json::array(
                       { { { "type", "string" },
                           { "description", "Session handle alias." } },
                         { { "type", "integer" }, { "minimum", 1 } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "uuid", { { "type", "string" } } },
                               { "type", { { "type", "string" } } },
                               { "alias", { { "type", "string" } } } } },
                           { "required",
                             nlohmann::json::array( { "uuid" } ) } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "session_id",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "handle_id",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "generation",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "alias", { { "type", "string" } } } } },
                           { "required",
                             nlohmann::json::array( { "handle_id" } ) } } } ) } };
}


nlohmann::json catalogStringArraySchema( const char* aDescription )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", { { "type", "string" } } },
             { "minItems", 1 } };
}


nlohmann::json catalogPointArraySchema( const char* aDescription, int aMinItems )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", catalogPointSchema( "Internal-coordinate x/y point." ) },
             { "minItems", aMinItems } };
}


[[maybe_unused]]
nlohmann::json catalogSurfacePatchSchema()
{
    nlohmann::json valueSchema =
            { { "description",
                "Scalar or structured value to write into the target surface." } };

    nlohmann::json rangeCellSchema =
            { { "type", "object" },
              { "additionalProperties", false },
              { "properties",
                { { "table_id", { { "type", "string" } } },
                  { "row_id", { { "type", "string" } } },
                  { "column_id", { { "type", "string" } } },
                  { "value", valueSchema } } },
              { "required",
                nlohmann::json::array( { "row_id", "column_id", "value" } ) } };

    nlohmann::json operationSchema =
            { { "type", "object" },
              { "additionalProperties", false },
              { "properties",
                { { "op",
                    { { "type", "string" },
                      { "enum",
                        nlohmann::json::array(
                                { "set_cell", "fill_row", "fill_column",
                                  "fill_range", "set_field",
                                  "set_property" } ) },
                      { "description",
                        "Typed SurfacePatch operation. fill_row/fill_column/"
                        "fill_range lower to cell writes; set_property lowers "
                        "to a field write." } } },
                  { "table_id", { { "type", "string" } } },
                  { "row_id", { { "type", "string" } } },
                  { "column_id", { { "type", "string" } } },
                  { "field_id", { { "type", "string" } } },
                  { "property_id", { { "type", "string" } } },
                  { "value", valueSchema },
                  { "values",
                    { { "type", "object" },
                      { "description",
                        "fill_row maps column_id to value; fill_column maps "
                        "row_id to value." },
                      { "additionalProperties", true } } },
                  { "cells",
                    { { "type", "array" },
                      { "description",
                        "fill_range cell writes with row_id, column_id, and value." },
                      { "items", rangeCellSchema },
                      { "minItems", 1 } } } } },
              { "required", nlohmann::json::array( { "op" } ) } };

    return { { "type", "object" },
             { "additionalProperties", true },
             { "properties",
               { { "kind",
                   { { "type", "string" },
                     { "enum", nlohmann::json::array( { "SurfacePatch" } ) } } },
                 { "operations",
                   { { "type", "array" },
                     { "description",
                       "Ordered typed SurfacePatch operations to apply." },
                     { "items", operationSchema },
                     { "minItems", 1 } } },
                 { "ops",
                   { { "type", "array" },
                     { "description",
                       "Alias for operations; use operations for new calls." },
                     { "items", operationSchema },
                     { "minItems", 1 } } },
                 { "changes",
                   { { "type", "array" },
                     { "description",
                       "Alias for operations; use operations for new calls." },
                     { "items", operationSchema },
                     { "minItems", 1 } } } } },
             { "required", nlohmann::json::array( { "operations" } ) } };
}


nlohmann::json catalogBoxSchema( const char* aDescription )
{
    return { { "description", aDescription },
             { "anyOf",
               nlohmann::json::array(
                       { { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "x", { { "type", "integer" } } },
                               { "y", { { "type", "integer" } } },
                               { "width",
                                 { { "type", "integer" }, { "minimum", 1 } } },
                               { "height",
                                 { { "type", "integer" }, { "minimum", 1 } } } } },
                           { "required",
                             nlohmann::json::array(
                                     { "x", "y", "width", "height" } ) } },
                         { { "type", "object" },
                           { "additionalProperties", false },
                           { "properties",
                             { { "min",
                                 catalogPointSchema( "Minimum box corner." ) },
                               { "max",
                                 catalogPointSchema( "Maximum box corner." ) } } },
                           { "required",
                             nlohmann::json::array( { "min", "max" } ) } } } ) } };
}


nlohmann::json catalogOperationScopeSchema( const char* aDescription )
{
    return { { "type", "string" },
             { "description", aDescription },
             { "enum",
               nlohmann::json::array(
                       { "session", "affected_area", "selection", "region" } ) } };
}


nlohmann::json catalogQueryItemsFilterSchema()
{
    return { { "type", "object" },
             { "description",
               "Optional current-board item filter. KiSurf refreshes current-board "
               "items into the session first unless session_only is true." },
             { "additionalProperties", false },
             { "properties",
               { { "type",
                   { { "type", "string" },
                     { "description",
                       "Item type or common alias. Examples: tracks, vias, "
                       "routing, footprints, components, pads, zones, shapes." } } },
                 { "net", { { "type", "string" } } },
                   { "layer", { { "type", "string" } } },
                   { "alias", { { "type", "string" } } },
                 { "selection", { { "type", "boolean" } } },
                   { "max_items",
                     { { "type", "integer" },
                       { "minimum", 1 },
                       { "maximum", 1000 },
                       { "description",
                         "Maximum number of matching items to return. Current-board "
                         "queries are bounded by default." } } },
                   { "offset",
                     { { "type", "integer" },
                       { "minimum", 0 },
                       { "description",
                         "Zero-based offset into the matching item list. Use with "
                         "max_items to page bounded large-board observation results." } } },
                   { "session_only",
                     { { "type", "boolean" },
                       { "description",
                         "When true, query only existing session items instead of "
                         "refreshing the current board." } } },
                   { "live_board",
                     { { "type", "boolean" },
                       { "description",
                         "Compatibility alias; current-board refresh is already "
                         "the default unless session_only is true." } } },
                   { "bbox",
                    catalogBoxSchema(
                            "Bounding box intersection filter in internal coordinates." ) },
                  { "handle", catalogQueryHandleFilterSchema() } } } };
}


nlohmann::json catalogValidationHandleArraySchema( const char* aDescription )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", catalogQueryHandleFilterSchema() },
             { "minItems", 1 } };
}


nlohmann::json catalogRenderPreviewArgumentsSchema()
{
    return { { "type", "object" },
             { "additionalProperties", false },
             { "properties",
               { { "region",
                   catalogBoxSchema(
                           "Optional board-space region to render around the shadow board preview." ) },
                 { "layer_mask",
                   catalogStringArraySchema( "Optional layer names to include." ) },
                 { "mode",
                   { { "type", "string" },
                     { "enum",
                       nlohmann::json::array(
                               { "native", "visual", "semantic", "diff" } ) },
                     { "description", "Preview render mode." } } },
                 { "view_mode",
                   { { "type", "string" },
                     { "description",
                       "Optional visual review mode or viewport profile requested by the model." } } } } } };
}


nlohmann::json catalogValidationArgumentsSchema()
{
    return { { "type", "object" },
             { "additionalProperties", false },
             { "properties",
               { { "scope",
                   catalogOperationScopeSchema(
                           "Validation scope requested for the session attempt." ) },
                 { "level",
                   { { "type", "string" },
                     { "enum",
                       nlohmann::json::array(
                               { "geometry", "drc_lite", "full_drc" } ) },
                     { "description", "Validation depth." } } },
                 { "region",
                   catalogBoxSchema(
                           "Optional board-space validation region in internal coordinates." ) },
                 { "handles",
                   catalogValidationHandleArraySchema(
                           "Optional session handles to validate." ) },
                 { "gate",
                   { { "type", "string" },
                     { "enum",
                       nlohmann::json::array( { "preview", "accept" } ) },
                     { "description",
                       "Optional runtime gate requesting stricter validation facts." } } } } } };
}


[[maybe_unused]]
nlohmann::json catalogGeometryPatchSchema()
{
    nlohmann::json schema = { { "type", "object" },
                              { "additionalProperties", true },
                              { "description",
                                "Partial shape geometry patch. Segment/rectangle use "
                                "start/end; circle uses center/radius; arc uses "
                                "start/mid/end; polygon uses points." } };

    schema["properties"] = {
        { "start", catalogPointSchema( "Patched start point." ) },
        { "end", catalogPointSchema( "Patched end point." ) },
        { "center", catalogPointSchema( "Patched circle center." ) },
        { "mid", catalogPointSchema( "Patched arc midpoint." ) },
        { "radius", { { "type", "integer" }, { "minimum", 1 } } },
        { "points",
          catalogPointArraySchema(
                  "Patched polygon outline points using internal coordinates.", 3 ) }
    };

    return schema;
}


[[maybe_unused]]
nlohmann::json catalogZoneOutlineSchema()
{
    nlohmann::json schema = { { "type", "object" },
                              { "additionalProperties", true },
                              { "description",
                                "Zone outline geometry. Use points for the ordered "
                                "polygon outline in internal coordinates." } };

    schema["properties"] = {
        { "points",
          catalogPointArraySchema(
                  "Zone polygon outline points using internal coordinates.", 3 ) }
    };

    return schema;
}


[[maybe_unused]]
nlohmann::json catalogTypedPropertiesSchema()
{
    nlohmann::json schema = {
        { "type", "object" },
        { "additionalProperties", true },
        { "description",
          "Typed property patch for existing PCB items. Supported fields are "
          "applied according to the target item type." }
    };

    schema["properties"] = {
        { "diameter", { { "type", "integer" }, { "minimum", 1 } } },
        { "drill", { { "type", "integer" }, { "minimum", 1 } } },
        { "width", { { "type", "integer" }, { "minimum", 0 } } },
        { "fill", { { "type", "boolean" } } },
        { "clearance", { { "type", "integer" }, { "minimum", 0 } } },
        { "priority", { { "type", "integer" }, { "minimum", 0 } } },
        { "fill_mode",
          { { "type", "string" },
            { "enum",
              nlohmann::json::array( { "solid", "hatch_pattern",
                                        "copper_thieving" } ) } } },
        { "reference", { { "type", "string" } } },
        { "value", { { "type", "string" } } },
        { "side", { { "type", "string" } } },
        { "orientation_degrees", { { "type", "number" } } }
    };

    return schema;
}


nlohmann::json sessionAtomicOperationContractsJson()
{
    return KISURF_AI_SCRIPT_TOOL_CONTRACT::OperationContractsJson();
}


nlohmann::json sessionToolDescriptor( const char* aName, const char* aLayer,
                                      const char* aRole, const char* aSideEffect )
{
    return { { "name", aName },
             { "layer", aLayer },
             { "role", aRole },
             { "side_effect", aSideEffect },
             { "can_publish", false },
             { "direct_publish", false },
             { "raw_board_access", false } };
}


nlohmann::json sessionToolCatalogJson()
{
    nlohmann::json tools = nlohmann::json::array(
            { sessionToolDescriptor( "kisurf_open_session", "session_control",
                                     "session_lifecycle", "session_control" ),
              sessionToolDescriptor( "kisurf_close_session", "session_control",
                                     "session_lifecycle", "session_control" ),
              sessionToolDescriptor( "kisurf_begin_step", "session_control",
                                     "step_lifecycle", "session_control" ),
              sessionToolDescriptor( "kisurf_end_step", "session_control",
                                     "step_lifecycle", "read_only" ),
              sessionToolDescriptor( "kisurf_checkpoint", "session_control",
                                     "checkpoint", "session_control" ),
              sessionToolDescriptor( "kisurf_rollback_to", "session_control",
                                     "checkpoint_rollback", "shadow_mutation" ),
              sessionToolDescriptor( "kisurf_cancel_session", "session_control",
                                     "session_lifecycle", "session_control" ),
              sessionToolDescriptor( "kisurf_reject_session", "session_control",
                                     "session_lifecycle", "session_control" ),
              sessionToolDescriptor( "kisurf_accept_session", "runtime_gate",
                                     "accept_gate", "live_commit" ),
              sessionToolDescriptor( "kisurf_observe_step", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_board_summary", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_items", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_item", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_unplaced_footprints", "atomic",
                                     "placement_inventory", "read_only" ),
              sessionToolDescriptor( "kisurf_query_selection", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_nets", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_layers", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_design_rules", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_viewport", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_query_activity_timeline", "atomic",
                                     "observation", "read_only" ),
              sessionToolDescriptor( "kisurf_render_preview", "atomic",
                                     "render", "render" ),
              sessionToolDescriptor( "kisurf_run_validation", "atomic",
                                     "validation", "validate" ),
              sessionToolDescriptor( "kisurf_run_atomic_operation", "atomic",
                                     "typed_atomic_operation", "shadow_mutation" ),
              sessionToolDescriptor( "kisurf_run_cell", "script",
                                     "python_cell_batch_composition",
                                     "shadow_mutation" ) } );

    for( nlohmann::json& tool : tools )
    {
        if( !tool.is_object() )
            continue;

        const std::string name = tool.value( "name", std::string() );

        if( name == "kisurf_run_atomic_operation" )
        {
            tool["requires_journal"] = true;
            tool["supported_kinds"] = sessionAtomicOperationSetJson();
            tool["operation_contracts"] = sessionAtomicOperationContractsJson();
            tool["coordinate_contract"] = catalogCoordinateContractJson();
            tool["cannot_publish"] = true;
        }
        else if( name == "kisurf_run_cell" )
        {
            tool["requires_journal"] = true;
            tool["lowers_to_atomic_ops"] = sessionAtomicOperationSetJson();
            tool["execution_runtime"] = "python_subprocess_session_sdk";
            tool["cannot_publish"] = true;
            tool["script_budget"] = {
                { "default_max_operation_count", DEFAULT_SCRIPT_OPERATION_LIMIT },
                { "enforcement", "reject_and_rollback_before_apply" }
            };
            tool["python_sdk_helpers"] = nlohmann::json::array(
                    { "apply_surface_patch_ops",
                      "surface_fill_row_op",
                      "surface_fill_column_op",
                      "surface_fill_range_op",
                      "surface_set_property_op",
                      "point_relative_to",
                      "point_between",
                      "create_parallel_track_segment" } );
            tool["python_sdk_contract"] =
                    pythonSdkContractJson( "session_shadow_board" );
            tool["script_runtime_contract"] =
                    scriptRuntimeContractJson( "session_shadow_board" );
        }
        else if( name == "kisurf_query_items" )
        {
            tool["filter_contract"] = catalogQueryItemsFilterSchema();
        }
        else if( name == "kisurf_query_item" )
        {
            tool["handle_contract"] = catalogQueryHandleFilterSchema();
        }
        else if( name == "kisurf_query_unplaced_footprints" )
        {
            tool["task"] = "placement_inventory";
        }
        else if( name == "kisurf_render_preview" )
        {
            tool["argument_contract"] = catalogRenderPreviewArgumentsSchema();
        }
        else if( name == "kisurf_run_validation" )
        {
            tool["argument_contract"] = catalogValidationArgumentsSchema();
        }
        else if( name == "kisurf_accept_session" )
        {
            tool["requires_accept_gate"] = true;
            tool["requires_exact_journal_replay"] = true;
        }
    }

    return tools;
}


void replaceAll( std::string& aText, const std::string& aNeedle,
                 const std::string& aReplacement )
{
    if( aNeedle.empty() )
        return;

    size_t pos = 0;

    while( ( pos = aText.find( aNeedle, pos ) ) != std::string::npos )
    {
        aText.replace( pos, aNeedle.length(), aReplacement );
        pos += aReplacement.length();
    }
}


void sanitizeChatLiveJson( nlohmann::json& aValue )
{
    if( aValue.is_object() )
    {
        for( const char* key :
             { "uses_shadow_board",
               "model_visible_session_control",
               "session",
               "session_only",
               "session_id",
               "live_board",
               "step_id",
               "observation",
               "journaled",
               "requires_journal",
               "requires_exact_journal_replay",
               "journal_policy",
               "session_journal",
               "attempt_session_journal" } )
        {
            aValue.erase( key );
        }

        for( auto it = aValue.begin(); it != aValue.end(); ++it )
            sanitizeChatLiveJson( it.value() );

        return;
    }

    if( aValue.is_array() )
    {
        for( auto it = aValue.begin(); it != aValue.end(); )
        {
            if( it->is_string() && it->get<std::string>() == "session" )
                it = aValue.erase( it );
            else
            {
                sanitizeChatLiveJson( *it );
                ++it;
            }
        }

        return;
    }

    if( !aValue.is_string() )
        return;

    std::string text = aValue.get<std::string>();
    replaceAll( text, " unless session_only is true", "" );
    replaceAll( text, " unless session_only is true.", "." );
    replaceAll( text, "session_only", "current board only" );
    replaceAll( text, "Session handle", "Current-board handle" );
    replaceAll( text, "session handle", "current-board handle" );
    replaceAll( text, "session-local", "current-board" );
    replaceAll( text, "Direct live", "Current-board direct" );
    replaceAll( text, "direct-live", "current-board" );
    replaceAll( text, "live session handle", "current-board handle" );
    replaceAll( text, "session journal", "operation log" );
    replaceAll( text, "current live board", "current board" );
    replaceAll( text, "current-live-board", "current-board" );
    replaceAll( text, "Live-board", "Current-board" );
    replaceAll( text, "live-board", "current-board" );
    replaceAll( text, "live board", "current board" );
    replaceAll( text, "shadow-board", "current-board" );
    replaceAll( text, "shadow board", "current board" );
    aValue = text;
}


nlohmann::json chatDirectToolCatalogJson()
{
    nlohmann::json tools = nlohmann::json::array();

    for( nlohmann::json tool : sessionToolCatalogJson() )
    {
        if( !tool.is_object() )
            continue;

        const wxString name = wxString::FromUTF8(
                tool.value( "name", std::string() ).c_str() );

        if( !isChatDirectTool( name ) )
            continue;

        tool["mode"] = "chat_direct";
        tool["requires_accept_gate"] = false;
        tool.erase( "cannot_publish" );
        tool.erase( "can_publish" );
        tool.erase( "direct_publish" );

        if( name == wxS( "kisurf_run_atomic_operation" ) )
        {
            tool["side_effect"] = "live_mutation";
            tool["mutation_target"] = "current_board";
            tool["undo_policy"] = "normal_board_undo";
            tool["requires_journal"] = false;
        }
        else if( name == wxS( "kisurf_run_cell" ) )
        {
            tool["side_effect"] = "live_mutation";
            tool["mutation_target"] = "current_board";
            tool["undo_policy"] = "normal_board_undo";
            tool["requires_journal"] = false;
            tool["execution_runtime"] = "python_subprocess_live_board_sdk";
        }
        else if( name.StartsWith( wxS( "kisurf_query_" ) ) )
        {
            tool["side_effect"] = "read_only";
            tool["observation_target"] = "current_board";
        }

        sanitizeChatLiveJson( tool );

        if( name == wxS( "kisurf_run_cell" ) )
        {
            tool["python_sdk_contract"] = pythonSdkContractJson( "current_board" );
            tool["script_runtime_contract"] =
                    scriptRuntimeContractJson( "current_board" );
        }

        tools.push_back( std::move( tool ) );
    }

    return tools;
}


AI_TOOL_INVOCATION_RESULT makeResult( const AI_PROVIDER_REQUEST& aRequest,
                                      const AI_TOOL_CALL_RECORD& aToolCall )
{
    AI_TOOL_INVOCATION_RESULT result;
    result.m_RequestId = aRequest.m_RequestId;
    result.m_ToolCallId = aToolCall.m_ToolCallId;
    result.m_ActionName = aToolCall.m_ToolName;
    return result;
}


AI_TOOL_EFFECT_CLASS resultEffectClass( const AI_TOOL_INVOCATION_RESULT& aResult,
                                        const nlohmann::json& aPayload )
{
    const wxString& name = aResult.m_ActionName;

    if( name.StartsWith( wxS( "kisurf_query_" ) )
        || name == wxS( "kisurf_observe_step" )
        || name == wxS( "kisurf_run_validation" ) )
    {
        return AI_TOOL_EFFECT_CLASS::ReadOnly;
    }

    if( name == wxS( "kisurf_accept_session" ) )
        return AI_TOOL_EFFECT_CLASS::RuntimeOnlyPromotion;

    if( name == wxS( "kisurf_run_cell" )
        || name == wxS( "kisurf_run_atomic_operation" ) )
    {
        const std::string mode = aPayload.value( "mode", std::string() );

        if( mode == "chat_direct" )
            return AI_TOOL_EFFECT_CLASS::LiveMutation;

        return AI_TOOL_EFFECT_CLASS::HiddenMutation;
    }

    if( name == wxS( "kisurf_open_session" )
        || name == wxS( "kisurf_close_session" )
        || name == wxS( "kisurf_begin_step" )
        || name == wxS( "kisurf_end_step" )
        || name == wxS( "kisurf_checkpoint" )
        || name == wxS( "kisurf_rollback_to" )
        || name == wxS( "kisurf_cancel_session" )
        || name == wxS( "kisurf_reject_session" )
        || name == wxS( "kisurf_render_preview" ) )
    {
        return AI_TOOL_EFFECT_CLASS::HiddenMutation;
    }

    return AI_TOOL_EFFECT_CLASS::ReadOnly;
}


wxString resultJson( const AI_TOOL_INVOCATION_RESULT& aResult,
                     nlohmann::json aPayload )
{
    const bool ok = aResult.m_Allowed && aResult.m_ErrorCode.IsEmpty();
    wxString status;

    if( aPayload.contains( "status" ) && aPayload["status"].is_string() )
    {
        status = wxString::FromUTF8(
                aPayload["status"].get<std::string>().c_str() );
    }

    if( status.IsEmpty() )
        status = ok ? wxString( wxS( "success" ) )
                    : wxString( wxS( "failed" ) );

    const AI_TOOL_EFFECT_CLASS effectClass =
            resultEffectClass( aResult, aPayload );

    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aResult.m_ActionName;
    envelope.m_Ok = ok;
    envelope.m_Status = status;
    envelope.m_EffectClass = effectClass;
    envelope.m_ErrorCode = aResult.m_ErrorCode;
    envelope.m_Message = aResult.m_Message;
    envelope.m_PayloadJson = fromJson( aPayload );
    envelope.m_StateChanged =
            aResult.m_Executed && effectClass != AI_TOOL_EFFECT_CLASS::ReadOnly;
    envelope.m_BoardChanged =
            effectClass == AI_TOOL_EFFECT_CLASS::LiveMutation
            && envelope.m_StateChanged;
    return envelope.ToJsonString();
}


nlohmann::json expectedSessionArgumentsJson( const wxString& aToolName )
{
    if( aToolName == wxS( "kisurf_run_cell" ) )
    {
        return { { "type", "object" },
                 { "required", nlohmann::json::array( { "cell_text" } ) },
                 { "$defs",
                   { { "script_runtime_contract",
                       scriptRuntimeContractJson( "current_board" ) },
                     { "python_sdk_contract",
                       pythonSdkContractJson( "current_board" ) } } },
                 { "properties",
                   { { "cell_text",
                       { { "type", "string" },
                         { "description",
                            "Python code executed by the KiSurf script runtime. "
                            "The script entry object is session; call methods such "
                            "as session.create_via(...), "
                            "session.create_track_segment(...), "
                            "session.move_items(...), "
                            "session.delete_items(...), "
                            "session.query_items(...), and "
                            "session.query_board_summary(). When Python needs "
                            "current-board facts in the same tool call, pass "
                            "queries[] so the runtime prefetches those facts "
                            "before worker execution. Without queries[] or "
                            "preloaded_facts, "
                            "a script query helper emits a query operation; with "
                            "preloaded_facts from a prior observation tool result, "
                            "the helper can synchronously return matching facts for "
                            "Python loops, sorting, and batch planning." } } },
                     { "queries",
                       { { "type", "array" },
                         { "description",
                           "Optional same-call current-board query prefetches. "
                           "Use this when cell_text needs session.query_items(...) "
                           "or session.query_board_summary() results for Python "
                           "loops, sorting, or batch planning. Results are injected "
                           "into the Python capability facade as preloaded facts." },
                         { "items",
                           { { "type", "object" },
                             { "required",
                               nlohmann::json::array( { "kind" } ) },
                             { "properties",
                               { { "kind",
                                   { { "type", "string" },
                                     { "enum",
                                       nlohmann::json::array(
                                               { "query.items",
                                                 "query.item",
                                                 "query.board_summary",
                                                 "query.nets" } ) } } },
                                 { "filter",
                                   { { "type", "object" },
                                     { "additionalProperties", true },
                                     { "description",
                                       "Filter for query.items/query.item, such "
                                       "as {\"type\":\"footprint\"}." } } } } } } } } },
                     { "preloaded_facts",
                       { { "type", "object" },
                         { "description",
                           "Optional facts copied from prior observation tool results. "
                           "Use {\"queries\":[{\"kind\":\"query.items\","
                           "\"filter\":{...},\"result\":{...}}]} to let "
                           "session.query_items(...) synchronously return data inside "
                           "this cell. This does not grant raw board access." },
                         { "additionalProperties", true } } },
                     { "cell_id", { { "type", "string" } } },
                     { "max_operation_count",
                       { { "type", "integer" }, { "minimum", 1 },
                         { "maximum", DEFAULT_SCRIPT_OPERATION_LIMIT } } } } } };
    }

    if( aToolName == wxS( "kisurf_run_atomic_operation" ) )
    {
        return { { "type", "object" },
                 { "required", nlohmann::json::array( { "kind", "arguments" } ) },
                 { "$defs",
                   { { "operation_contracts",
                       sessionAtomicOperationContractsJson() } } },
                 { "properties",
                   { { "kind",
                       { { "type", "string" },
                         { "enum", sessionAtomicOperationSetJson() } } },
                     { "arguments", { { "type", "object" } } } } } };
    }

    if( aToolName == wxS( "kisurf_render_preview" ) )
        return catalogRenderPreviewArgumentsSchema();

    if( aToolName == wxS( "kisurf_run_validation" ) )
        return catalogValidationArgumentsSchema();

    return { { "type", "object" } };
}


AI_TOOL_INVOCATION_RESULT deniedResult( const AI_PROVIDER_REQUEST& aRequest,
                                        const AI_TOOL_CALL_RECORD& aToolCall,
                                        const wxString& aErrorCode,
                                        const wxString& aMessage )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aErrorCode;
    result.m_Message = aMessage;
    result.m_ResultJson =
            resultJson( result,
                        { { "status", "denied" },
                          { "valid_tools", sessionToolNamesJson() },
                          { "expected_arguments",
                            expectedSessionArgumentsJson( aToolCall.m_ToolName ) },
                          { "valid_operations", sessionAtomicOperationSetJson() } } );
    return result;
}


AI_TOOL_INVOCATION_RESULT deniedChatDirectResult(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        const wxString& aErrorCode,
        const wxString& aMessage )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aErrorCode;
    result.m_Message = aMessage;
    nlohmann::json payload = {
        { "status", toUtf8String( aErrorCode ) },
        { "mode", "chat_direct" },
        { "valid_tools", chatDirectToolNamesJson() },
        { "expected_arguments", expectedSessionArgumentsJson( aToolCall.m_ToolName ) },
        { "valid_operations", sessionAtomicOperationSetJson() }
    };
    sanitizeChatLiveJson( payload );
    result.m_ResultJson = resultJson( result, std::move( payload ) );
    return result;
}


AI_TOOL_INVOCATION_RESULT deniedChatDirectResult(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        const wxString& aErrorCode,
        const wxString& aMessage,
        nlohmann::json aPayload )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aErrorCode;
    result.m_Message = aMessage;

    if( !aPayload.contains( "status" ) )
        aPayload["status"] = toUtf8String( aErrorCode );

    aPayload["mode"] = "chat_direct";

    aPayload["valid_tools"] = chatDirectToolNamesJson();
    aPayload["expected_arguments"] =
            expectedSessionArgumentsJson( aToolCall.m_ToolName );
    aPayload["valid_operations"] = sessionAtomicOperationSetJson();
    sanitizeChatLiveJson( aPayload );

    result.m_ResultJson = resultJson( result, std::move( aPayload ) );
    return result;
}


AI_TOOL_INVOCATION_RESULT deniedResult( const AI_PROVIDER_REQUEST& aRequest,
                                        const AI_TOOL_CALL_RECORD& aToolCall,
                                        const wxString& aErrorCode,
                                        const wxString& aMessage,
                                        nlohmann::json aPayload )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = false;
    result.m_Executed = false;
    result.m_ErrorCode = aErrorCode;
    result.m_Message = aMessage;

    if( !aPayload.contains( "status" ) )
        aPayload["status"] = "denied";

    aPayload["valid_tools"] = sessionToolNamesJson();
    aPayload["expected_arguments"] =
            expectedSessionArgumentsJson( aToolCall.m_ToolName );
    aPayload["valid_operations"] = sessionAtomicOperationSetJson();

    result.m_ResultJson = resultJson( result, std::move( aPayload ) );
    return result;
}


AI_TOOL_INVOCATION_RESULT allowedResult( const AI_PROVIDER_REQUEST& aRequest,
                                         const AI_TOOL_CALL_RECORD& aToolCall,
                                         bool aExecuted, const wxString& aMessage,
                                         nlohmann::json aPayload )
{
    AI_TOOL_INVOCATION_RESULT result = makeResult( aRequest, aToolCall );
    result.m_Allowed = true;
    result.m_Executed = aExecuted;
    result.m_Message = aMessage;
    result.m_ResultJson = resultJson( result, std::move( aPayload ) );
    return result;
}


bool jsonIntegerToUint64( const nlohmann::json& aValue, uint64_t& aOut )
{
    if( !aValue.is_number_unsigned() && !aValue.is_number_integer() )
        return false;

    const int64_t value = aValue.get<int64_t>();

    if( value <= 0 )
        return false;

    aOut = static_cast<uint64_t>( value );
    return true;
}


bool getRequiredUint64( const nlohmann::json& aArguments, const char* aName,
                        uint64_t& aOut, wxString& aError )
{
    if( !aArguments.contains( aName ) || !jsonIntegerToUint64( aArguments[aName], aOut ) )
    {
        aError = wxString::Format( wxS( "%s must be a positive integer." ),
                                   wxString::FromUTF8( aName ) );
        return false;
    }

    return true;
}


bool queryItemLimitFromFilter( const nlohmann::json& aFilter,
                               uint64_t& aLimit, wxString& aError )
{
    aLimit = DEFAULT_QUERY_ITEM_LIMIT;

    if( !aFilter.is_object() || !aFilter.contains( "max_items" ) )
        return true;

    if( !jsonIntegerToUint64( aFilter["max_items"], aLimit ) )
    {
        aError = wxS( "max_items must be a positive integer." );
        return false;
    }

    if( aLimit > MAX_QUERY_ITEM_LIMIT )
        aLimit = MAX_QUERY_ITEM_LIMIT;

    return true;
}


bool queryItemOffsetFromFilter( const nlohmann::json& aFilter,
                                uint64_t& aOffset, wxString& aError )
{
    aOffset = 0;

    if( !aFilter.is_object() || !aFilter.contains( "offset" ) )
        return true;

    const nlohmann::json& value = aFilter["offset"];

    if( !value.is_number_unsigned() && !value.is_number_integer() )
    {
        aError = wxS( "offset must be a non-negative integer." );
        return false;
    }

    const int64_t offset = value.get<int64_t>();

    if( offset < 0 )
    {
        aError = wxS( "offset must be a non-negative integer." );
        return false;
    }

    aOffset = static_cast<uint64_t>( offset );
    return true;
}


bool resolveCheckpointReference( const AI_EXECUTION_SESSION& aSession,
                                 const nlohmann::json& aArguments,
                                 uint64_t& aCheckpointId,
                                 wxString& aCheckpointName,
                                 wxString& aError )
{
    aCheckpointId = 0;
    aCheckpointName.clear();

    if( aArguments.contains( "checkpoint_id" )
        && getRequiredUint64( aArguments, "checkpoint_id", aCheckpointId, aError ) )
    {
        return true;
    }

    if( aArguments.contains( "checkpoint_id" ) )
        return false;

    if( !aArguments.contains( "checkpoint_name" )
        || !aArguments["checkpoint_name"].is_string() )
    {
        aError = wxS( "checkpoint_id or checkpoint_name is required." );
        return false;
    }

    aCheckpointName = wxString::FromUTF8(
            aArguments["checkpoint_name"].get_ref<const std::string&>().c_str() );

    if( aCheckpointName.IsEmpty() )
    {
        aError = wxS( "checkpoint_name must be a non-empty string." );
        return false;
    }

    const std::vector<AI_SESSION_CHECKPOINT>& checkpoints = aSession.Checkpoints();

    for( auto it = checkpoints.rbegin(); it != checkpoints.rend(); ++it )
    {
        if( it->m_Name == aCheckpointName )
        {
            aCheckpointId = it->m_Id;
            return true;
        }
    }

    aError = wxS( "checkpoint_name is not valid for this session." );
    return false;
}


wxString optionalString( const nlohmann::json& aArguments, const char* aName )
{
    if( aArguments.contains( aName ) && aArguments[aName].is_string() )
        return wxString::FromUTF8( aArguments[aName].get_ref<const std::string&>().c_str() );

    return wxEmptyString;
}


bool objectHasOnlyFields( const nlohmann::json& aArguments,
                          std::initializer_list<const char*> aAllowedFields,
                          wxString& aError )
{
    if( !aArguments.is_object() )
    {
        aError = wxS( "Tool arguments must be a JSON object." );
        return false;
    }

    for( const auto& [key, value] : aArguments.items() )
    {
        wxUnusedVar( value );

        bool allowed = false;

        for( const char* field : aAllowedFields )
        {
            if( key == field )
            {
                allowed = true;
                break;
            }
        }

        if( !allowed )
        {
            aError = wxString::Format( wxS( "Unsupported argument: %s." ),
                                       wxString::FromUTF8( key.c_str() ) );
            return false;
        }
    }

    return true;
}


bool validateEnumStringField( const nlohmann::json& aArguments, const char* aName,
                              std::initializer_list<const char*> aAllowedValues,
                              wxString& aError )
{
    if( !aArguments.contains( aName ) )
        return true;

    if( !aArguments[aName].is_string() )
    {
        aError = wxString::Format( wxS( "%s must be a string." ),
                                   wxString::FromUTF8( aName ) );
        return false;
    }

    const std::string value = aArguments[aName].get<std::string>();

    for( const char* allowedValue : aAllowedValues )
    {
        if( value == allowedValue )
            return true;
    }

    aError = wxString::Format( wxS( "%s is not supported." ),
                               wxString::FromUTF8( aName ) );
    return false;
}


bool validateStringField( const nlohmann::json& aArguments, const char* aName,
                          wxString& aError )
{
    if( !aArguments.contains( aName ) )
        return true;

    if( aArguments[aName].is_string() )
        return true;

    aError = wxString::Format( wxS( "%s must be a string." ),
                               wxString::FromUTF8( aName ) );
    return false;
}


bool validateStringArrayField( const nlohmann::json& aArguments, const char* aName,
                               wxString& aError )
{
    if( !aArguments.contains( aName ) )
        return true;

    const nlohmann::json& array = aArguments[aName];

    if( !array.is_array() || array.empty() )
    {
        aError = wxString::Format( wxS( "%s must be a non-empty string array." ),
                                   wxString::FromUTF8( aName ) );
        return false;
    }

    for( const nlohmann::json& item : array )
    {
        if( !item.is_string() )
        {
            aError = wxString::Format( wxS( "%s must contain only strings." ),
                                       wxString::FromUTF8( aName ) );
            return false;
        }
    }

    return true;
}


bool jsonIntegerField( const nlohmann::json& aObject, const char* aName )
{
    return aObject.contains( aName ) && aObject[aName].is_number_integer();
}


bool jsonPositiveIntegerField( const nlohmann::json& aObject, const char* aName )
{
    if( !jsonIntegerField( aObject, aName ) )
        return false;

    return aObject[aName].get<int64_t>() > 0;
}


bool validatePointObject( const nlohmann::json& aValue )
{
    wxString ignoredError;
    return aValue.is_object()
           && objectHasOnlyFields( aValue, { "x", "y" }, ignoredError )
           && jsonIntegerField( aValue, "x" )
           && jsonIntegerField( aValue, "y" );
}


bool validateBoxField( const nlohmann::json& aArguments, const char* aName,
                       wxString& aError )
{
    if( !aArguments.contains( aName ) )
        return true;

    const nlohmann::json& box = aArguments[aName];

    if( !box.is_object() )
    {
        aError = wxString::Format( wxS( "%s must be a canonical bbox object." ),
                                   wxString::FromUTF8( aName ) );
        return false;
    }

    wxString ignoredError;
    const bool originSize =
            objectHasOnlyFields( box, { "x", "y", "width", "height" }, ignoredError )
            && jsonIntegerField( box, "x" )
            && jsonIntegerField( box, "y" )
            && jsonPositiveIntegerField( box, "width" )
            && jsonPositiveIntegerField( box, "height" );

    const bool minMax =
            objectHasOnlyFields( box, { "min", "max" }, ignoredError )
            && box.contains( "min" ) && validatePointObject( box["min"] )
            && box.contains( "max" ) && validatePointObject( box["max"] );

    if( originSize || minMax )
        return true;

    aError = wxString::Format( wxS( "%s must use x/y/width/height or min/max." ),
                               wxString::FromUTF8( aName ) );
    return false;
}


bool validateFlexibleHandleRef( const nlohmann::json& aValue )
{
    if( aValue.is_string() )
        return !aValue.get<std::string>().empty();

    uint64_t ignoredHandleId = 0;

    if( jsonIntegerToUint64( aValue, ignoredHandleId ) )
        return true;

    if( !aValue.is_object() )
        return false;

    wxString ignoredError;

    if( !objectHasOnlyFields( aValue,
                              { "session_id", "handle_id", "generation", "alias" },
                              ignoredError ) )
    {
        return false;
    }

    const bool hasHandleId = aValue.contains( "handle_id" )
                             && jsonIntegerToUint64( aValue["handle_id"],
                                                     ignoredHandleId );
    const bool hasAlias = aValue.contains( "alias" ) && aValue["alias"].is_string()
                          && !aValue["alias"].get<std::string>().empty();

    if( !hasHandleId && !hasAlias )
    {
        return false;
    }

    if( aValue.contains( "session_id" ) && hasHandleId
        && !jsonIntegerToUint64( aValue["session_id"], ignoredHandleId ) )
    {
        return false;
    }

    if( aValue.contains( "generation" ) && hasHandleId
        && !jsonIntegerToUint64( aValue["generation"], ignoredHandleId ) )
    {
        return false;
    }

    return !aValue.contains( "alias" ) || hasAlias;
}


bool validateHandleArrayField( const nlohmann::json& aArguments, const char* aName,
                               wxString& aError )
{
    if( !aArguments.contains( aName ) )
        return true;

    const nlohmann::json& handles = aArguments[aName];

    if( !handles.is_array() || handles.empty() )
    {
        aError = wxString::Format( wxS( "%s must be a non-empty handle array." ),
                                   wxString::FromUTF8( aName ) );
        return false;
    }

    for( const nlohmann::json& handle : handles )
    {
        if( !validateFlexibleHandleRef( handle ) )
        {
            aError = wxString::Format( wxS( "%s contains an invalid handle reference." ),
                                       wxString::FromUTF8( aName ) );
            return false;
        }
    }

    return true;
}


bool validateRenderPreviewArguments( const nlohmann::json& aArguments,
                                     wxString& aError )
{
    return objectHasOnlyFields( aArguments,
                                { "region", "layer_mask", "mode", "view_mode" },
                                aError )
           && validateBoxField( aArguments, "region", aError )
           && validateStringArrayField( aArguments, "layer_mask", aError )
           && validateEnumStringField(
                      aArguments, "mode",
                      { "native", "visual", "semantic", "diff" }, aError )
           && validateStringField( aArguments, "view_mode", aError );
}


bool validateRunValidationArguments( const nlohmann::json& aArguments,
                                     wxString& aError )
{
    return objectHasOnlyFields( aArguments,
                                { "scope", "level", "region", "handles", "gate" },
                                aError )
           && validateEnumStringField(
                      aArguments, "scope",
                      { "session", "affected_area", "selection", "region" },
                      aError )
           && validateStringField( aArguments, "level", aError )
           && validateBoxField( aArguments, "region", aError )
           && validateHandleArrayField( aArguments, "handles", aError )
           && validateEnumStringField( aArguments, "gate",
                                       { "preview", "accept" }, aError );
}


std::optional<wxString> findNestedStringByName( const nlohmann::json& aRoot,
                                                const char* aName )
{
    if( !aRoot.is_object() )
        return std::nullopt;

    if( aRoot.contains( aName ) && aRoot[aName].is_string() )
    {
        wxString value =
                wxString::FromUTF8( aRoot[aName].get_ref<const std::string&>().c_str() );

        if( !value.IsEmpty() )
            return value;
    }

    for( const auto& [key, value] : aRoot.items() )
    {
        wxUnusedVar( key );

        if( value.is_object() )
        {
            if( std::optional<wxString> found = findNestedStringByName( value, aName ) )
                return found;
        }
    }

    return std::nullopt;
}


std::optional<wxString> contextProvidedBaseHash( const AI_PROVIDER_REQUEST& aRequest )
{
    nlohmann::json root = nlohmann::json::parse(
            toUtf8String( aRequest.m_ContextSnapshot.AsJsonText( 128, 128, 128, 128,
                                                                 16 ) ),
            nullptr, false );

    if( root.is_discarded() || !root.is_object() )
        return std::nullopt;

    const nlohmann::json& context =
            root.contains( "kisurf_context" ) && root["kisurf_context"].is_object()
                    ? root["kisurf_context"]
                    : root;

    for( const char* field : { "base_hash", "board_hash", "board_content_hash" } )
    {
        if( std::optional<wxString> hash = findNestedStringByName( context, field ) )
            return hash;
    }

    return std::nullopt;
}


wxString contextBaseHash( const AI_PROVIDER_REQUEST& aRequest )
{
    if( std::optional<wxString> provided = contextProvidedBaseHash( aRequest ) )
        return *provided;

    const AI_CONTEXT_VERSION version = effectiveContextVersion( aRequest );

    if( version.IsValid() )
        return version.AsString();

    return wxS( "unversioned-context" );
}


nlohmann::json sessionJson( const AI_EXECUTION_SESSION& aSession )
{
    return { { "session_id", aSession.SessionId() },
             { "board_id", toUtf8String( aSession.BoardId() ) },
             { "base_hash", toUtf8String( aSession.BaseHash() ) },
             { "epoch", aSession.Epoch() },
             { "journal_operation_count", aSession.Journal().Operations().size() },
             { "checkpoint_count", aSession.Checkpoints().size() } };
}


nlohmann::json handleJson( const AI_SESSION_HANDLE& aHandle )
{
    return { { "session_id", aHandle.m_SessionId },
             { "handle_id", aHandle.m_HandleId },
             { "generation", aHandle.m_Generation },
             { "alias", toUtf8String( aHandle.m_Alias ) } };
}


nlohmann::json handlesJson( const std::vector<AI_SESSION_HANDLE>& aHandles )
{
    nlohmann::json handles = nlohmann::json::array();

    for( const AI_SESSION_HANDLE& handle : aHandles )
        handles.push_back( handleJson( handle ) );

    return handles;
}


nlohmann::json warningsJson( const std::vector<wxString>& aWarnings )
{
    nlohmann::json warnings = nlohmann::json::array();

    for( const wxString& warning : aWarnings )
        warnings.push_back( toUtf8String( warning ) );

    return warnings;
}


nlohmann::json pythonEventJson( const AI_PYTHON_EVENT& aEvent )
{
    nlohmann::json payload =
            nlohmann::json::parse( toUtf8String( aEvent.m_PayloadJson ), nullptr, false );

    if( payload.is_discarded() )
        payload = toUtf8String( aEvent.m_PayloadJson );

    return { { "kind", toUtf8String( aEvent.m_Kind ) },
             { "message", toUtf8String( aEvent.m_Message ) },
             { "payload", std::move( payload ) } };
}


bool samePythonEvent( const AI_PYTHON_EVENT& aLeft, const AI_PYTHON_EVENT& aRight )
{
    return aLeft.m_Kind == aRight.m_Kind
           && aLeft.m_Message == aRight.m_Message
           && aLeft.m_PayloadJson == aRight.m_PayloadJson;
}


nlohmann::json pythonEventsJson( const std::vector<AI_PYTHON_EVENT>& aEvents )
{
    nlohmann::json events = nlohmann::json::array();

    for( const AI_PYTHON_EVENT& event : aEvents )
        events.push_back( pythonEventJson( event ) );

    return events;
}


nlohmann::json pythonSdkJson( const AI_PYTHON_CELL_RESULT& aResult )
{
    return { { "name", toUtf8String( aResult.m_SdkName ) },
             { "version", toUtf8String( aResult.m_SdkVersion ) },
             { "protocol", toUtf8String( aResult.m_SdkProtocol ) } };
}


nlohmann::json journalOperationJson( const AI_SESSION_OPERATION_RECORD& aRecord )
{
    nlohmann::json arguments =
            nlohmann::json::parse( toUtf8String( aRecord.m_ArgumentsJson ), nullptr, false );

    if( arguments.is_discarded() || !arguments.is_object() )
        arguments = nlohmann::json::object();

    return {
        { "id", aRecord.m_Id },
        { "step_id", aRecord.m_StepId },
        { "kind", toUtf8String( aRecord.OperationId() ) },
        { "arguments", std::move( arguments ) },
        { "resolved_handles", handlesJson( aRecord.m_ResolvedHandles ) },
        { "created_handles", handlesJson( aRecord.m_CreatedHandles ) },
        { "warnings", warningsJson( aRecord.m_Warnings ) },
        { "before_epoch", aRecord.m_BeforeEpoch },
        { "after_epoch", aRecord.m_AfterEpoch },
        { "mutation", aRecord.IsMutation() }
    };
}


nlohmann::json journalOperationsJson( const AI_EXECUTION_SESSION& aSession )
{
    nlohmann::json operations = nlohmann::json::array();

    for( const AI_SESSION_OPERATION_RECORD& record : aSession.Journal().Operations() )
        operations.push_back( journalOperationJson( record ) );

    return operations;
}


nlohmann::json shadowItemJson( const AI_SHADOW_ITEM& aItem )
{
    nlohmann::json layers = nlohmann::json::array();

    for( const wxString& layer : aItem.m_Layers )
        layers.push_back( toUtf8String( layer ) );

    nlohmann::json metadata = nlohmann::json::object();

    for( const auto& [key, value] : aItem.m_Metadata )
        metadata[toUtf8String( key )] = toUtf8String( value );

    nlohmann::json geometry =
            nlohmann::json::parse( toUtf8String( aItem.m_GeometryJson ), nullptr, false );

    if( geometry.is_discarded() )
        geometry = toUtf8String( aItem.m_GeometryJson );

    nlohmann::json properties =
            nlohmann::json::parse( toUtf8String( aItem.m_PropertiesJson ), nullptr, false );

    if( properties.is_discarded() || !properties.is_object() )
        properties = nlohmann::json::object();

    return { { "handle", handleJson( aItem.m_Handle ) },
             { "type", toUtf8String( aItem.m_Type ) },
             { "alias", toUtf8String( aItem.m_Alias ) },
             { "net", toUtf8String( aItem.m_Net ) },
             { "layer", toUtf8String( aItem.m_Layer ) },
             { "layers", std::move( layers ) },
             { "geometry", std::move( geometry ) },
             { "properties", std::move( properties ) },
             { "metadata", std::move( metadata ) },
             { "created_epoch", aItem.m_CreatedEpoch },
             { "updated_epoch", aItem.m_UpdatedEpoch } };
}


AI_PYTHON_CELL_REQUEST pythonCellRequest( const AI_EXECUTION_SESSION& aSession,
                                          const wxString& aCellText,
                                          const wxString& aCellId,
                                          const nlohmann::json& aPreloadedFacts )
{
    AI_PYTHON_CELL_REQUEST request;
    request.m_SessionId = aSession.SessionId();
    request.m_BoardId = aSession.BoardId();
    request.m_BaseHash = aSession.BaseHash();
    request.m_Epoch = aSession.Epoch();
    request.m_CellText = aCellText;
    request.m_CellId = aCellId;
    request.m_PreloadedFactsJson =
            aPreloadedFacts.is_object() ? fromJson( aPreloadedFacts )
                                        : wxString( wxS( "{}" ) );
    return request;
}


wxString cellCheckpointName( const wxString& aCellId )
{
    return aCellId.IsEmpty() ? wxString( wxS( "before python cell" ) )
                             : wxString::Format( wxS( "before python cell %s" ), aCellId );
}


wxString cellStepLabel( const AI_PYTHON_CELL_RESULT& aWorkerResult,
                        const wxString& aCellId )
{
    if( !aWorkerResult.m_StepLabel.IsEmpty() )
        return aWorkerResult.m_StepLabel;

    return aCellId.IsEmpty() ? wxString( wxS( "python cell" ) )
                             : wxString::Format( wxS( "python cell %s" ), aCellId );
}


bool validatePythonCellResultSessionContext( const AI_PYTHON_CELL_REQUEST& aRequest,
                                             const AI_PYTHON_CELL_RESULT& aResult,
                                             wxString& aErrorCode,
                                             wxString& aMessage )
{
    if( !aResult.m_Ok && aResult.m_Operations.empty() && !aResult.m_HasSessionContext )
        return true;

    if( !aResult.m_HasSessionContext )
    {
        aErrorCode = wxS( "missing_python_session_context" );
        aMessage = wxS( "Python worker result did not include session context." );
        return false;
    }

    if( aResult.m_SessionId != aRequest.m_SessionId )
    {
        aErrorCode = wxS( "stale_python_cell_result" );
        aMessage = wxString::Format(
                wxS( "Python worker returned session %llu for active session %llu." ),
                static_cast<unsigned long long>( aResult.m_SessionId ),
                static_cast<unsigned long long>( aRequest.m_SessionId ) );
        return false;
    }

    if( aResult.m_BoardId != aRequest.m_BoardId )
    {
        aErrorCode = wxS( "stale_python_cell_result" );
        aMessage = wxS( "Python worker returned a result for a different board." );
        return false;
    }

    if( aResult.m_BaseHash != aRequest.m_BaseHash )
    {
        aErrorCode = wxS( "stale_python_cell_result" );
        aMessage = wxS( "Python worker returned a result for a stale base hash." );
        return false;
    }

    if( aResult.m_Epoch != aRequest.m_Epoch )
    {
        aErrorCode = wxS( "stale_python_cell_result" );
        aMessage = wxString::Format(
                wxS( "Python worker returned epoch %llu for requested epoch %llu." ),
                static_cast<unsigned long long>( aResult.m_Epoch ),
                static_cast<unsigned long long>( aRequest.m_Epoch ) );
        return false;
    }

    return true;
}


nlohmann::json operationIdsJson( const std::vector<uint64_t>& aIds )
{
    nlohmann::json ids = nlohmann::json::array();

    for( uint64_t id : aIds )
        ids.push_back( id );

    return ids;
}


nlohmann::json parseObjectJson( const wxString& aText )
{
    nlohmann::json parsed = nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( parsed.is_discarded() || !parsed.is_object() )
        return nlohmann::json::object();

    return parsed;
}


bool parsePythonOperationArguments( const wxString& aText, nlohmann::json& aArguments,
                                    wxString& aMessage )
{
    const std::string text = toUtf8String( aText );
    nlohmann::json parsed =
            text.empty() ? nlohmann::json::object()
                         : nlohmann::json::parse( text, nullptr, false );

    if( parsed.is_discarded() )
    {
        aMessage = wxS( "Python operation arguments must be valid JSON." );
        return false;
    }

    if( !parsed.is_object() )
    {
        aMessage = wxS( "Python operation arguments must be a JSON object." );
        return false;
    }

    aArguments = std::move( parsed );
    return true;
}


bool forbiddenSessionRuntimeCapabilityKey( const std::string& aKey )
{
    return aKey == "direct_publish"
           || aKey == "publish"
           || aKey == "publish_preview"
           || aKey == "publish.preview"
           || aKey == "raw_board_access"
           || aKey == "raw_board"
           || aKey == "raw_board_pointer"
           || aKey == "board_pointer";
}


std::string sessionJsonPathChild( const std::string& aParent,
                                  const std::string& aChild )
{
    if( aParent.empty() )
        return aChild;

    return aParent + "." + aChild;
}


std::string sessionJsonPathIndex( const std::string& aParent, size_t aIndex )
{
    return aParent + "[" + std::to_string( aIndex ) + "]";
}


bool findForbiddenSessionRuntimeCapability( const nlohmann::json& aValue,
                                            std::string aPath,
                                            std::string& aForbiddenPath )
{
    if( aValue.is_object() )
    {
        for( const auto& [key, value] : aValue.items() )
        {
            const std::string childPath = sessionJsonPathChild( aPath, key );

            if( forbiddenSessionRuntimeCapabilityKey( key ) )
            {
                aForbiddenPath = childPath;
                return true;
            }

            if( findForbiddenSessionRuntimeCapability( value, childPath,
                                                       aForbiddenPath ) )
            {
                return true;
            }
        }
    }
    else if( aValue.is_array() )
    {
        for( size_t i = 0; i < aValue.size(); ++i )
        {
            if( findForbiddenSessionRuntimeCapability(
                        aValue[i], sessionJsonPathIndex( aPath, i ),
                        aForbiddenPath ) )
            {
                return true;
            }
        }
    }

    return false;
}


nlohmann::json contextPayloadJson( const AI_PROVIDER_REQUEST& aRequest )
{
    nlohmann::json root = parseObjectJson(
            aRequest.m_ContextSnapshot.AsJsonText( 128, 128, 128, 128, 16 ) );

    if( root.contains( "kisurf_context" ) && root["kisurf_context"].is_object() )
        return root["kisurf_context"];

    return nlohmann::json::object();
}


nlohmann::json selectionRevisionJson( const AI_EXECUTION_SESSION& aSession,
                                      const AI_PROVIDER_REQUEST& aRequest )
{
    const AI_CONTEXT_VERSION sessionVersion = aSession.ContextVersion();
    const AI_CONTEXT_VERSION currentVersion = effectiveContextVersion( aRequest );
    const bool hasSessionSelectionRevision =
            sessionVersion.m_SelectionRevision != 0;
    const bool hasCurrentSelectionRevision =
            currentVersion.m_SelectionRevision != 0;
    const bool selectionRevisionChanged =
            hasSessionSelectionRevision && hasCurrentSelectionRevision
            && sessionVersion.m_SelectionRevision != currentVersion.m_SelectionRevision;

    return {
        { "session", sessionVersion.m_SelectionRevision },
        { "current", currentVersion.m_SelectionRevision },
        { "changed", selectionRevisionChanged },
        { "conflict", selectionRevisionChanged },
        { "policy", "selection_handles_are_pinned_to_session_open" }
    };
}


bool selectionFilterRequested( const nlohmann::json& aFilter )
{
    return aFilter.is_object() && aFilter.contains( "selection" )
           && aFilter["selection"].is_boolean()
           && aFilter["selection"].get<bool>();
}


nlohmann::json queryItemsFilterFromArguments( const nlohmann::json& aArguments )
{
    nlohmann::json filter = nlohmann::json::object();

    if( aArguments.is_object() && aArguments.contains( "filter" )
        && aArguments["filter"].is_object() )
    {
        filter = aArguments["filter"];
    }

    static constexpr const char* FILTER_KEYS[] = {
        "type",         "net",       "layer",          "alias",
        "handle",       "selection", "bbox",           "session_only",
        "live_board",   "live_board_seed", "max_items", "offset"
    };

    for( const char* key : FILTER_KEYS )
    {
        if( aArguments.is_object() && aArguments.contains( key )
            && !filter.contains( key ) )
        {
            filter[key] = aArguments[key];
        }
    }

    return filter;
}


bool boolFieldRequested( const nlohmann::json& aObject, const char* aName )
{
    return aObject.is_object() && aObject.contains( aName )
           && aObject[aName].is_boolean() && aObject[aName].get<bool>();
}


bool sessionOnlyRequested( const nlohmann::json& aArguments )
{
    if( boolFieldRequested( aArguments, "session_only" ) )
        return true;

    if( aArguments.is_object() && aArguments.contains( "filter" )
        && aArguments["filter"].is_object() )
    {
        return boolFieldRequested( aArguments["filter"], "session_only" );
    }

    return false;
}


bool chatDirectBoundaryArgumentRequested( const nlohmann::json& aArguments )
{
    if( boolFieldRequested( aArguments, "session_only" )
        || boolFieldRequested( aArguments, "live_board" )
        || boolFieldRequested( aArguments, "live_board_seed" ) )
    {
        return true;
    }

    if( aArguments.is_object() && aArguments.contains( "filter" )
        && aArguments["filter"].is_object() )
    {
        const nlohmann::json& filter = aArguments["filter"];

        return boolFieldRequested( filter, "session_only" )
               || boolFieldRequested( filter, "live_board" )
               || boolFieldRequested( filter, "live_board_seed" );
    }

    return false;
}


bool textContainsAny( const wxString& aText,
                      std::initializer_list<const wxChar*> aNeedles )
{
    wxString text = aText.Lower();

    for( const wxChar* needle : aNeedles )
    {
        if( text.Find( needle ) != wxNOT_FOUND )
            return true;
    }

    return false;
}


bool chatDirectUserTextAllowsDestructiveOperation( const wxString& aUserText )
{
    if( aUserText.IsEmpty() )
        return false;

    if( textContainsAny(
                aUserText,
                { wxS( "不要删除" ), wxS( "别删除" ), wxS( "不要移除" ),
                  wxS( "do not delete" ), wxS( "don't delete" ),
                  wxS( "without deleting" ), wxS( "without removing" ) } ) )
    {
        return false;
    }

    return textContainsAny(
            aUserText,
            { wxS( "删除" ), wxS( "删掉" ), wxS( "删去" ), wxS( "移除" ),
              wxS( "清除" ), wxS( "清空" ), wxS( "擦除" ), wxS( "去掉" ),
              wxS( "delete" ), wxS( "remove" ), wxS( "clear" ),
              wxS( "erase" ), wxS( "purge" ), wxS( "drop" ) } );
}


bool chatDirectOperationNeedsDestructiveIntent( AI_SESSION_OPERATION_KIND aKind )
{
    return aKind == AI_SESSION_OPERATION_KIND::DeleteItems;
}


std::optional<AI_TOOL_INVOCATION_RESULT> blockedChatDirectDestructiveOperation(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        AI_SESSION_OPERATION_KIND aKind,
        const nlohmann::json& aOperationArguments )
{
    if( !chatDirectOperationNeedsDestructiveIntent( aKind ) )
        return std::nullopt;

    if( aRequest.m_UserText.IsEmpty()
        || chatDirectUserTextAllowsDestructiveOperation( aRequest.m_UserText ) )
    {
        return std::nullopt;
    }

    const wxString kindName = AiSessionOperationKindId( aKind );
    const wxString message = wxString::Format(
            wxS( "Current user request did not ask to delete, remove, or clear "
                 "items; refused %s before touching the current board." ),
            kindName );

    return deniedChatDirectResult(
            aRequest, aToolCall, wxS( "destructive_intent_required" ), message,
            { { "status", "destructive_intent_required" },
              { "blocked_kind", toUtf8String( kindName ) },
              { "attempted_arguments", aOperationArguments },
              { "required_user_intent", "delete_remove_clear" },
              { "board_mutated", false },
              { "current_board_apply",
                { { "status", "blocked" },
                  { "error_code", "destructive_intent_required" },
                  { "message", toUtf8String( message ) } } } } );
}


uint64_t chatDirectMutationRequestKey( const AI_PROVIDER_REQUEST& aRequest,
                                       const AI_TOOL_CALL_RECORD& aToolCall )
{
    if( aRequest.m_RequestId != 0 )
        return aRequest.m_RequestId;

    return aToolCall.m_RequestId;
}


nlohmann::json chatDirectMutationSignatureArguments(
        AI_SESSION_OPERATION_KIND aKind, nlohmann::json aArguments )
{
    if( !aArguments.is_object() )
        return aArguments;

    switch( aKind )
    {
    case AI_SESSION_OPERATION_KIND::CreateVia:
    case AI_SESSION_OPERATION_KIND::CreateTrackSegment:
    case AI_SESSION_OPERATION_KIND::CreateTrackPolyline:
    case AI_SESSION_OPERATION_KIND::CreateZone:
    case AI_SESSION_OPERATION_KIND::CreateShape:
        aArguments.erase( "alias" );
        aArguments.erase( "metadata" );
        break;

    default:
        break;
    }

    return aArguments;
}


std::string chatDirectMutationSignature( AI_SESSION_OPERATION_KIND aKind,
                                         const nlohmann::json& aArguments )
{
    nlohmann::json signature = {
        { "kind", toUtf8String( AiSessionOperationKindId( aKind ) ) },
        { "arguments",
          chatDirectMutationSignatureArguments( aKind, aArguments ) }
    };

    return signature.dump();
}


AI_TOOL_INVOCATION_RESULT blockedChatDirectDuplicateMutation(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        AI_SESSION_OPERATION_KIND aKind,
        const nlohmann::json& aOperationArguments,
        const std::string& aSignature )
{
    const wxString kindName = AiSessionOperationKindId( aKind );
    const wxString message = wxString::Format(
            wxS( "Equivalent %s mutation has already been applied during this "
                 "user request; refused duplicate before touching the current "
                 "board." ),
            kindName );

    return deniedChatDirectResult(
            aRequest, aToolCall, wxS( "duplicate_mutation_blocked" ), message,
            { { "status", "duplicate_mutation_blocked" },
              { "blocked_kind", toUtf8String( kindName ) },
              { "attempted_arguments", aOperationArguments },
              { "mutation_signature", aSignature },
              { "board_mutated", false },
              { "current_board_apply",
                { { "status", "blocked" },
                  { "error_code", "duplicate_mutation_blocked" },
                  { "message", toUtf8String( message ) } } } } );
}


bool liveBoardSeedRequested( const nlohmann::json& aArguments )
{
    if( sessionOnlyRequested( aArguments ) )
        return false;

    if( boolFieldRequested( aArguments, "live_board" )
        || boolFieldRequested( aArguments, "live_board_seed" ) )
    {
        return true;
    }

    return true;
}


bool sessionOperationNeedsShadowSeed( AI_SESSION_OPERATION_KIND aKind,
                                      const nlohmann::json* aArguments = nullptr )
{
    switch( aKind )
    {
    case AI_SESSION_OPERATION_KIND::QueryItems:
    case AI_SESSION_OPERATION_KIND::QueryItem:
    case AI_SESSION_OPERATION_KIND::QueryUnplacedFootprints:
    case AI_SESSION_OPERATION_KIND::QuerySelection:
    case AI_SESSION_OPERATION_KIND::QueryNets:
    case AI_SESSION_OPERATION_KIND::QueryLayers:
        return aArguments && liveBoardSeedRequested( *aArguments );

    case AI_SESSION_OPERATION_KIND::MoveItems:
    case AI_SESSION_OPERATION_KIND::DeleteItems:
    case AI_SESSION_OPERATION_KIND::UpdateItemGeometry:
    case AI_SESSION_OPERATION_KIND::SetItemNet:
    case AI_SESSION_OPERATION_KIND::SetItemLayer:
    case AI_SESSION_OPERATION_KIND::SetItemProperties:
    case AI_SESSION_OPERATION_KIND::SetMetadata:
        return true;

    default:
        return false;
    }
}


bool directLiveObservationRefreshRequested( const wxString& aToolName,
                                            const nlohmann::json& aArguments )
{
    if( sessionOnlyRequested( aArguments ) )
        return false;

    if( aToolName == wxS( "kisurf_query_board_summary" )
        || aToolName == wxS( "kisurf_query_items" )
        || aToolName == wxS( "kisurf_query_unplaced_footprints" )
        || aToolName == wxS( "kisurf_query_nets" )
        || aToolName == wxS( "kisurf_query_layers" ) )
    {
        return true;
    }

    return false;
}


wxString stringField( const nlohmann::json& aObject, const char* aName )
{
    if( aObject.is_object() && aObject.contains( aName )
        && aObject[aName].is_string() )
    {
        return wxString::FromUTF8(
                aObject[aName].get_ref<const std::string&>().c_str() );
    }

    return wxEmptyString;
}


std::vector<wxString> stringArrayField( const nlohmann::json& aObject,
                                        const char* aName )
{
    std::vector<wxString> values;

    if( !aObject.is_object() || !aObject.contains( aName )
        || !aObject[aName].is_array() )
    {
        return values;
    }

    for( const nlohmann::json& value : aObject[aName] )
    {
        if( value.is_string() )
        {
            values.push_back( wxString::FromUTF8(
                    value.get_ref<const std::string&>().c_str() ) );
        }
    }

    return values;
}


wxString snapshotShadowType( const AI_OBJECT_REF& aObject,
                             const nlohmann::json& aDetails )
{
    const wxString kind = stringField( aDetails, "kind" );

    if( kind == wxS( "via" ) )
        return wxS( "via" );

    if( kind == wxS( "track" ) || kind == wxS( "arc" ) )
        return wxS( "track_segment" );

    if( kind == wxS( "zone" ) )
        return wxS( "zone" );

    if( kind == wxS( "shape" ) )
        return wxS( "shape" );

    if( kind == wxS( "footprint" ) )
        return wxS( "footprint" );

    if( kind == wxS( "pad" ) )
        return wxS( "pad" );

    switch( BaseType( aObject.m_Type ) )
    {
    case PCB_VIA_T:       return wxS( "via" );
    case PCB_TRACE_T:     return wxS( "track_segment" );
    case PCB_ZONE_T:      return wxS( "zone" );
    case PCB_SHAPE_T:     return wxS( "shape" );
    case PCB_FOOTPRINT_T: return wxS( "footprint" );
    case PCB_PAD_T:       return wxS( "pad" );
    default:              return wxS( "item" );
    }
}


wxString snapshotShadowLayer( const nlohmann::json& aDetails,
                              const std::vector<wxString>& aLayers )
{
    wxString layer = stringField( aDetails, "layer" );

    if( layer.IsEmpty() )
        layer = stringField( aDetails, "first_layer" );

    if( layer.IsEmpty() && !aLayers.empty() )
        layer = aLayers.front();

    return layer;
}


std::vector<wxString> snapshotShadowLayers( const nlohmann::json& aDetails )
{
    std::vector<wxString> layers = stringArrayField( aDetails, "layers" );
    wxString layer = snapshotShadowLayer( aDetails, layers );

    if( layers.empty() && !layer.IsEmpty() )
        layers.push_back( layer );

    return layers;
}


bool snapshotObjectIsSelected( const AI_OBJECT_REF& aObject,
                               const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    for( const AI_OBJECT_REF& selected : aSnapshot.m_SelectedObjects )
    {
        if( selected.m_Uuid == aObject.m_Uuid )
            return true;

        if( !selected.m_Label.IsEmpty() && selected.m_Label == aObject.m_Label )
            return true;
    }

    return false;
}


bool seedShadowBoardFromContextSnapshot(
        AI_EXECUTION_SESSION& aSession,
        const AI_CONTEXT_SNAPSHOT& aSnapshot )
{
    if( aSnapshot.m_VisibleObjects.empty() && aSnapshot.m_SelectedObjects.empty() )
        return false;

    size_t seededCount = 0;
    std::vector<AI_OBJECT_REF> objects = aSnapshot.m_VisibleObjects;

    for( const AI_OBJECT_REF& selected : aSnapshot.m_SelectedObjects )
    {
        const bool alreadyIncluded =
                std::find_if( objects.begin(), objects.end(),
                              [&]( const AI_OBJECT_REF& object )
                              {
                                  return object.m_Uuid == selected.m_Uuid
                                         || ( !object.m_Label.IsEmpty()
                                              && object.m_Label == selected.m_Label );
                              } )
                != objects.end();

        if( !alreadyIncluded )
            objects.push_back( selected );
    }

    for( const AI_OBJECT_REF& object : objects )
    {
        nlohmann::json details = nlohmann::json::parse(
                toUtf8String( object.m_DetailsJson ), nullptr, false );

        if( details.is_discarded() || !details.is_object() )
            details = nlohmann::json::object();

        const wxString uuid = object.m_Uuid.AsString();
        wxString alias = uuid.IsEmpty() ? object.m_Label : wxS( "live:" ) + uuid;

        if( alias.IsEmpty() )
            alias = wxString::Format( wxS( "snapshot:%llu" ),
                                      static_cast<unsigned long long>(
                                              seededCount + 1 ) );

        AI_SESSION_HANDLE handle = aSession.CreateHandle( alias );
        const std::vector<wxString> layers = snapshotShadowLayers( details );

        AI_SHADOW_ITEM item;
        item.m_Handle = handle;
        item.m_Type = snapshotShadowType( object, details );
        item.m_Alias = handle.m_Alias;
        item.m_Net = stringField( details, "net_name" );

        if( item.m_Net.IsEmpty() )
            item.m_Net = stringField( details, "net" );

        item.m_Layers = layers;
        item.m_Layer = snapshotShadowLayer( details, layers );
        item.m_GeometryJson = fromJson( details );
        item.m_CreatedEpoch = aSession.Epoch();
        item.m_UpdatedEpoch = aSession.Epoch();
        item.m_Metadata[wxS( "seed_source" )] = wxS( "context_snapshot" );
        item.m_Metadata[wxS( "source_label" )] = object.m_Label;
        item.m_Metadata[wxS( "live_uuid" )] = uuid;
        item.m_Metadata[wxS( "live_kicad_type" )] =
                wxString::Format( wxS( "%d" ), static_cast<int>( object.m_Type ) );

        if( snapshotObjectIsSelected( object, aSnapshot ) )
            item.m_Metadata[wxS( "selected" )] = wxS( "true" );

        for( const char* key : { "reference", "value", "footprint_reference",
                                 "footprint_value", "footprint", "number",
                                 "pad_number", "footprint_id" } )
        {
            wxString value = stringField( details, key );

            if( !value.IsEmpty() )
                item.m_Metadata[wxString::FromUTF8( key )] = value;
        }

        aSession.ShadowBoard().UpsertItem( std::move( item ) );
        ++seededCount;
    }

    return seededCount > 0;
}


void collectStringValue( const nlohmann::json& aValue, std::set<std::string>& aOut )
{
    if( aValue.is_string() )
    {
        const std::string& value = aValue.get_ref<const std::string&>();

        if( !value.empty() )
            aOut.insert( value );

        return;
    }

    if( aValue.is_number_integer() || aValue.is_number_unsigned() )
    {
        aOut.insert( std::to_string( aValue.get<int64_t>() ) );
        return;
    }

    if( aValue.is_array() )
    {
        for( const nlohmann::json& item : aValue )
            collectStringValue( item, aOut );
    }
}


void collectNamedValues( const nlohmann::json& aObject, const char* aName,
                         std::set<std::string>& aOut )
{
    if( aObject.is_object() && aObject.contains( aName ) )
        collectStringValue( aObject[aName], aOut );
}


void collectNetAndLayerHintsFromContextObject(
        const nlohmann::json& aObject, std::set<std::string>& aNets,
        std::set<std::string>& aLayers )
{
    if( !aObject.is_object() )
        return;

    collectNamedValues( aObject, "net", aNets );
    collectNamedValues( aObject, "nets", aNets );
    collectNamedValues( aObject, "layer", aLayers );
    collectNamedValues( aObject, "layers", aLayers );
    collectNamedValues( aObject, "layer_set", aLayers );

    if( aObject.contains( "details" ) && aObject["details"].is_object() )
    {
        collectNamedValues( aObject["details"], "net", aNets );
        collectNamedValues( aObject["details"], "nets", aNets );
        collectNamedValues( aObject["details"], "layer", aLayers );
        collectNamedValues( aObject["details"], "layers", aLayers );
        collectNamedValues( aObject["details"], "layer_set", aLayers );
    }
}


std::string jsonStringFieldUtf8( const nlohmann::json& aObject, const char* aName )
{
    if( aObject.is_object() && aObject.contains( aName )
        && aObject[aName].is_string() )
    {
        return aObject[aName].get_ref<const std::string&>();
    }

    return std::string();
}


nlohmann::json contextObjectDetails( const nlohmann::json& aObject )
{
    if( aObject.is_object() && aObject.contains( "details" )
        && aObject["details"].is_object() )
    {
        return aObject["details"];
    }

    return nlohmann::json::object();
}


bool contextObjectIsSchematicSymbol( const nlohmann::json& aObject,
                                     const nlohmann::json& aDetails )
{
    if( jsonStringFieldUtf8( aDetails, "kind" ) == "symbol" )
        return true;

    if( aObject.is_object() && aObject.contains( "type" )
        && aObject["type"].is_number_integer() )
    {
        return BaseType( static_cast<KICAD_T>( aObject["type"].get<int>() ) )
               == SCH_SYMBOL_T;
    }

    return false;
}


nlohmann::json expectedFootprintRecordJson( const nlohmann::json& aObject,
                                            const nlohmann::json& aDetails )
{
    std::string reference = jsonStringFieldUtf8( aDetails, "reference" );

    if( reference.empty() )
        reference = jsonStringFieldUtf8( aObject, "label" );

    std::string footprint = jsonStringFieldUtf8( aDetails, "footprint" );

    if( footprint.empty() )
        footprint = jsonStringFieldUtf8( aDetails, "footprint_id" );

    return {
        { "reference", reference },
        { "value", jsonStringFieldUtf8( aDetails, "value" ) },
        { "footprint", footprint },
        { "source", "schematic_context" }
    };
}


void collectExpectedFootprintsFromContextArray(
        const nlohmann::json& aObjects,
        std::map<std::string, nlohmann::json>& aExpectedByReference )
{
    if( !aObjects.is_array() )
        return;

    for( const nlohmann::json& object : aObjects )
    {
        const nlohmann::json details = contextObjectDetails( object );

        if( !contextObjectIsSchematicSymbol( object, details ) )
            continue;

        nlohmann::json record = expectedFootprintRecordJson( object, details );
        const std::string reference = jsonStringFieldUtf8( record, "reference" );
        const std::string footprint = jsonStringFieldUtf8( record, "footprint" );

        if( reference.empty() || footprint.empty() )
            continue;

        aExpectedByReference[reference] = std::move( record );
    }
}


bool contextObjectIsPcbFootprint( const nlohmann::json& aObject,
                                  const nlohmann::json& aDetails )
{
    if( jsonStringFieldUtf8( aDetails, "kind" ) == "footprint" )
        return true;

    if( aObject.is_object() && aObject.contains( "type" )
        && aObject["type"].is_number_integer() )
    {
        return BaseType( static_cast<KICAD_T>( aObject["type"].get<int>() ) )
               == PCB_FOOTPRINT_T;
    }

    return false;
}


void collectPlacedFootprintsFromContextArray(
        const nlohmann::json& aObjects,
        std::map<std::string, nlohmann::json>& aPlacedByReference )
{
    if( !aObjects.is_array() )
        return;

    for( const nlohmann::json& object : aObjects )
    {
        const nlohmann::json details = contextObjectDetails( object );

        if( !contextObjectIsPcbFootprint( object, details ) )
            continue;

        nlohmann::json record = expectedFootprintRecordJson( object, details );
        const std::string reference = jsonStringFieldUtf8( record, "reference" );

        if( reference.empty() )
            continue;

        record["source"] = "pcb_context";
        aPlacedByReference[reference] = std::move( record );
    }
}


std::string shadowMetadataString( const AI_SHADOW_ITEM& aItem, const char* aName )
{
    const auto it = aItem.m_Metadata.find( wxString::FromUTF8( aName ) );

    if( it == aItem.m_Metadata.end() )
        return std::string();

    return toUtf8String( it->second );
}


std::string shadowGeometryString( const AI_SHADOW_ITEM& aItem, const char* aName )
{
    const nlohmann::json geometry =
            nlohmann::json::parse( toUtf8String( aItem.m_GeometryJson ), nullptr, false );

    if( geometry.is_discarded() || !geometry.is_object() )
        return std::string();

    return jsonStringFieldUtf8( geometry, aName );
}


std::optional<nlohmann::json> placedFootprintRecordFromShadowItem(
        const AI_SHADOW_ITEM& aItem )
{
    if( aItem.m_Type != wxS( "footprint" ) )
        return std::nullopt;

    std::string reference = shadowMetadataString( aItem, "reference" );

    if( reference.empty() )
        reference = shadowGeometryString( aItem, "reference" );

    if( reference.empty() )
        return std::nullopt;

    std::string footprint = shadowMetadataString( aItem, "footprint" );

    if( footprint.empty() )
        footprint = shadowGeometryString( aItem, "footprint" );

    return nlohmann::json{
        { "reference", reference },
        { "value", shadowMetadataString( aItem, "value" ) },
        { "footprint", footprint },
        { "handle", handleJson( aItem.m_Handle ) },
        { "source", "pcb_context" }
    };
}


nlohmann::json mapValuesJson( const std::map<std::string, nlohmann::json>& aValues )
{
    nlohmann::json values = nlohmann::json::array();

    for( const auto& [key, value] : aValues )
        values.push_back( value );

    return values;
}


nlohmann::json stringSetJson( const std::set<std::string>& aValues )
{
    nlohmann::json values = nlohmann::json::array();

    for( const std::string& value : aValues )
        values.push_back( value );

    return values;
}


std::optional<nlohmann::json> findNestedObjectByName( const nlohmann::json& aRoot,
                                                      const char* aName )
{
    if( !aRoot.is_object() )
        return std::nullopt;

    if( aRoot.contains( aName ) && aRoot[aName].is_object() )
        return aRoot[aName];

    for( const auto& [key, value] : aRoot.items() )
    {
        wxUnusedVar( key );

        if( value.is_object() )
        {
            if( std::optional<nlohmann::json> found =
                        findNestedObjectByName( value, aName ) )
            {
                return found;
            }
        }
    }

    return std::nullopt;
}


bool isChatDirectContextObservationTool( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_query_layers" )
           || aToolName == wxS( "kisurf_query_selection" )
           || aToolName == wxS( "kisurf_query_unplaced_footprints" )
           || aToolName == wxS( "kisurf_query_design_rules" )
           || aToolName == wxS( "kisurf_query_viewport" )
           || aToolName == wxS( "kisurf_query_activity_timeline" );
}


nlohmann::json chatDirectContextObservationPayload(
        const AI_PROVIDER_REQUEST& aRequest, const wxString& aToolName )
{
    const nlohmann::json context = contextPayloadJson( aRequest );
    nlohmann::json       payload = {
        { "mode", "chat_direct" },
        { "board_mutated", false },
        { "source", "context_snapshot" }
    };

    if( context.contains( "version" ) )
        payload["version"] = context["version"];

    if( aToolName == wxS( "kisurf_query_layers" ) )
    {
        std::set<std::string> nets;
        std::set<std::string> layers;

        if( context.contains( "visible_objects" ) && context["visible_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["visible_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        if( context.contains( "selected_objects" ) && context["selected_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["selected_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        payload["status"] = "layers";
        payload["layers"] = stringSetJson( layers );
        payload["visible_object_count"] =
                context.value( "visible_object_count", static_cast<size_t>( 0 ) );
        payload["selected_object_count"] =
                context.value( "selected_object_count", static_cast<size_t>( 0 ) );
        return payload;
    }

    if( aToolName == wxS( "kisurf_query_selection" ) )
    {
        nlohmann::json selectedObjects =
                context.contains( "selected_objects" ) && context["selected_objects"].is_array()
                        ? context["selected_objects"]
                        : nlohmann::json::array();

        size_t contextSelectedCount =
                context.value( "selected_object_count", static_cast<size_t>( 0 ) );

        if( selectedObjects.is_array() && !selectedObjects.empty() )
            contextSelectedCount = selectedObjects.size();

        payload["status"] = "selection";
        payload["selected_count"] = contextSelectedCount;
        payload["selected_context_count"] = contextSelectedCount;
        payload["selected_objects"] = std::move( selectedObjects );
        payload["selected_handles"] = nlohmann::json::array();
        payload["selection_revision"] = {
            { "current",
              aRequest.m_ContextVersion.m_SelectionRevision },
            { "policy", "current_context_snapshot" }
        };
        return payload;
    }

    if( aToolName == wxS( "kisurf_query_unplaced_footprints" ) )
    {
        std::map<std::string, nlohmann::json> expectedByReference;
        std::map<std::string, nlohmann::json> placedByReference;
        nlohmann::json unplaced = nlohmann::json::array();

        if( context.contains( "visible_objects" ) )
        {
            collectExpectedFootprintsFromContextArray( context["visible_objects"],
                                                       expectedByReference );
            collectPlacedFootprintsFromContextArray( context["visible_objects"],
                                                     placedByReference );
        }

        if( context.contains( "selected_objects" ) )
        {
            collectExpectedFootprintsFromContextArray( context["selected_objects"],
                                                       expectedByReference );
            collectPlacedFootprintsFromContextArray( context["selected_objects"],
                                                     placedByReference );
        }

        for( const auto& [reference, record] : expectedByReference )
        {
            if( placedByReference.find( reference ) == placedByReference.end() )
                unplaced.push_back( record );
        }

        payload["status"] = "unplaced_footprints";
        payload["expected_count"] = expectedByReference.size();
        payload["placed_count"] = placedByReference.size();
        payload["unplaced_count"] = unplaced.size();
        payload["expected"] = mapValuesJson( expectedByReference );
        payload["placed"] = mapValuesJson( placedByReference );
        payload["unplaced"] = std::move( unplaced );
        return payload;
    }

    if( aToolName == wxS( "kisurf_query_design_rules" ) )
    {
        if( std::optional<nlohmann::json> rules =
                    findNestedObjectByName( context, "design_rules" ) )
        {
            payload["status"] = "design_rules";
            payload["design_rules"] = *rules;
        }
        else
        {
            payload["status"] = "design_rules_unavailable";
            payload["design_rules"] = nlohmann::json::object();
            payload["message"] =
                    "No design rule snapshot is attached to the current editor context.";
        }

        return payload;
    }

    if( aToolName == wxS( "kisurf_query_viewport" ) )
    {
        payload["status"] = "viewport";
        payload["viewport"] = nlohmann::json::object();

        if( std::optional<nlohmann::json> viewport =
                    findNestedObjectByName( context, "viewport" ) )
        {
            payload["viewport"] = *viewport;
        }

        if( context.contains( "tool_state" ) && context["tool_state"].is_object() )
        {
            const nlohmann::json& toolState = context["tool_state"];

            if( toolState.contains( "cursor" ) )
                payload["cursor"] = toolState["cursor"];

            if( toolState.contains( "kind" ) )
                payload["tool_state_kind"] = toolState["kind"];

            if( toolState.contains( "active_action" ) )
                payload["active_action"] = toolState["active_action"];
        }

        if( context.contains( "visual" ) )
            payload["visual"] = context["visual"];

        return payload;
    }

    if( aToolName == wxS( "kisurf_query_activity_timeline" ) )
    {
        payload["status"] = "activity_timeline";
        payload["event_count"] =
                context.value( "recent_activity_count", static_cast<size_t>( 0 ) );
        payload["events"] =
                context.contains( "recent_activity" ) && context["recent_activity"].is_array()
                        ? context["recent_activity"]
                        : nlohmann::json::array();
        return payload;
    }

    payload["status"] = "unsupported_context_observation";
    return payload;
}


AI_SESSION_OPERATION_KIND operationKindForSessionQueryTool( const wxString& aToolName )
{
    if( aToolName == wxS( "kisurf_query_item" ) )
        return AI_SESSION_OPERATION_KIND::QueryItem;

    if( aToolName == wxS( "kisurf_query_unplaced_footprints" ) )
        return AI_SESSION_OPERATION_KIND::QueryUnplacedFootprints;

    if( aToolName == wxS( "kisurf_query_selection" ) )
        return AI_SESSION_OPERATION_KIND::QuerySelection;

    if( aToolName == wxS( "kisurf_query_nets" ) )
        return AI_SESSION_OPERATION_KIND::QueryNets;

    if( aToolName == wxS( "kisurf_query_layers" ) )
        return AI_SESSION_OPERATION_KIND::QueryLayers;

    if( aToolName == wxS( "kisurf_query_design_rules" ) )
        return AI_SESSION_OPERATION_KIND::QueryDesignRules;

    if( aToolName == wxS( "kisurf_query_viewport" ) )
        return AI_SESSION_OPERATION_KIND::QueryViewport;

    if( aToolName == wxS( "kisurf_query_activity_timeline" ) )
        return AI_SESSION_OPERATION_KIND::QueryActivityTimeline;

    return AI_SESSION_OPERATION_KIND::Unknown;
}


bool isSessionObservationToolName( const wxString& aToolName )
{
    return aToolName == wxS( "kisurf_query_board_summary" )
           || aToolName == wxS( "kisurf_query_items" )
           || operationKindForSessionQueryTool( aToolName )
                      != AI_SESSION_OPERATION_KIND::Unknown;
}


AI_SESSION_OPERATION_KIND operationKindForAtomicOperationId( const std::string& aKind )
{
    if( aKind == "pcb.create_via" )
        return AI_SESSION_OPERATION_KIND::CreateVia;

    if( aKind == "pcb.create_track_segment" )
        return AI_SESSION_OPERATION_KIND::CreateTrackSegment;

    if( aKind == "pcb.create_track_polyline" )
        return AI_SESSION_OPERATION_KIND::CreateTrackPolyline;

    if( aKind == "pcb.create_zone" )
        return AI_SESSION_OPERATION_KIND::CreateZone;

    if( aKind == "pcb.create_shape" )
        return AI_SESSION_OPERATION_KIND::CreateShape;

    if( aKind == "pcb.move_items" )
        return AI_SESSION_OPERATION_KIND::MoveItems;

    if( aKind == "pcb.delete_items" )
        return AI_SESSION_OPERATION_KIND::DeleteItems;

    if( aKind == "pcb.update_item_geometry" )
        return AI_SESSION_OPERATION_KIND::UpdateItemGeometry;

    if( aKind == "pcb.set_item_net" )
        return AI_SESSION_OPERATION_KIND::SetItemNet;

    if( aKind == "pcb.set_item_layer" )
        return AI_SESSION_OPERATION_KIND::SetItemLayer;

    if( aKind == "pcb.set_item_properties" )
        return AI_SESSION_OPERATION_KIND::SetItemProperties;

    if( aKind == "pcb.set_metadata" )
        return AI_SESSION_OPERATION_KIND::SetMetadata;

    if( aKind == "pcb.refill_zones" )
        return AI_SESSION_OPERATION_KIND::RefillZones;

    if( aKind == "pcb.rebuild_connectivity" )
        return AI_SESSION_OPERATION_KIND::RebuildConnectivity;

    if( aKind == "pcb.run_validation" )
        return AI_SESSION_OPERATION_KIND::RunValidation;

    if( aKind == "surface.apply_patch" )
        return AI_SESSION_OPERATION_KIND::ApplySurfacePatch;

    return AI_SESSION_OPERATION_KIND::Unknown;
}


bool isMutationOperation( AI_SESSION_OPERATION_KIND aKind )
{
    AI_SESSION_OPERATION_RECORD record;
    record.m_Kind = aKind;
    return record.IsMutation();
}


bool isMaintenanceOperation( AI_SESSION_OPERATION_KIND aKind )
{
    return aKind == AI_SESSION_OPERATION_KIND::RunValidation
           || aKind == AI_SESSION_OPERATION_KIND::RefillZones
           || aKind == AI_SESSION_OPERATION_KIND::RebuildConnectivity;
}


std::string stringFieldOr( const nlohmann::json& aArguments, const char* aName,
                           const char* aFallback )
{
    if( aArguments.contains( aName ) && aArguments[aName].is_string() )
        return aArguments[aName].get_ref<const std::string&>();

    return aFallback;
}


nlohmann::json maintenanceOperationResult(
        const AI_PYTHON_OPERATION_REQUEST& aOperation,
        const AI_ATOMIC_EXECUTION_RESULT& aExecution )
{
    const nlohmann::json arguments = parseObjectJson( aOperation.m_ArgumentsJson );
    nlohmann::json payload = parseObjectJson( aExecution.m_ResultJson );

    if( !payload.is_object() || !payload.contains( "status" ) )
    {
        payload = {
            { "kind", toUtf8String( AiSessionOperationKindId( aOperation.m_Kind ) ) },
            { "arguments", arguments },
            { "board_mutated", false }
        };

        switch( aOperation.m_Kind )
        {
        case AI_SESSION_OPERATION_KIND::RunValidation:
            payload["status"] = "validation_completed";
            payload["validation"] = {
                { "scope", stringFieldOr( arguments, "scope", "session" ) },
                { "level", stringFieldOr( arguments, "level", "geometry" ) },
                { "status", "ok" },
                { "issue_count", 0 },
                { "warnings", warningsJson( aExecution.m_Warnings ) }
            };
            break;

        case AI_SESSION_OPERATION_KIND::RefillZones:
            payload["status"] = "zone_refill_recorded";
            payload["refill"] = {
                { "scope", arguments },
                { "status", "recorded" },
                { "warnings", warningsJson( aExecution.m_Warnings ) }
            };
            break;

        case AI_SESSION_OPERATION_KIND::RebuildConnectivity:
            payload["status"] = "connectivity_rebuild_recorded";
            payload["connectivity"] = {
                { "scope", stringFieldOr( arguments, "scope", "session" ) },
                { "status", "recorded" },
                { "warnings", warningsJson( aExecution.m_Warnings ) }
            };
            break;

        case AI_SESSION_OPERATION_KIND::Unknown:
        case AI_SESSION_OPERATION_KIND::Checkpoint:
        case AI_SESSION_OPERATION_KIND::RollbackTo:
        case AI_SESSION_OPERATION_KIND::QueryBoardSummary:
        case AI_SESSION_OPERATION_KIND::QueryItems:
        case AI_SESSION_OPERATION_KIND::QueryItem:
        case AI_SESSION_OPERATION_KIND::QueryUnplacedFootprints:
        case AI_SESSION_OPERATION_KIND::QuerySelection:
        case AI_SESSION_OPERATION_KIND::QueryNets:
        case AI_SESSION_OPERATION_KIND::QueryLayers:
        case AI_SESSION_OPERATION_KIND::QueryDesignRules:
        case AI_SESSION_OPERATION_KIND::QueryViewport:
        case AI_SESSION_OPERATION_KIND::QueryActivityTimeline:
        case AI_SESSION_OPERATION_KIND::RenderPreview:
        case AI_SESSION_OPERATION_KIND::ObserveStep:
        case AI_SESSION_OPERATION_KIND::CreateVia:
        case AI_SESSION_OPERATION_KIND::CreateTrackSegment:
        case AI_SESSION_OPERATION_KIND::CreateTrackPolyline:
        case AI_SESSION_OPERATION_KIND::CreateZone:
        case AI_SESSION_OPERATION_KIND::CreateShape:
        case AI_SESSION_OPERATION_KIND::MoveItems:
        case AI_SESSION_OPERATION_KIND::DeleteItems:
        case AI_SESSION_OPERATION_KIND::UpdateItemGeometry:
        case AI_SESSION_OPERATION_KIND::SetItemNet:
        case AI_SESSION_OPERATION_KIND::SetItemLayer:
        case AI_SESSION_OPERATION_KIND::SetItemProperties:
        case AI_SESSION_OPERATION_KIND::SetMetadata:
        default:
            payload["status"] = "not_reportable";
            break;
        }
    }

    if( !payload.contains( "kind" ) )
        payload["kind"] = toUtf8String( AiSessionOperationKindId( aOperation.m_Kind ) );

    if( !payload.contains( "arguments" ) )
        payload["arguments"] = arguments;

    payload["operation_ids"] = operationIdsJson( aExecution.m_OperationIds );
    payload["board_mutated"] = false;
    return payload;
}


bool applyValidationServiceResult( AI_EXECUTION_SESSION& aSession,
                                   const wxString& aArgumentsJson,
                                   AI_ATOMIC_EXECUTION_RESULT& aExecution,
                                   AI_SESSION_VALIDATION_SERVICE* aValidationService,
                                   wxString& aErrorCode, wxString& aMessage )
{
    if( !aValidationService )
        return true;

    AI_SESSION_VALIDATION_RESULT validationResult =
            aValidationService->RunValidation( aSession, aArgumentsJson,
                                               aExecution.m_ResultJson );

    if( !validationResult.m_Ok )
    {
        aErrorCode = validationResult.m_ErrorCode.IsEmpty()
                             ? wxString( wxS( "native_validation_failed" ) )
                             : validationResult.m_ErrorCode;
        aMessage = validationResult.m_Message.IsEmpty()
                           ? wxString( wxS( "Native session validation failed." ) )
                           : validationResult.m_Message;
        return false;
    }

    if( !validationResult.m_ResultJson.IsEmpty() )
        aExecution.m_ResultJson = validationResult.m_ResultJson;

    aExecution.m_Warnings = validationResult.m_Warnings;

    for( uint64_t operationId : aExecution.m_OperationIds )
    {
        aSession.UpdateOperationResult( operationId, aExecution.m_ResultJson,
                                        aExecution.m_Warnings );
    }

    return true;
}


std::optional<AI_SESSION_HANDLE> resolveQueryHandle(
        const AI_EXECUTION_SESSION& aSession, const nlohmann::json& aArguments )
{
    if( aArguments.contains( "alias" ) && aArguments["alias"].is_string() )
    {
        return aSession.ResolveAlias(
                wxString::FromUTF8(
                        aArguments["alias"].get_ref<const std::string&>().c_str() ) );
    }

    if( !aArguments.contains( "handle" ) )
        return std::nullopt;

    const nlohmann::json& handleJson = aArguments["handle"];

    if( handleJson.is_string() )
    {
        return aSession.ResolveAlias(
                wxString::FromUTF8( handleJson.get_ref<const std::string&>().c_str() ) );
    }

    AI_SESSION_HANDLE handle;
    handle.m_SessionId = aSession.SessionId();
    handle.m_Generation = 1;

    if( handleJson.is_number_unsigned() )
    {
        handle.m_HandleId = handleJson.get<uint64_t>();
    }
    else if( handleJson.is_object() && handleJson.contains( "handle_id" ) )
    {
        handle.m_HandleId = handleJson["handle_id"].get<uint64_t>();

        if( handleJson.contains( "session_id" ) && handleJson["session_id"].is_number() )
            handle.m_SessionId = handleJson["session_id"].get<uint64_t>();

        if( handleJson.contains( "generation" ) && handleJson["generation"].is_number() )
            handle.m_Generation = handleJson["generation"].get<uint64_t>();

        if( handleJson.contains( "alias" ) && handleJson["alias"].is_string() )
        {
            handle.m_Alias = wxString::FromUTF8(
                    handleJson["alias"].get_ref<const std::string&>().c_str() );
        }
    }
    else
    {
        return std::nullopt;
    }

    if( aSession.ResolveHandle( handle ) != AI_SESSION_HANDLE_STATUS::Live )
    {
        if( !handle.m_Alias.IsEmpty() )
            return aSession.ResolveAlias( handle.m_Alias );

        return std::nullopt;
    }

    if( handle.m_Alias.IsEmpty() )
    {
        if( const AI_SHADOW_ITEM* item = aSession.ShadowBoard().FindItem( handle ) )
            handle.m_Alias = item->m_Alias;
    }

    return handle;
}


bool hasAtomicHandleReference( const nlohmann::json& aArguments )
{
    return aArguments.is_object()
           && ( aArguments.contains( "handle" )
                || aArguments.contains( "handles" )
                || aArguments.contains( "alias" )
                || aArguments.contains( "items" )
                || aArguments.contains( "item" ) );
}


void normalizeAtomicToolEnvelope( nlohmann::json& aArguments )
{
    if( !aArguments.is_object() || !aArguments.contains( "arguments" )
        || !aArguments["arguments"].is_object() )
    {
        return;
    }

    nlohmann::json& operationArgs = aArguments["arguments"];

    if( !hasAtomicHandleReference( operationArgs ) )
    {
        for( const char* key : { "items", "item", "handle", "handles", "alias" } )
        {
            if( aArguments.contains( key ) )
            {
                operationArgs[key] = aArguments[key];
                break;
            }
        }
    }

    for( const char* key :
         { "delta_x", "delta_y", "dx", "dy", "deltaX", "deltaY" } )
    {
        if( !operationArgs.contains( key ) && aArguments.contains( key ) )
            operationArgs[key] = aArguments[key];
    }
}


std::string issueStringField( const nlohmann::json& aIssue, const char* aKey,
                              const char* aFallback = "" )
{
    if( aIssue.contains( aKey ) && aIssue[aKey].is_string() )
        return aIssue[aKey].get_ref<const std::string&>();

    return aFallback;
}


std::optional<AI_SESSION_HANDLE> resolveValidationIssueHandle(
        const AI_EXECUTION_SESSION& aSession, const nlohmann::json& aIssue )
{
    nlohmann::json handleArgs = nlohmann::json::object();

    if( aIssue.contains( "handle" ) )
        handleArgs["handle"] = aIssue["handle"];

    if( aIssue.contains( "alias" ) && aIssue["alias"].is_string() )
        handleArgs["alias"] = aIssue["alias"];

    if( !handleArgs.empty() )
    {
        if( std::optional<AI_SESSION_HANDLE> handle =
                    resolveQueryHandle( aSession, handleArgs ) )
        {
            return handle;
        }
    }

    if( aIssue.contains( "main_item_uuid" ) && aIssue["main_item_uuid"].is_string() )
    {
        const wxString uuid = wxString::FromUTF8(
                aIssue["main_item_uuid"].get_ref<const std::string&>().c_str() );

        for( const AI_SHADOW_ITEM& item : aSession.ShadowBoard().QueryItems() )
        {
            auto liveUuidIt = item.m_Metadata.find( wxS( "live_uuid" ) );

            if( liveUuidIt != item.m_Metadata.end() && liveUuidIt->second == uuid )
                return item.m_Handle;
        }
    }

    return std::nullopt;
}


std::map<wxString, wxString> clearedValidationMetadata()
{
    return {
        { wxS( "validation_status" ), wxEmptyString },
        { wxS( "validation_severity" ), wxEmptyString },
        { wxS( "validation_message" ), wxEmptyString },
        { wxS( "validation_issue_code" ), wxEmptyString },
        { wxS( "validation_geometry" ), wxEmptyString },
        { wxS( "validation_position" ), wxEmptyString },
        { wxS( "validation_layer" ), wxEmptyString }
    };
}


void clearValidationMetadata( AI_EXECUTION_SESSION& aSession )
{
    const std::map<wxString, wxString> emptyMetadata = clearedValidationMetadata();

    for( const AI_SHADOW_ITEM& item : aSession.ShadowBoard().QueryItems() )
        aSession.ShadowBoard().SetMetadata( item.m_Handle, emptyMetadata, aSession.Epoch() );
}


std::map<wxString, wxString> validationMetadataForIssue(
        const nlohmann::json& aIssue )
{
    const std::string severity = issueStringField( aIssue, "severity", "warning" );
    std::string message = issueStringField( aIssue, "message" );

    if( message.empty() )
        message = issueStringField( aIssue, "title" );

    if( message.empty() )
        message = issueStringField( aIssue, "code", severity.c_str() );

    std::map<wxString, wxString> metadata = {
        { wxS( "validation_status" ), wxString::FromUTF8( severity.c_str() ) },
        { wxS( "validation_severity" ), wxString::FromUTF8( severity.c_str() ) },
        { wxS( "validation_message" ), wxString::FromUTF8( message.c_str() ) },
        { wxS( "validation_issue_code" ),
          wxString::FromUTF8( issueStringField( aIssue, "code" ).c_str() ) }
    };

    if( aIssue.contains( "position" ) && aIssue["position"].is_object() )
        metadata[wxS( "validation_geometry" )] =
                fromJson( { { "position", aIssue["position"] } } );
    else if( aIssue.contains( "geometry" ) && aIssue["geometry"].is_object() )
        metadata[wxS( "validation_geometry" )] = fromJson( aIssue["geometry"] );

    if( aIssue.contains( "layer_name" ) && aIssue["layer_name"].is_string() )
    {
        metadata[wxS( "validation_layer" )] = wxString::FromUTF8(
                aIssue["layer_name"].get_ref<const std::string&>().c_str() );
    }
    else if( aIssue.contains( "layer" ) && aIssue["layer"].is_string() )
    {
        metadata[wxS( "validation_layer" )] = wxString::FromUTF8(
                aIssue["layer"].get_ref<const std::string&>().c_str() );
    }

    return metadata;
}


size_t projectValidationIssuesToShadowMetadata(
        AI_EXECUTION_SESSION& aSession, AI_ATOMIC_EXECUTION_RESULT& aExecution )
{
    nlohmann::json payload = parseObjectJson( aExecution.m_ResultJson );

    if( !payload.contains( "validation" ) || !payload["validation"].is_object() )
        return 0;

    clearValidationMetadata( aSession );

    nlohmann::json& validation = payload["validation"];
    const nlohmann::json issues =
            validation.contains( "issues" ) && validation["issues"].is_array()
                    ? validation["issues"]
                    : nlohmann::json::array();

    size_t projectedCount = 0;

    for( const nlohmann::json& issue : issues )
    {
        if( !issue.is_object() )
            continue;

        std::optional<AI_SESSION_HANDLE> handle =
                resolveValidationIssueHandle( aSession, issue );

        if( !handle )
            continue;

        if( aSession.ShadowBoard().SetMetadata(
                    *handle, validationMetadataForIssue( issue ), aSession.Epoch() ) )
        {
            ++projectedCount;
        }
    }

    validation["projected_overlay_count"] = projectedCount;
    aExecution.m_ResultJson = fromJson( payload );

    for( uint64_t operationId : aExecution.m_OperationIds )
    {
        aSession.UpdateOperationResult( operationId, aExecution.m_ResultJson,
                                        aExecution.m_Warnings );
    }

    return projectedCount;
}


struct SESSION_OPERATION_QUERY_RESULT
{
    bool           m_Ok = true;
    wxString       m_ErrorCode;
    wxString       m_Message;
    nlohmann::json m_Payload = nlohmann::json::object();
};


SESSION_OPERATION_QUERY_RESULT renderSessionPreviewOperation(
        AI_EXECUTION_SESSION& aSession, AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        const wxString& aArgumentsJson )
{
    SESSION_OPERATION_QUERY_RESULT result;
    const nlohmann::json arguments = parseObjectJson( aArgumentsJson );
    result.m_Payload = {
        { "kind", toUtf8String( AiSessionOperationKindId(
                            AI_SESSION_OPERATION_KIND::RenderPreview ) ) },
        { "arguments", arguments },
        { "board_mutated", false }
    };

    if( !aPreviewService )
    {
        result.m_Payload["status"] = "preview_render_not_connected";
        result.m_Message = wxS( "Native preview manager is not connected in this layer yet." );
        return result;
    }

    AI_SESSION_PREVIEW_RESULT previewResult =
            aPreviewService->RenderPreview( aSession, aArgumentsJson );

    if( !previewResult.m_Ok )
    {
        result.m_Ok = false;
        result.m_ErrorCode = previewResult.m_ErrorCode.IsEmpty()
                                      ? wxString( wxS( "preview_render_failed" ) )
                                      : previewResult.m_ErrorCode;
        result.m_Message = previewResult.m_Message.IsEmpty()
                                   ? wxString( wxS( "Native preview rendering failed." ) )
                                   : previewResult.m_Message;
        result.m_Payload["status"] = "preview_render_failed";
        result.m_Payload["error_code"] = toUtf8String( result.m_ErrorCode );
        result.m_Payload["message"] = toUtf8String( result.m_Message );
        return result;
    }

    nlohmann::json servicePayload = parseObjectJson( previewResult.m_ResultJson );

    for( auto& [key, value] : servicePayload.items() )
        result.m_Payload[key] = value;

    if( !result.m_Payload.contains( "status" ) )
        result.m_Payload["status"] = "preview_rendered";

    result.m_Payload["preview_id"] = previewResult.m_PreviewId;
    result.m_Payload["rendered_item_count"] = previewResult.m_RenderedItemCount;
    result.m_Payload["board_mutated"] = false;
    result.m_Message = previewResult.m_Message.IsEmpty()
                               ? wxString( wxS( "Session preview rendered." ) )
                               : previewResult.m_Message;
    return result;
}


void clearSessionPreview( AI_SESSION_PREVIEW_SERVICE* aPreviewService, uint64_t aSessionId )
{
    if( aPreviewService && aSessionId != 0 )
        aPreviewService->ClearPreview( aSessionId );
}


void stopSessionPythonWorker( AI_PYTHON_WORKER* aPythonWorker )
{
    if( aPythonWorker )
        aPythonWorker->Cancel();
}


SESSION_OPERATION_QUERY_RESULT runSessionObservationOperation(
        AI_EXECUTION_SESSION& aSession, const AI_PYTHON_OPERATION_REQUEST& aOperation,
        AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        const AI_PROVIDER_REQUEST& aRequest,
        const nlohmann::json* aPythonEventTimeline = nullptr )
{
    SESSION_OPERATION_QUERY_RESULT result;
    const nlohmann::json arguments = parseObjectJson( aOperation.m_ArgumentsJson );
    const nlohmann::json context = contextPayloadJson( aRequest );
    result.m_Payload = {
        { "kind", toUtf8String( AiSessionOperationKindId( aOperation.m_Kind ) ) },
        { "arguments", arguments },
        { "board_mutated", false }
    };

    auto finish = [&]( SESSION_OPERATION_QUERY_RESULT aResult )
    {
        if( aSession.HasOpenStep() )
        {
            AI_SESSION_OPERATION_RECORD record;
            record.m_Kind = aOperation.m_Kind;
            record.m_ArgumentsJson = aOperation.m_ArgumentsJson;
            record.m_ResultJson = fromJson( aResult.m_Payload );

            const AI_SESSION_OPERATION_RECORD& appended =
                    aSession.AppendOperation( std::move( record ) );

            aResult.m_Payload["operation_ids"] =
                    operationIdsJson( std::vector<uint64_t>{ appended.m_Id } );
            aResult.m_Payload["journaled"] = true;
        }
        else
        {
            aResult.m_Payload["journaled"] = false;
        }

        return aResult;
    };

    switch( aOperation.m_Kind )
    {
    case AI_SESSION_OPERATION_KIND::QueryBoardSummary:
        result.m_Payload["status"] = "board_summary";
        result.m_Payload["summary"] =
                parseObjectJson( aSession.ShadowBoard().QueryBoardSummary() );
        return finish( std::move( result ) );

    case AI_SESSION_OPERATION_KIND::QueryItems:
    {
        wxString filterJson = wxS( "{}" );

        if( arguments.contains( "filter" ) && arguments["filter"].is_object() )
            filterJson = fromJson( arguments["filter"] );

        nlohmann::json items = nlohmann::json::array();

        for( const AI_SHADOW_ITEM& item : aSession.ShadowBoard().QueryItems( filterJson ) )
            items.push_back( shadowItemJson( item ) );

        nlohmann::json filter = parseObjectJson( filterJson );

        result.m_Payload["status"] = "items";
        result.m_Payload["filter"] = filter;
        result.m_Payload["items"] = std::move( items );

        if( selectionFilterRequested( filter ) )
            result.m_Payload["selection_revision"] =
                    selectionRevisionJson( aSession, aRequest );

        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryItem:
    {
        result.m_Payload["status"] = "item";

        if( std::optional<AI_SESSION_HANDLE> handle =
                    resolveQueryHandle( aSession, arguments ) )
        {
            if( const AI_SHADOW_ITEM* item = aSession.ShadowBoard().FindItem( *handle ) )
            {
                result.m_Payload["found"] = true;
                result.m_Payload["item"] = shadowItemJson( *item );
                return finish( std::move( result ) );
            }
        }

        result.m_Payload["found"] = false;
        result.m_Payload["item"] = nullptr;
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryUnplacedFootprints:
    {
        std::map<std::string, nlohmann::json> expectedByReference;
        std::map<std::string, nlohmann::json> placedByReference;
        nlohmann::json unplaced = nlohmann::json::array();

        if( context.contains( "visible_objects" ) )
        {
            collectExpectedFootprintsFromContextArray( context["visible_objects"],
                                                       expectedByReference );
        }

        if( context.contains( "selected_objects" ) )
        {
            collectExpectedFootprintsFromContextArray( context["selected_objects"],
                                                       expectedByReference );
        }

        for( const AI_SHADOW_ITEM& item :
             aSession.ShadowBoard().QueryItems( wxS( "{\"type\":\"footprint\"}" ) ) )
        {
            if( std::optional<nlohmann::json> record =
                        placedFootprintRecordFromShadowItem( item ) )
            {
                const std::string reference =
                        jsonStringFieldUtf8( *record, "reference" );

                if( !reference.empty() )
                    placedByReference[reference] = std::move( *record );
            }
        }

        for( const auto& [reference, record] : expectedByReference )
        {
            if( placedByReference.find( reference ) == placedByReference.end() )
                unplaced.push_back( record );
        }

        result.m_Payload["status"] = "unplaced_footprints";
        result.m_Payload["expected_count"] = expectedByReference.size();
        result.m_Payload["placed_count"] = placedByReference.size();
        result.m_Payload["unplaced_count"] = unplaced.size();
        result.m_Payload["expected"] = mapValuesJson( expectedByReference );
        result.m_Payload["placed"] = mapValuesJson( placedByReference );
        result.m_Payload["unplaced"] = std::move( unplaced );
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QuerySelection:
    {
        nlohmann::json selectedObjects =
                context.contains( "selected_objects" ) && context["selected_objects"].is_array()
                        ? context["selected_objects"]
                        : nlohmann::json::array();

        size_t contextSelectedCount =
                context.value( "selected_object_count", static_cast<size_t>( 0 ) );

        if( selectedObjects.is_array() && !selectedObjects.empty() )
            contextSelectedCount = selectedObjects.size();

        nlohmann::json selectedShadowItems = nlohmann::json::array();
        nlohmann::json selectedHandles = nlohmann::json::array();
        size_t selectedGeneratedShadowCount = 0;

        for( const AI_SHADOW_ITEM& item :
             aSession.ShadowBoard().QueryItems( wxS( "{\"selection\":true}" ) ) )
        {
            selectedShadowItems.push_back( shadowItemJson( item ) );
            selectedHandles.push_back( handleJson( item.m_Handle ) );

            const auto seedSourceIt = item.m_Metadata.find( wxS( "seed_source" ) );

            if( seedSourceIt == item.m_Metadata.end()
                || seedSourceIt->second != wxS( "context_snapshot" ) )
            {
                ++selectedGeneratedShadowCount;
            }
        }

        const size_t selectedShadowCount = selectedShadowItems.size();
        result.m_Payload["status"] = "selection";
        result.m_Payload["selected_count"] =
                contextSelectedCount + selectedGeneratedShadowCount;
        result.m_Payload["selected_context_count"] = contextSelectedCount;
        result.m_Payload["selected_shadow_count"] = selectedShadowCount;
        result.m_Payload["selected_generated_shadow_count"] =
                selectedGeneratedShadowCount;
        result.m_Payload["selection_revision"] =
                selectionRevisionJson( aSession, aRequest );
        result.m_Payload["selected_objects"] = std::move( selectedObjects );
        result.m_Payload["selected_shadow_items"] = std::move( selectedShadowItems );
        result.m_Payload["selected_handles"] = std::move( selectedHandles );
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryNets:
    {
        std::set<std::string> nets;
        std::set<std::string> layers;

        if( context.contains( "visible_objects" ) && context["visible_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["visible_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        if( context.contains( "selected_objects" ) && context["selected_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["selected_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        for( const wxString& net : aSession.ShadowBoard().QueryNets() )
            nets.insert( toUtf8String( net ) );

        result.m_Payload["status"] = "nets";
        result.m_Payload["nets"] = stringSetJson( nets );
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryLayers:
    {
        std::set<std::string> nets;
        std::set<std::string> layers;

        if( context.contains( "visible_objects" ) && context["visible_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["visible_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        if( context.contains( "selected_objects" ) && context["selected_objects"].is_array() )
        {
            for( const nlohmann::json& object : context["selected_objects"] )
                collectNetAndLayerHintsFromContextObject( object, nets, layers );
        }

        for( const AI_SHADOW_ITEM& item : aSession.ShadowBoard().QueryItems( wxS( "{}" ) ) )
        {
            if( !item.m_Layer.IsEmpty() )
                layers.insert( toUtf8String( item.m_Layer ) );

            for( const wxString& layer : item.m_Layers )
            {
                if( !layer.IsEmpty() )
                    layers.insert( toUtf8String( layer ) );
            }
        }

        result.m_Payload["status"] = "layers";
        result.m_Payload["layers"] = stringSetJson( layers );
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryDesignRules:
        if( std::optional<nlohmann::json> rules =
                    findNestedObjectByName( context, "design_rules" ) )
        {
            result.m_Payload["status"] = "design_rules";
            result.m_Payload["design_rules"] = *rules;
        }
        else
        {
            result.m_Payload["status"] = "design_rules_unavailable";
            result.m_Payload["design_rules"] = nlohmann::json::object();
            result.m_Payload["message"] =
                    "No design rule snapshot is attached to the current editor context.";
        }

        return finish( std::move( result ) );

    case AI_SESSION_OPERATION_KIND::QueryViewport:
    {
        nlohmann::json viewport = nlohmann::json::object();

        if( std::optional<nlohmann::json> contextViewport =
                    findNestedObjectByName( context, "viewport" ) )
        {
            viewport = *contextViewport;
        }

        result.m_Payload["status"] = "viewport";
        result.m_Payload["viewport"] = std::move( viewport );

        if( context.contains( "tool_state" ) && context["tool_state"].is_object() )
        {
            const nlohmann::json& toolState = context["tool_state"];

            if( toolState.contains( "cursor" ) )
                result.m_Payload["cursor"] = toolState["cursor"];

            if( toolState.contains( "kind" ) )
                result.m_Payload["tool_state_kind"] = toolState["kind"];

            if( toolState.contains( "active_action" ) )
                result.m_Payload["active_action"] = toolState["active_action"];
        }

        if( context.contains( "visual" ) )
            result.m_Payload["visual"] = context["visual"];

        if( context.contains( "version" ) )
            result.m_Payload["version"] = context["version"];

        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::QueryActivityTimeline:
        result.m_Payload["status"] = "activity_timeline";
        result.m_Payload["event_count"] =
                context.value( "recent_activity_count", static_cast<size_t>( 0 ) );
        result.m_Payload["events"] =
                context.contains( "recent_activity" ) && context["recent_activity"].is_array()
                        ? context["recent_activity"]
                        : nlohmann::json::array();
        result.m_Payload["python_events"] =
                aPythonEventTimeline && aPythonEventTimeline->is_array()
                        ? *aPythonEventTimeline
                        : nlohmann::json::array();
        result.m_Payload["python_event_count"] =
                result.m_Payload["python_events"].size();
        result.m_Payload["session_operation_count"] =
                aSession.Journal().Operations().size();
        result.m_Payload["session_operations"] = journalOperationsJson( aSession );
        return finish( std::move( result ) );

    case AI_SESSION_OPERATION_KIND::RenderPreview:
        return finish( renderSessionPreviewOperation( aSession, aPreviewService,
                                                      aOperation.m_ArgumentsJson ) );

    case AI_SESSION_OPERATION_KIND::ObserveStep:
    {
        uint64_t stepId = 0;
        wxString error;

        if( !getRequiredUint64( arguments, "step_id", stepId, error ) )
        {
            result.m_Ok = false;
            result.m_ErrorCode = wxS( "malformed_arguments" );
            result.m_Message = error;
            result.m_Payload["status"] = "malformed_arguments";
            result.m_Payload["error_code"] = toUtf8String( result.m_ErrorCode );
            result.m_Payload["message"] = toUtf8String( result.m_Message );
            return result;
        }

        AI_SESSION_OBSERVATION observation = aSession.ObserveStep( stepId );
        result.m_Payload["status"] = "step_observed";
        result.m_Payload["observation"] = parseObjectJson( observation.AsJsonText() );
        return finish( std::move( result ) );
    }

    case AI_SESSION_OPERATION_KIND::Unknown:
    default:
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "unsupported_operation" );
        result.m_Message = wxString::Format(
                wxS( "Unsupported session observation operation '%s'." ),
                AiSessionOperationKindId( aOperation.m_Kind ) );
        result.m_Payload["status"] = "unsupported_operation";
        result.m_Payload["error_code"] = toUtf8String( result.m_ErrorCode );
        result.m_Payload["message"] = toUtf8String( result.m_Message );
        return finish( std::move( result ) );
    }
}


bool invocationResultHasPendingSessionMutation( const AI_TOOL_INVOCATION_RESULT& aResult )
{
    if( !aResult.m_Allowed || !aResult.m_Executed || aResult.m_ResultJson.IsEmpty() )
        return false;

    const nlohmann::json payload = parseObjectJson( aResult.m_ResultJson );

    if( payload.value( "shadow_board_mutated", false )
        && !payload.value( "board_mutated", false ) )
    {
        return true;
    }

    if( !payload.contains( "operation_results" )
        || !payload["operation_results"].is_array() )
    {
        return false;
    }

    for( const nlohmann::json& operation : payload["operation_results"] )
    {
        if( operation.is_object()
            && operation.value( "shadow_board_mutated", false )
            && !operation.value( "board_mutated", false ) )
        {
            return true;
        }
    }

    return false;
}


wxString toolStatusFromPayload( const wxString& aPayloadJson,
                                const wxString& aFallback )
{
    nlohmann::json payload = parseObjectJson( aPayloadJson );

    if( payload.contains( "status" ) && payload["status"].is_string() )
    {
        return wxString::FromUTF8(
                payload["status"].get_ref<const std::string&>().c_str() );
    }

    return aFallback;
}


wxString jsonToWx( const nlohmann::json& aJson )
{
    const std::string text = aJson.dump();
    return wxString::FromUTF8( text.c_str() );
}


nlohmann::json sessionToolResultSchemaJson()
{
    return {
        { "type", "object" },
        { "required",
          nlohmann::json::array( { "tool", "ok", "status", "effect",
                                   "execution_id", "error_code", "message",
                                   "details", "diagnostics", "state_changed",
                                   "board_changed", "payload" } ) },
        { "properties",
          { { "tool", { { "type", "string" } } },
            { "ok", { { "type", "boolean" } } },
            { "status",
              { { "type", "string" },
                { "enum",
                  nlohmann::json::array( { "success", "no_change",
                                            "partial", "blocked",
                                            "invalid", "conflict",
                                            "failed" } ) } } },
            { "effect",
              { { "type", "string" },
                { "enum",
                  nlohmann::json::array( { "read_only", "live_mutation",
                                            "hidden_mutation",
                                            "runtime_only_promotion",
                                            "no_state_change" } ) } } },
            { "execution_id", { { "type", "integer" } } },
            { "attempt_id", {} },
            { "blocking_state", { { "type", "string" } } },
            { "error_code", { { "type", "string" } } },
            { "message", { { "type", "string" } } },
            { "details", { { "type", "object" } } },
            { "diagnostics", { { "type", "array" } } },
            { "state_changed", { { "type", "boolean" } } },
            { "board_changed", { { "type", "boolean" } } },
            { "payload", { { "type", "object" } } } } }
    };
}


nlohmann::json sessionToolCapabilityFlagsJson( const wxString& aToolName )
{
    if( aToolName == wxS( "kisurf_run_cell" ) )
    {
        return {
            { "kind", "wrapper" },
            { "subtype", "script" },
            { "role", "edit_apply" },
            { "language", "python" },
            { "lowers_to", nlohmann::json::array( { "atomic" } ) },
            { "raw_board_access", false },
            { "direct_publish", false }
        };
    }

    if( aToolName == wxS( "kisurf_run_atomic_operation" ) )
    {
        return {
            { "kind", "atomic" },
            { "role", "edit_apply" },
            { "raw_board_access", false },
            { "direct_publish", false }
        };
    }

    if( aToolName == wxS( "kisurf_run_validation" ) )
    {
        return {
            { "kind", "atomic" },
            { "role", "validation" },
            { "raw_board_access", false },
            { "direct_publish", false }
        };
    }

    return {
        { "kind", "atomic" },
        { "role", "observation" },
        { "raw_board_access", false },
        { "direct_publish", false }
    };
}


nlohmann::json sessionToolTargetRequirementsJson( const wxString& aToolName )
{
    nlohmann::json target = {
        { "editor", "pcb" },
        { "target", "current_board" },
        { "current_board_implicit", true }
    };

    if( aToolName == wxS( "kisurf_run_cell" )
        || aToolName == wxS( "kisurf_run_atomic_operation" ) )
    {
        target["requires_current_board_apply_adapter"] = true;
    }

    return target;
}


nlohmann::json sessionToolPolicyRequirementsJson(
        const wxString& aToolName, AI_TOOL_EFFECT_CLASS aEffectClass )
{
    wxUnusedVar( aToolName );

    if( aEffectClass == AI_TOOL_EFFECT_CLASS::ReadOnly )
    {
        return {
            { "state_policy", "read_only" },
            { "preview_policy", "no_direct_preview_publish" }
        };
    }

    return {
        { "mutation_target", "current_board" },
        { "undo_policy", "one_undo_commit_per_tool_execution" },
        { "preview_policy", "no_chat_preview_accept_gate" },
        { "session_lifecycle", "runtime_managed" }
    };
}


nlohmann::json sessionToolObservabilityMetadataJson(
        const wxString& aToolName, AI_TOOL_EFFECT_CLASS aEffectClass )
{
    return {
        { "trace_kind", "tool_execution" },
        { "records_execution_id", true },
        { "records_tool_call", true },
        { "records_result_envelope", true },
        { "records_board_changed", aEffectClass != AI_TOOL_EFFECT_CLASS::ReadOnly },
        { "source", toUtf8String( aToolName ) }
    };
}


AI_TOOL_EXECUTION_OUTPUT toolOutputFromInvocationResult(
        const AI_TOOL_INVOCATION_RESULT& aResult,
        AI_TOOL_EFFECT_CLASS aEffectClass )
{
    nlohmann::json payload = parseObjectJson( aResult.m_ResultJson );
    const bool inputIsEnvelope =
            payload.contains( "ok" ) && payload["ok"].is_boolean()
            && payload.contains( "status" ) && payload["status"].is_string()
            && payload.contains( "effect" ) && payload.contains( "payload" );

    AI_TOOL_EXECUTION_OUTPUT output;

    if( !inputIsEnvelope )
    {
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "failed" );
        output.m_ErrorCode = wxS( "invalid_delegated_tool_result" );
        output.m_Message =
                wxS( "Session runtime tool returned a non-envelope result." );
        output.m_PayloadJson =
                fromJson( { { "expected_contract", "AI_TOOL_RESULT_ENVELOPE" },
                            { "received_contract", "non_envelope" },
                            { "delegated_tool",
                              toUtf8String( aResult.m_ActionName ) } } );
        output.m_StateChanged = false;
        return output;
    }

    output.m_Succeeded = aResult.m_Allowed && payload["ok"].get<bool>();
    output.m_Status = wxString::FromUTF8(
            payload["status"].get<std::string>().c_str() );
    output.m_Message = aResult.m_Message;
    output.m_ErrorCode = aResult.m_ErrorCode;

    if( output.m_Message.IsEmpty() && payload["message"].is_string() )
    {
        output.m_Message = wxString::FromUTF8(
                payload["message"].get<std::string>().c_str() );
    }

    if( output.m_ErrorCode.IsEmpty() && payload["error_code"].is_string() )
    {
        output.m_ErrorCode = wxString::FromUTF8(
                payload["error_code"].get<std::string>().c_str() );
    }

    output.m_PayloadJson = jsonToWx( payload["payload"] );
    output.m_StateChanged =
            aEffectClass != AI_TOOL_EFFECT_CLASS::ReadOnly
            && payload.value( "state_changed", aResult.m_Executed );

    return output;
}
} // namespace


AI_SESSION_RUNTIME_TOOL::AI_SESSION_RUNTIME_TOOL(
        wxString aName,
        wxString aDescription,
        wxString aParametersSchemaJson,
        AI_TOOL_EFFECT_CLASS aEffectClass,
        AI_TOOL_CALL_HANDLER& aSessionHandler,
        std::set<AI_AGENT_PROFILE_KIND> aProfiles ) :
        m_Name( std::move( aName ) ),
        m_Description( std::move( aDescription ) ),
        m_ParametersSchemaJson( std::move( aParametersSchemaJson ) ),
        m_EffectClass( aEffectClass ),
        m_SessionHandler( aSessionHandler ),
        m_Profiles( std::move( aProfiles ) )
{
}


wxString AI_SESSION_RUNTIME_TOOL::Name() const
{
    return m_Name;
}


wxString AI_SESSION_RUNTIME_TOOL::Description() const
{
    return m_Description;
}


wxString AI_SESSION_RUNTIME_TOOL::ParametersSchemaJson() const
{
    return m_ParametersSchemaJson;
}


wxString AI_SESSION_RUNTIME_TOOL::ResultSchemaJson() const
{
    return jsonToWx( sessionToolResultSchemaJson() );
}


AI_TOOL_EFFECT_CLASS AI_SESSION_RUNTIME_TOOL::EffectClass() const
{
    return m_EffectClass;
}


wxString AI_SESSION_RUNTIME_TOOL::CapabilityFlagsJson() const
{
    return jsonToWx( sessionToolCapabilityFlagsJson( m_Name ) );
}


wxString AI_SESSION_RUNTIME_TOOL::TargetRequirementsJson() const
{
    return jsonToWx( sessionToolTargetRequirementsJson( m_Name ) );
}


wxString AI_SESSION_RUNTIME_TOOL::PolicyRequirementsJson() const
{
    return jsonToWx( sessionToolPolicyRequirementsJson( m_Name, m_EffectClass ) );
}


wxString AI_SESSION_RUNTIME_TOOL::ObservabilityMetadataJson() const
{
    return jsonToWx(
            sessionToolObservabilityMetadataJson( m_Name, m_EffectClass ) );
}


bool AI_SESSION_RUNTIME_TOOL::SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const
{
    return m_Profiles.empty() || m_Profiles.find( aProfile ) != m_Profiles.end();
}


AI_TOOL_EXECUTION_OUTPUT AI_SESSION_RUNTIME_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    AI_TOOL_CALL_RECORD toolCall = aContext.m_ToolCall;
    toolCall.m_ToolName = m_Name;
    toolCall.m_ArgumentsJson = fromJson( aArguments );

    AI_TOOL_INVOCATION_RESULT delegated =
            m_SessionHandler.HandleToolCall( aContext.m_Request, toolCall );

    return toolOutputFromInvocationResult( delegated, m_EffectClass );
}


void RegisterChatSessionRuntimeTools(
        AI_TOOL_REGISTRY& aRegistry,
        AI_TOOL_CALL_HANDLER& aSessionHandler )
{
    const std::set<AI_AGENT_PROFILE_KIND> chatOnly =
            { AI_AGENT_PROFILE_KIND::Chat };

    struct TOOL_SPEC
    {
        wxString             m_Name;
        wxString             m_Description;
        AI_TOOL_EFFECT_CLASS m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    };

    const std::vector<TOOL_SPEC> tools =
            { { wxS( "kisurf_run_cell" ),
                wxS( "Execute Python code through the shared KiSurf script "
                     "runtime on the current board. The script entry object is "
                     "session; use SDK methods such as session.create_via(...), "
                     "session.create_track_segment(...), "
                     "session.create_track_polyline(...), session.move_items(...), "
                     "session.delete_items(...), session.query_items(...), and "
                     "session.query_board_summary(). Use the tool's queries[] "
                     "argument to prefetch current-board facts before Python "
                     "execution when the script needs query results for loops, "
                     "sorting, or batch planning. Without queries[] or "
                     "preloaded_facts, a "
                     "script query helper emits an operation; with preloaded_facts "
                     "copied from a prior observation tool result, query helpers "
                     "can synchronously return matching facts for Python sorting, "
                     "loops, and batch planning. The script lowers to typed "
                     "atomic operations and one tool execution becomes one normal "
                     "KiCad undo step." ),
                AI_TOOL_EFFECT_CLASS::LiveMutation },
              { wxS( "kisurf_run_atomic_operation" ),
                wxS( "Run one typed atomic operation on the current board." ),
                AI_TOOL_EFFECT_CLASS::LiveMutation },
              { wxS( "kisurf_query_board_summary" ),
                wxS( "Query the current board summary." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_items" ),
                wxS( "Query current-board items." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_item" ),
                wxS( "Query one current-board item." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_unplaced_footprints" ),
                wxS( "Query placed and unplaced footprint references." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_selection" ),
                wxS( "Query the current editor selection." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_nets" ),
                wxS( "Query current board nets." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_layers" ),
                wxS( "Query current board layers." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_design_rules" ),
                wxS( "Query current design-rule context." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_viewport" ),
                wxS( "Query current viewport metadata." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_query_activity_timeline" ),
                wxS( "Query recent activity timeline entries." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly },
              { wxS( "kisurf_run_validation" ),
                wxS( "Run typed validation against current-board context." ),
                AI_TOOL_EFFECT_CLASS::ReadOnly } };

    for( const TOOL_SPEC& tool : tools )
    {
        aRegistry.Register( std::make_unique<AI_SESSION_RUNTIME_TOOL>(
                tool.m_Name, tool.m_Description,
                fromJson( expectedSessionArgumentsJson( tool.m_Name ) ),
                tool.m_EffectClass, aSessionHandler, chatOnly ) );
    }
}


AI_SESSION_TOOL_CALL_HANDLER::AI_SESSION_TOOL_CALL_HANDLER(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker ) :
        m_PythonWorker( std::move( aPythonWorker ) )
{
}


AI_SESSION_TOOL_CALL_HANDLER::AI_SESSION_TOOL_CALL_HANDLER(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker,
        AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter ) :
        m_PythonWorker( std::move( aPythonWorker ) ),
        m_AcceptAdapter( aAcceptAdapter )
{
}


AI_SESSION_TOOL_CALL_HANDLER::AI_SESSION_TOOL_CALL_HANDLER(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker,
        AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter,
        AI_SESSION_PREVIEW_SERVICE* aPreviewService ) :
        m_PythonWorker( std::move( aPythonWorker ) ),
        m_AcceptAdapter( aAcceptAdapter ),
        m_PreviewService( aPreviewService )
{
}


AI_SESSION_TOOL_CALL_HANDLER::AI_SESSION_TOOL_CALL_HANDLER(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker,
        AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter,
        AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        AI_SESSION_SHADOW_BOARD_SEEDER* aShadowBoardSeeder ) :
        m_PythonWorker( std::move( aPythonWorker ) ),
        m_AcceptAdapter( aAcceptAdapter ),
        m_PreviewService( aPreviewService ),
        m_ShadowBoardSeeder( aShadowBoardSeeder )
{
}


AI_SESSION_TOOL_CALL_HANDLER::AI_SESSION_TOOL_CALL_HANDLER(
        std::unique_ptr<AI_PYTHON_WORKER> aPythonWorker,
        AI_ACCEPT_APPLY_ADAPTER* aAcceptAdapter,
        AI_SESSION_PREVIEW_SERVICE* aPreviewService,
        AI_SESSION_SHADOW_BOARD_SEEDER* aShadowBoardSeeder,
        AI_SESSION_VALIDATION_SERVICE* aValidationService ) :
        m_PythonWorker( std::move( aPythonWorker ) ),
        m_AcceptAdapter( aAcceptAdapter ),
        m_PreviewService( aPreviewService ),
        m_ShadowBoardSeeder( aShadowBoardSeeder ),
        m_ValidationService( aValidationService )
{
}


void AI_SESSION_TOOL_CALL_HANDLER::clearActiveSessionState( bool aStopPythonWorker )
{
    if( m_Session )
        clearSessionPreview( m_PreviewService, m_Session->SessionId() );

    clearPreviewState();

    if( aStopPythonWorker )
        stopSessionPythonWorker( m_PythonWorker.get() );

    m_Session.reset();
    m_ShadowBoardSeeded = false;
    m_SessionOpenContextSnapshot = AI_CONTEXT_SNAPSHOT();
}


bool AI_SESSION_TOOL_CALL_HANDLER::chatDirectMutationAlreadyApplied(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        AI_SESSION_OPERATION_KIND aKind,
        const nlohmann::json& aArguments,
        std::string& aSignature )
{
    const uint64_t requestKey = chatDirectMutationRequestKey( aRequest, aToolCall );

    if( requestKey == 0 )
        return false;

    if( m_ChatDirectMutationRequestId != requestKey )
    {
        m_ChatDirectMutationRequestId = requestKey;
        m_ChatDirectMutationSignatures.clear();
    }

    aSignature = chatDirectMutationSignature( aKind, aArguments );
    return m_ChatDirectMutationSignatures.find( aSignature )
           != m_ChatDirectMutationSignatures.end();
}


void AI_SESSION_TOOL_CALL_HANDLER::rememberChatDirectMutation(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        AI_SESSION_OPERATION_KIND aKind,
        const nlohmann::json& aArguments )
{
    const uint64_t requestKey = chatDirectMutationRequestKey( aRequest, aToolCall );

    if( requestKey == 0 )
        return;

    if( m_ChatDirectMutationRequestId != requestKey )
    {
        m_ChatDirectMutationRequestId = requestKey;
        m_ChatDirectMutationSignatures.clear();
    }

    m_ChatDirectMutationSignatures.insert(
            chatDirectMutationSignature( aKind, aArguments ) );
}


AI_TOOL_INVOCATION_RESULT AI_SESSION_TOOL_CALL_HANDLER::maybeApplyDirectLiveMutation(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        AI_TOOL_INVOCATION_RESULT aResult )
{
    if( !m_DirectLiveApplyAfterMutation || !m_Session )
    {
        return aResult;
    }

    if( !invocationResultHasPendingSessionMutation( aResult ) )
    {
        nlohmann::json payload = parseObjectJson( aResult.m_ResultJson );
        sanitizeChatLiveJson( payload );
        clearActiveSessionState( true );
        aResult.m_ResultJson = resultJson( aResult, std::move( payload ) );
        return aResult;
    }

    if( !m_AcceptAdapter )
    {
        nlohmann::json payload = parseObjectJson( aResult.m_ResultJson );

        clearActiveSessionState( true );

        aResult.m_Allowed = false;
        aResult.m_Executed = false;
        aResult.m_ErrorCode = wxS( "current_board_apply_unavailable" );
        aResult.m_Message =
                wxS( "Chat current-board mutation cannot be applied because no "
                     "current-board apply adapter is configured." );

        payload.erase( "session" );
        payload.erase( "shadow_board_mutated" );
        payload["status"] = "current_board_apply_unavailable";
        payload["mode"] = "chat_direct";
        payload["board_mutated"] = false;
        payload["current_board_apply"] = {
            { "status", "unavailable" },
            { "error_code", "current_board_apply_unavailable" },
            { "message",
              "No current-board apply adapter is configured for this editor." }
        };
        payload["valid_tools"] = chatDirectToolNamesJson();
        payload["expected_arguments"] =
                expectedSessionArgumentsJson( aToolCall.m_ToolName );
        payload["created_handles"] = nlohmann::json::array();
        payload["resolved_handles"] = nlohmann::json::array();

        sanitizeChatLiveJson( payload );
        aResult.m_ResultJson = resultJson( aResult, std::move( payload ) );
        return aResult;
    }

    AI_ACCEPT_APPLY_RESULT applyResult =
            AI_ACCEPT_APPLIER::ApplyDirectLive( *m_Session, *m_AcceptAdapter );

    nlohmann::json payload = parseObjectJson( aResult.m_ResultJson );
    payload.erase( "session" );
    payload.erase( "shadow_board_mutated" );
    payload["current_board_apply"] = {
        { "applied_operation_count", applyResult.m_AppliedOperationCount }
    };

    if( !applyResult.m_Ok )
    {
        aResult.m_Allowed = false;
        aResult.m_Executed = false;
        aResult.m_ErrorCode = applyResult.m_ErrorCode;
        aResult.m_Message = applyResult.m_Message.IsEmpty()
                                     ? wxString( wxS( "Current-board apply failed." ) )
                                     : applyResult.m_Message;
        payload["status"] = "current_board_apply_failed";
        payload["board_mutated"] = false;
        payload["current_board_apply"]["status"] = "failed";
        payload["current_board_apply"]["error_code"] =
                toUtf8String( applyResult.m_ErrorCode );
        payload["current_board_apply"]["message"] =
                toUtf8String( applyResult.m_Message );
        sanitizeChatLiveJson( payload );
        aResult.m_ResultJson = resultJson( aResult, std::move( payload ) );
        return aResult;
    }

    nlohmann::json staleHandles = nlohmann::json::object();

    if( payload.contains( "created_handles" ) )
        staleHandles["created_handles"] = payload["created_handles"];

    if( payload.contains( "resolved_handles" ) )
        staleHandles["resolved_handles"] = payload["resolved_handles"];

    nlohmann::json aliases = nlohmann::json::array();

    if( payload.contains( "arguments" ) && payload["arguments"].is_object()
        && payload["arguments"].contains( "alias" )
        && payload["arguments"]["alias"].is_string() )
    {
        aliases.push_back( payload["arguments"]["alias"] );
    }

    auto collectAliases = [&aliases]( const nlohmann::json& aHandles )
    {
        if( !aHandles.is_array() )
            return;

        for( const nlohmann::json& handle : aHandles )
        {
            if( handle.is_object() && handle.contains( "alias" )
                && handle["alias"].is_string()
                && !handle["alias"].get<std::string>().empty() )
            {
                const std::string alias = handle["alias"].get<std::string>();

                if( std::find( aliases.begin(), aliases.end(), alias )
                    == aliases.end() )
                {
                    aliases.push_back( alias );
                }
            }
        }
    };

    collectAliases( staleHandles.value( "created_handles",
                                        nlohmann::json::array() ) );
    collectAliases( staleHandles.value( "resolved_handles",
                                        nlohmann::json::array() ) );

    clearActiveSessionState( true );

    size_t resolvedItemCount = 0;

    if( staleHandles.contains( "resolved_handles" )
        && staleHandles["resolved_handles"].is_array() )
    {
        resolvedItemCount = staleHandles["resolved_handles"].size();
    }

    payload["board_mutated"] = applyResult.m_BoardMutated;
    payload["current_board_apply"]["status"] = "applied";
    payload["current_board_apply"]["board_mutated"] = applyResult.m_BoardMutated;
    payload["aliases"] = aliases;
    payload["resolved_item_count"] = resolvedItemCount;
    payload["current_board_reference_policy"] = {
        { "handles_in_this_result_reusable", false },
        { "cleared_handle_fields",
          nlohmann::json::array( { "created_handles", "resolved_handles" } ) }
    };

    payload["created_handles"] = nlohmann::json::array();
    payload["resolved_handles"] = nlohmann::json::array();
    payload.erase( "handle_lifecycle" );
    payload.erase( "session" );
    payload.erase( "shadow_board_mutated" );
    aResult.m_Message = applyResult.m_Message.IsEmpty()
                                ? wxString( wxS( "Applied directly to the current board." ) )
                                : applyResult.m_Message;
    sanitizeChatLiveJson( payload );
    aResult.m_ResultJson = resultJson( aResult, std::move( payload ) );
    return aResult;
}


void AI_SESSION_TOOL_CALL_HANDLER::rememberCheckpointPreviewState(
        uint64_t aCheckpointId )
{
    m_CheckpointPreviewStates[aCheckpointId] = m_CurrentPreviewState;
}


void AI_SESSION_TOOL_CALL_HANDLER::rememberRenderedPreview(
        const wxString& aArgumentsJson )
{
    if( !m_PreviewService )
        return;

    m_CurrentPreviewState.m_HasPreview = true;
    m_CurrentPreviewState.m_ArgumentsJson =
            aArgumentsJson.IsEmpty() ? wxString( wxS( "{}" ) ) : aArgumentsJson;
}


nlohmann::json AI_SESSION_TOOL_CALL_HANDLER::restorePreviewForCheckpoint(
        uint64_t aCheckpointId )
{
    nlohmann::json payload = {
        { "preview_restored", false },
        { "preview", nlohmann::json::object() }
    };

    if( !m_Session )
        return payload;

    clearSessionPreview( m_PreviewService, m_Session->SessionId() );

    const auto stateIt = m_CheckpointPreviewStates.find( aCheckpointId );

    if( stateIt == m_CheckpointPreviewStates.end() || !stateIt->second.m_HasPreview
        || !m_PreviewService )
    {
        m_CurrentPreviewState = PREVIEW_RESTORE_STATE();
        return payload;
    }

    SESSION_OPERATION_QUERY_RESULT previewResult =
            renderSessionPreviewOperation( *m_Session, m_PreviewService,
                                           stateIt->second.m_ArgumentsJson );

    payload["preview"] = previewResult.m_Payload;

    if( previewResult.m_Ok )
    {
        m_CurrentPreviewState = stateIt->second;
        payload["preview_restored"] = true;
    }
    else
    {
        m_CurrentPreviewState = PREVIEW_RESTORE_STATE();
        payload["preview_restore_failed"] = true;
        payload["preview_restore_error_code"] =
                toUtf8String( previewResult.m_ErrorCode );
        payload["preview_restore_message"] =
                toUtf8String( previewResult.m_Message );
    }

    return payload;
}


void AI_SESSION_TOOL_CALL_HANDLER::clearPreviewState()
{
    m_CurrentPreviewState = PREVIEW_RESTORE_STATE();
    m_CheckpointPreviewStates.clear();
}


void AI_SESSION_TOOL_CALL_HANDLER::beginPythonEventCapture( const wxString& aCellId )
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );
    m_ActivePythonEventCellId = aCellId;
    m_CurrentPythonEvents.clear();
}


void AI_SESSION_TOOL_CALL_HANDLER::finishPythonEventCapture()
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );
    m_ActivePythonEventCellId.clear();
}


void AI_SESSION_TOOL_CALL_HANDLER::OnPythonEvent( const AI_PYTHON_EVENT& aEvent )
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );

    RECORDED_PYTHON_EVENT recorded;
    recorded.m_Sequence = m_NextPythonEventSequence++;
    recorded.m_CellId = m_ActivePythonEventCellId;
    recorded.m_Source = wxS( "stream" );
    recorded.m_Event = aEvent;
    m_PythonEventTimeline.push_back( recorded );
    m_CurrentPythonEvents.push_back( std::move( recorded ) );
}


void AI_SESSION_TOOL_CALL_HANDLER::recordPythonCellResultEvents(
        const wxString& aCellId, const std::vector<AI_PYTHON_EVENT>& aEvents )
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );

    for( const AI_PYTHON_EVENT& event : aEvents )
    {
        const bool alreadyRecorded =
                std::any_of( m_CurrentPythonEvents.begin(), m_CurrentPythonEvents.end(),
                             [&]( const RECORDED_PYTHON_EVENT& aRecorded )
                             {
                                 return aRecorded.m_CellId == aCellId
                                        && samePythonEvent( aRecorded.m_Event, event );
                             } );

        if( alreadyRecorded )
            continue;

        RECORDED_PYTHON_EVENT recorded;
        recorded.m_Sequence = m_NextPythonEventSequence++;
        recorded.m_CellId = aCellId;
        recorded.m_Source = wxS( "cell_result" );
        recorded.m_Event = event;
        m_PythonEventTimeline.push_back( recorded );
        m_CurrentPythonEvents.push_back( std::move( recorded ) );
    }
}


nlohmann::json AI_SESSION_TOOL_CALL_HANDLER::currentPythonEventsJson() const
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );
    nlohmann::json events = nlohmann::json::array();

    for( const RECORDED_PYTHON_EVENT& recorded : m_CurrentPythonEvents )
    {
        nlohmann::json event = pythonEventJson( recorded.m_Event );
        event["sequence"] = recorded.m_Sequence;
        event["cell_id"] = toUtf8String( recorded.m_CellId );
        event["source"] = toUtf8String( recorded.m_Source );
        events.push_back( std::move( event ) );
    }

    return events;
}


nlohmann::json AI_SESSION_TOOL_CALL_HANDLER::pythonEventTimelineJson() const
{
    std::lock_guard<std::mutex> lock( m_PythonEventMutex );
    nlohmann::json events = nlohmann::json::array();

    for( const RECORDED_PYTHON_EVENT& recorded : m_PythonEventTimeline )
    {
        nlohmann::json event = pythonEventJson( recorded.m_Event );
        event["sequence"] = recorded.m_Sequence;
        event["cell_id"] = toUtf8String( recorded.m_CellId );
        event["source"] = toUtf8String( recorded.m_Source );
        events.push_back( std::move( event ) );
    }

    return events;
}


AI_TOOL_INVOCATION_RESULT AI_SESSION_TOOL_CALL_HANDLER::HandleToolCall(
        const AI_PROVIDER_REQUEST& aRequest, const AI_TOOL_CALL_RECORD& aToolCall )
{
    SCOPE_EXIT directLiveCleanup(
            [this]()
            {
                if( m_DirectLiveApplyAfterMutation )
                    clearActiveSessionState( false );
            } );

    auto deniedForMode =
            [this, &aRequest, &aToolCall]( const wxString& aErrorCode,
                                           const wxString& aMessage )
                    -> AI_TOOL_INVOCATION_RESULT
            {
                if( m_DirectLiveApplyAfterMutation )
                {
                    return deniedChatDirectResult( aRequest, aToolCall,
                                                   aErrorCode, aMessage );
                }

                return deniedResult( aRequest, aToolCall, aErrorCode,
                                     aMessage );
            };

    if( !isSessionTool( aToolCall.m_ToolName ) )
    {
        return deniedForMode( wxS( "unknown_tool" ),
                              wxS( "Tool is not an AI execution session tool." ) );
    }

    if( m_DirectLiveApplyAfterMutation && !isChatDirectTool( aToolCall.m_ToolName ) )
    {
        return deniedChatDirectResult(
                aRequest, aToolCall, wxS( "tool_not_available_in_chat_direct_mode" ),
                wxS( "Chat Agent uses current-board tools directly. Session lifecycle, "
                     "preview, accept, reject, checkpoint, and rollback tools are "
                     "reserved for Next Action or explicit session runtimes." ) );
    }

    nlohmann::json arguments;

    try
    {
        const std::string text = toUtf8String( aToolCall.m_ArgumentsJson );
        arguments = text.empty() ? nlohmann::json::object() : nlohmann::json::parse( text );
    }
    catch( const std::exception& e )
    {
        return deniedForMode( wxS( "malformed_arguments" ),
                              wxString::FromUTF8( e.what() ) );
    }

    if( !arguments.is_object() )
    {
        return deniedForMode( wxS( "malformed_arguments" ),
                              wxS( "Tool call arguments must be an object." ) );
    }

    if( m_DirectLiveApplyAfterMutation
        && chatDirectBoundaryArgumentRequested( arguments ) )
    {
        return deniedChatDirectResult(
                aRequest, aToolCall, wxS( "chat_direct_boundary_argument" ),
                wxS( "Chat current-board tools do not accept session/live-board "
                     "boundary arguments. The current board is implicit." ) );
    }

    AI_CURRENT_BOARD_TOOL_ADAPTER* currentBoardAdapter =
            m_DirectLiveApplyAfterMutation && m_AcceptAdapter
                    ? dynamic_cast<AI_CURRENT_BOARD_TOOL_ADAPTER*>( m_AcceptAdapter )
                    : nullptr;

    auto currentBoardInvocationResult =
            [&]( AI_CURRENT_BOARD_TOOL_RESULT aCurrentBoardResult )
                    -> AI_TOOL_INVOCATION_RESULT
            {
                nlohmann::json payload =
                        parseObjectJson( aCurrentBoardResult.m_ResultJson );
                sanitizeChatLiveJson( payload );

                if( !aCurrentBoardResult.m_Ok )
                {
                    return deniedChatDirectResult(
                            aRequest, aToolCall,
                            aCurrentBoardResult.m_ErrorCode.IsEmpty()
                                    ? wxString( wxS( "current_board_tool_failed" ) )
                                    : aCurrentBoardResult.m_ErrorCode,
                            aCurrentBoardResult.m_Message, std::move( payload ) );
                }

                if( aToolCall.m_ToolName == wxS( "kisurf_run_atomic_operation" ) )
                {
                    if( !payload.contains( "created_items" )
                        || !payload["created_items"].is_array() )
                    {
                        payload["created_items"] = nlohmann::json::array();
                    }

                    if( !payload.contains( "resolved_items" )
                        || !payload["resolved_items"].is_array() )
                    {
                        payload["resolved_items"] = nlohmann::json::array();
                    }

                    if( !payload.contains( "current_board_apply" )
                        || !payload["current_board_apply"].is_object() )
                    {
                        payload["current_board_apply"] = {
                            { "status", aCurrentBoardResult.m_Executed
                                                ? "applied"
                                                : "not_executed" },
                            { "applied_operation_count",
                              aCurrentBoardResult.m_Executed ? 1 : 0 }
                        };
                    }

                    nlohmann::json aliases = payload.value(
                            "aliases", nlohmann::json::array() );

                    if( !aliases.is_array() )
                        aliases = nlohmann::json::array();

                    auto addAlias =
                            [&aliases]( const nlohmann::json& aAlias )
                            {
                                if( !aAlias.is_string()
                                    || aAlias.get_ref<const std::string&>().empty() )
                                {
                                    return;
                                }

                                const std::string alias =
                                        aAlias.get_ref<const std::string&>();

                                if( std::find( aliases.begin(), aliases.end(),
                                               alias ) == aliases.end() )
                                {
                                    aliases.push_back( alias );
                                }
                            };

                    if( payload.contains( "arguments" )
                        && payload["arguments"].is_object()
                        && payload["arguments"].contains( "alias" ) )
                    {
                        addAlias( payload["arguments"]["alias"] );
                    }

                    auto collectItemAliases =
                            [&addAlias]( const nlohmann::json& aItems )
                            {
                                if( !aItems.is_array() )
                                    return;

                                for( const nlohmann::json& item : aItems )
                                {
                                    if( item.is_object()
                                        && item.contains( "alias" ) )
                                    {
                                        addAlias( item["alias"] );
                                    }
                                }
                            };

                    collectItemAliases( payload["created_items"] );
                    collectItemAliases( payload["resolved_items"] );
                    payload["aliases"] = aliases;

                    if( !payload.contains( "current_board_reference_policy" ) )
                    {
                        payload["current_board_reference_policy"] = {
                            { "handles_in_this_result_reusable", true }
                        };
                    }
                }

                return allowedResult( aRequest, aToolCall,
                                      aCurrentBoardResult.m_Executed,
                                      aCurrentBoardResult.m_Message,
                                      std::move( payload ) );
            };

    if( m_DirectLiveApplyAfterMutation
        && isChatDirectContextObservationTool( aToolCall.m_ToolName ) )
    {
        nlohmann::json payload =
                chatDirectContextObservationPayload( aRequest,
                                                     aToolCall.m_ToolName );
        sanitizeChatLiveJson( payload );
        return allowedResult( aRequest, aToolCall, false,
                              wxS( "Context observation returned." ),
                              std::move( payload ) );
    }

    if( m_DirectLiveApplyAfterMutation && !currentBoardAdapter
        && chatDirectToolRequiresCurrentBoardAdapter( aToolCall.m_ToolName ) )
    {
        return deniedChatDirectResult(
                aRequest, aToolCall, wxS( "current_board_tool_unavailable" ),
                wxS( "Chat current-board tools require an editor adapter that "
                     "exposes current-board query and mutation operations." ),
                { { "status", "current_board_tool_unavailable" },
                  { "mode", "chat_direct" },
                  { "board_mutated", false },
                  { "current_board_apply",
                    { { "status", "unavailable" },
                      { "error_code", "current_board_tool_unavailable" },
                      { "message",
                        "No current-board tool adapter is configured for this "
                        "editor." } } },
                  { "valid_tools", chatDirectToolNamesJson() },
                  { "expected_arguments",
                    expectedSessionArgumentsJson( aToolCall.m_ToolName ) } } );
    }

    if( currentBoardAdapter )
    {
        if( aToolCall.m_ToolName == wxS( "kisurf_query_board_summary" ) )
            return currentBoardInvocationResult(
                    currentBoardAdapter->QueryCurrentBoardSummary() );

        if( aToolCall.m_ToolName == wxS( "kisurf_query_items" ) )
        {
            nlohmann::json filter = queryItemsFilterFromArguments( arguments );

            return currentBoardInvocationResult(
                    currentBoardAdapter->QueryCurrentBoardItems( fromJson( filter ) ) );
        }

        if( aToolCall.m_ToolName == wxS( "kisurf_query_item" ) )
        {
            nlohmann::json filter = nlohmann::json::object();

            if( arguments.contains( "alias" ) && arguments["alias"].is_string() )
                filter["alias"] = arguments["alias"];

            if( arguments.contains( "handle" ) )
                filter["handle"] = arguments["handle"];

            AI_CURRENT_BOARD_TOOL_RESULT queryResult =
                    currentBoardAdapter->QueryCurrentBoardItems( fromJson( filter ) );
            nlohmann::json payload = parseObjectJson( queryResult.m_ResultJson );

            if( queryResult.m_Ok )
            {
                const bool found = payload.contains( "items" )
                                   && payload["items"].is_array()
                                   && !payload["items"].empty();
                payload["status"] = found ? "item" : "item_not_found";
                payload["item"] = found ? payload["items"].front()
                                         : nlohmann::json::object();
                payload["board_mutated"] = false;

                if( !found )
                {
                    queryResult.m_Ok = false;
                    queryResult.m_ErrorCode = wxS( "invalid_handle" );
                    queryResult.m_Message =
                            wxS( "No current-board item matched the handle or alias." );
                }

                queryResult.m_ResultJson = fromJson( payload );
            }

            return currentBoardInvocationResult( std::move( queryResult ) );
        }

        if( aToolCall.m_ToolName == wxS( "kisurf_query_nets" ) )
            return currentBoardInvocationResult(
                    currentBoardAdapter->QueryCurrentBoardNets() );

        if( aToolCall.m_ToolName == wxS( "kisurf_run_validation" ) )
        {
            wxString argumentError;

            if( !validateRunValidationArguments( arguments, argumentError ) )
            {
                return deniedChatDirectResult(
                        aRequest, aToolCall, wxS( "malformed_arguments" ),
                        argumentError );
            }

            AI_CURRENT_BOARD_TOOL_RESULT currentBoardResult =
                    currentBoardAdapter->RunCurrentBoardAtomicOperation(
                            AI_SESSION_OPERATION_KIND::RunValidation,
                            fromJson( arguments ) );

            if( currentBoardResult.m_Ok )
            {
                nlohmann::json payload =
                        parseObjectJson( currentBoardResult.m_ResultJson );

                if( !payload.contains( "validation" )
                    || !payload["validation"].is_object() )
                {
                    payload["validation"] = nlohmann::json::object();
                }

                nlohmann::json& validation = payload["validation"];

                if( !validation.contains( "scope" ) )
                    validation["scope"] = stringFieldOr( arguments, "scope", "current_board" );

                if( !validation.contains( "level" ) )
                    validation["level"] = stringFieldOr( arguments, "level", "geometry" );

                if( !validation.contains( "issues" )
                    || !validation["issues"].is_array() )
                {
                    validation["issues"] = nlohmann::json::array();
                }

                if( !validation.contains( "warnings" )
                    || !validation["warnings"].is_array() )
                {
                    validation["warnings"] = nlohmann::json::array();
                }

                if( !validation.contains( "issue_count" ) )
                    validation["issue_count"] = validation["issues"].size();

                currentBoardResult.m_ResultJson = fromJson( payload );

                if( m_ValidationService )
                {
                    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
                    options.m_SessionId = m_NextSessionId++;
                    options.m_EditorKind = effectiveEditorKind( aRequest );
                    options.m_ContextVersion = effectiveContextVersion( aRequest );
                    options.m_BoardId = defaultBoardId( options.m_EditorKind );
                    options.m_BaseHash = contextBaseHash( aRequest );

                    AI_EXECUTION_SESSION validationSession( std::move( options ) );
                    AI_SESSION_VALIDATION_RESULT validationResult =
                            m_ValidationService->RunValidation(
                                    validationSession, fromJson( arguments ),
                                    currentBoardResult.m_ResultJson );

                    if( !validationResult.m_ResultJson.IsEmpty() )
                        currentBoardResult.m_ResultJson = validationResult.m_ResultJson;

                    if( !validationResult.m_Message.IsEmpty() )
                        currentBoardResult.m_Message = validationResult.m_Message;

                    if( !validationResult.m_Ok )
                    {
                        return deniedChatDirectResult(
                                aRequest, aToolCall,
                                validationResult.m_ErrorCode.IsEmpty()
                                        ? wxString( wxS( "validation_failed" ) )
                                        : validationResult.m_ErrorCode,
                                validationResult.m_Message.IsEmpty()
                                        ? wxString( wxS( "Current-board validation failed." ) )
                                        : validationResult.m_Message,
                                parseObjectJson( currentBoardResult.m_ResultJson ) );
                    }
                }
            }

            return currentBoardInvocationResult( std::move( currentBoardResult ) );
        }

        if( aToolCall.m_ToolName == wxS( "kisurf_run_atomic_operation" ) )
        {
            if( !arguments.contains( "kind" ) || !arguments["kind"].is_string()
                || !arguments.contains( "arguments" )
                || !arguments["arguments"].is_object() )
            {
                return deniedChatDirectResult(
                        aRequest, aToolCall, wxS( "malformed_arguments" ),
                        wxS( "kisurf_run_atomic_operation requires kind and "
                             "arguments object." ) );
            }

            const std::string kindName =
                    arguments["kind"].get_ref<const std::string&>();
            const AI_SESSION_OPERATION_KIND operationKind =
                    operationKindForAtomicOperationId( kindName );

            if( operationKind == AI_SESSION_OPERATION_KIND::Unknown )
            {
                return deniedChatDirectResult(
                        aRequest, aToolCall, wxS( "unsupported_operation_kind" ),
                        wxString::Format( wxS( "Unsupported atomic operation kind '%s'." ),
                                          wxString::FromUTF8( kindName.c_str() ) ) );
            }

            nlohmann::json operationArguments = arguments["arguments"];

            for( const char* selectorKey :
                 { "handles", "handle", "items", "item", "alias", "filter" } )
            {
                if( arguments.contains( selectorKey )
                    && !operationArguments.contains( selectorKey ) )
                {
                    operationArguments[selectorKey] = arguments[selectorKey];
                }
            }

            if( auto blocked = blockedChatDirectDestructiveOperation(
                        aRequest, aToolCall, operationKind, operationArguments ) )
            {
                return *blocked;
            }

            if( isMutationOperation( operationKind ) )
            {
                std::string mutationSignature;

                if( chatDirectMutationAlreadyApplied(
                            aRequest, aToolCall, operationKind, operationArguments,
                            mutationSignature ) )
                {
                    return blockedChatDirectDuplicateMutation(
                            aRequest, aToolCall, operationKind, operationArguments,
                            mutationSignature );
                }
            }

            AI_CURRENT_BOARD_TOOL_RESULT currentBoardResult =
                    currentBoardAdapter->RunCurrentBoardAtomicOperation(
                            operationKind, fromJson( operationArguments ) );

            if( currentBoardResult.m_Ok && currentBoardResult.m_Executed
                && isMutationOperation( operationKind ) )
            {
                rememberChatDirectMutation(
                        aRequest, aToolCall, operationKind, operationArguments );
            }

            return currentBoardInvocationResult( currentBoardResult );
        }
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_open_session" ) )
    {
        if( m_Session && m_Session->Status() == AI_EXECUTION_SESSION_STATUS::Open )
        {
            return deniedForMode( wxS( "session_already_open" ),
                                 wxS( "Only one active AI execution session is allowed." ) );
        }

        wxString boardId = optionalString( arguments, "board_id" );
        wxString baseHash = optionalString( arguments, "base_hash" );

        AI_EXECUTION_SESSION& session = openSessionFromRequest(
                aRequest, boardId, baseHash.IsEmpty() ? contextBaseHash( aRequest ) : baseHash );

        return allowedResult( aRequest, aToolCall, true, wxS( "AI session opened." ),
                              { { "status", "session_open" },
                                { "session", sessionJson( session ) },
                                { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_run_cell" ) )
    {
        if( !arguments.contains( "cell_text" ) || !arguments["cell_text"].is_string()
            || arguments["cell_text"].get_ref<const std::string&>().empty() )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 wxS( "kisurf_run_cell requires non-empty cell_text." ) );
        }

        uint64_t maxOperationCount = DEFAULT_SCRIPT_OPERATION_LIMIT;

        if( arguments.contains( "max_operation_count" )
            && !jsonIntegerToUint64( arguments["max_operation_count"],
                                     maxOperationCount ) )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 wxS( "max_operation_count must be a positive integer." ) );
        }

        if( maxOperationCount > DEFAULT_SCRIPT_OPERATION_LIMIT )
        {
            return deniedForMode(
                    wxS( "malformed_arguments" ),
                    wxString::Format(
                            wxS( "max_operation_count cannot exceed the runtime cap of %llu." ),
                            static_cast<unsigned long long>(
                                    DEFAULT_SCRIPT_OPERATION_LIMIT ) ) );
        }

        if( !m_Session || m_Session->Status() != AI_EXECUTION_SESSION_STATUS::Open )
        {
            openSessionFromRequest( aRequest, wxEmptyString, contextBaseHash( aRequest ) );
        }

        if( m_Session->SelectionRevisionConflicts( effectiveContextVersion( aRequest ) ) )
        {
            return deniedForMode( wxS( "selection_conflict" ),
                                 wxS( "Session selection changed after it was opened. "
                                      "Query the current selection, roll back, or reject "
                                      "the session before running another cell." ) );
        }

        wxString cellId = optionalString( arguments, "cell_id" );
        wxString cellText = optionalString( arguments, "cell_text" );
        nlohmann::json preloadedFacts =
                arguments.contains( "preloaded_facts" )
                && arguments["preloaded_facts"].is_object()
                        ? arguments["preloaded_facts"]
                        : nlohmann::json::object();
        nlohmann::json preloadedQuerySummaries = nlohmann::json::array();

        if( arguments.contains( "queries" ) )
        {
            if( !arguments["queries"].is_array() )
            {
                return deniedForMode( wxS( "malformed_arguments" ),
                                     wxS( "kisurf_run_cell queries must be an array." ) );
            }

            if( !currentBoardAdapter )
            {
                clearActiveSessionState( true );
                return deniedChatDirectResult(
                        aRequest, aToolCall, wxS( "current_board_query_unavailable" ),
                        wxS( "kisurf_run_cell queries require a current-board query "
                             "adapter." ),
                        { { "status", "current_board_query_unavailable" },
                          { "mode", "chat_direct" },
                          { "board_mutated", false },
                          { "queries_preloaded", false } } );
            }

            if( !preloadedFacts.contains( "queries" )
                || !preloadedFacts["queries"].is_array() )
            {
                preloadedFacts["queries"] = nlohmann::json::array();
            }

            for( const nlohmann::json& query : arguments["queries"] )
            {
                if( !query.is_object() || !query.contains( "kind" )
                    || !query["kind"].is_string() )
                {
                    return deniedForMode(
                            wxS( "malformed_arguments" ),
                            wxS( "Each kisurf_run_cell query requires a string kind." ) );
                }

                const std::string kind = query["kind"].get<std::string>();
                const nlohmann::json filter =
                        query.contains( "filter" ) && query["filter"].is_object()
                                ? query["filter"]
                                : nlohmann::json::object();

                AI_CURRENT_BOARD_TOOL_RESULT queryResult;

                if( kind == "query.items" || kind == "query.item" )
                {
                    queryResult =
                            currentBoardAdapter->QueryCurrentBoardItems(
                                    fromJson( filter ) );
                }
                else if( kind == "query.board_summary" )
                {
                    queryResult = currentBoardAdapter->QueryCurrentBoardSummary();
                }
                else if( kind == "query.nets" )
                {
                    queryResult = currentBoardAdapter->QueryCurrentBoardNets();
                }
                else
                {
                    return deniedForMode(
                            wxS( "malformed_arguments" ),
                            wxString::Format(
                                    wxS( "Unsupported kisurf_run_cell query kind '%s'." ),
                                    wxString::FromUTF8( kind.c_str() ) ) );
                }

                nlohmann::json queryPayload =
                        parseObjectJson( queryResult.m_ResultJson );
                sanitizeChatLiveJson( queryPayload );

                if( !queryResult.m_Ok )
                {
                    return deniedChatDirectResult(
                            aRequest, aToolCall,
                            queryResult.m_ErrorCode.IsEmpty()
                                    ? wxString( wxS( "current_board_query_failed" ) )
                                    : queryResult.m_ErrorCode,
                            queryResult.m_Message,
                            { { "status", "current_board_query_failed" },
                              { "kind", kind },
                              { "filter", filter },
                              { "query_result", queryPayload },
                              { "board_mutated", false } } );
                }

                preloadedFacts["queries"].push_back(
                        { { "kind", kind },
                          { "filter", filter },
                          { "result", queryPayload },
                          { "source", "kisurf_run_cell.queries" } } );

                nlohmann::json summary = {
                    { "kind", kind },
                    { "filter", filter },
                    { "status", queryPayload.value( "status", std::string() ) }
                };

                if( queryPayload.contains( "returned_count" ) )
                    summary["returned_count"] = queryPayload["returned_count"];

                if( queryPayload.contains( "total_count" ) )
                    summary["total_count"] = queryPayload["total_count"];

                if( queryPayload.contains( "truncated" ) )
                    summary["truncated"] = queryPayload["truncated"];

                preloadedQuerySummaries.push_back( std::move( summary ) );
            }
        }

        if( m_PythonWorker && m_PythonWorker->IsConnected() )
        {
            const uint64_t checkpointId =
                    m_Session->Checkpoint( cellCheckpointName( cellId ) );
            rememberCheckpointPreviewState( checkpointId );
            const AI_PYTHON_CELL_REQUEST cellRequest =
                    pythonCellRequest( *m_Session, cellText, cellId,
                                       preloadedFacts );
            beginPythonEventCapture( cellId );
            m_PythonWorker->SetEventSink( this );
            AI_PYTHON_CELL_RESULT workerResult =
                    m_PythonWorker->RunCell( *m_Session, cellRequest );
            m_PythonWorker->SetEventSink( nullptr );
            recordPythonCellResultEvents( cellId, workerResult.m_Events );

            wxString sessionContextErrorCode;
            wxString sessionContextMessage;

            if( !validatePythonCellResultSessionContext( cellRequest, workerResult,
                                                          sessionContextErrorCode,
                                                          sessionContextMessage ) )
            {
                workerResult.m_Ok = false;
                workerResult.m_ErrorCode = sessionContextErrorCode;
                workerResult.m_Message = sessionContextMessage;
                workerResult.m_RollbackOnError = true;
                workerResult.m_Operations.clear();
            }

            if( m_DirectLiveApplyAfterMutation )
            {
                if( !currentBoardAdapter )
                {
                    clearActiveSessionState( true );
                    return deniedChatDirectResult(
                            aRequest, aToolCall, wxS( "current_board_apply_unavailable" ),
                            wxS( "Chat current-board script execution requires an "
                                 "adapter that exposes current-board tools." ) );
                }

                nlohmann::json operationResults = nlohmann::json::array();
                size_t         appliedOperationCount = 0;
                wxString       operationErrorCode;
                wxString       operationMessage;
                const size_t   operationCount = workerResult.m_Operations.size();

                if( operationCount > static_cast<size_t>( maxOperationCount ) )
                {
                    operationErrorCode = wxS( "script_operation_budget_exceeded" );
                    operationMessage = wxString::Format(
                            wxS( "Python cell produced %llu operations, exceeding the "
                                 "max_operation_count limit of %llu." ),
                            static_cast<unsigned long long>( operationCount ),
                            static_cast<unsigned long long>( maxOperationCount ) );
                    operationResults.push_back(
                            { { "status", "script_operation_budget_exceeded" },
                              { "operation_count", operationCount },
                              { "max_operation_count", maxOperationCount },
                              { "board_mutated", false } } );
                }

                for( size_t operationIndex = 0;
                     operationIndex < workerResult.m_Operations.size();
                     ++operationIndex )
                {
                    const AI_PYTHON_OPERATION_REQUEST& operation =
                            workerResult.m_Operations[operationIndex];

                    if( !operationErrorCode.IsEmpty() )
                        break;

                    nlohmann::json operationArguments = nlohmann::json::object();

                    if( !parsePythonOperationArguments( operation.m_ArgumentsJson,
                                                        operationArguments,
                                                        operationMessage ) )
                    {
                        operationErrorCode = wxS( "malformed_operation_arguments" );
                        break;
                    }

                    std::string forbiddenPath;
                    const std::string operationPath =
                            "operation[" + std::to_string( operationIndex )
                            + "].arguments";

                    if( findForbiddenSessionRuntimeCapability(
                                operationArguments, operationPath, forbiddenPath ) )
                    {
                        operationErrorCode = wxS( "forbidden_runtime_capability" );
                        operationMessage = wxString::Format(
                                wxS( "Python operation requested forbidden runtime "
                                     "capability: %s." ),
                                wxString::FromUTF8( forbiddenPath.c_str() ) );
                        operationResults.push_back(
                                { { "kind", toUtf8String( AiSessionOperationKindId(
                                                  operation.m_Kind ) ) },
                                  { "status", "forbidden_runtime_capability" },
                                  { "forbidden_field", forbiddenPath },
                                  { "board_mutated", false } } );
                        break;
                    }

                    AI_CURRENT_BOARD_TOOL_RESULT currentBoardResult;

                    if( operation.m_Kind == AI_SESSION_OPERATION_KIND::QueryBoardSummary )
                    {
                        currentBoardResult =
                                currentBoardAdapter->QueryCurrentBoardSummary();
                    }
                    else if( operation.m_Kind == AI_SESSION_OPERATION_KIND::QueryItems
                             || operation.m_Kind == AI_SESSION_OPERATION_KIND::QueryItem )
                    {
                        nlohmann::json filter = operationArguments;

                        if( operationArguments.contains( "filter" )
                            && operationArguments["filter"].is_object() )
                        {
                            filter = operationArguments["filter"];
                        }

                        currentBoardResult =
                                currentBoardAdapter->QueryCurrentBoardItems(
                                        fromJson( filter ) );
                    }
                    else if( operation.m_Kind == AI_SESSION_OPERATION_KIND::QueryNets )
                    {
                        currentBoardResult = currentBoardAdapter->QueryCurrentBoardNets();
                    }
                    else if( isMutationOperation( operation.m_Kind )
                             || isMaintenanceOperation( operation.m_Kind ) )
                    {
                        if( auto blocked = blockedChatDirectDestructiveOperation(
                                    aRequest, aToolCall, operation.m_Kind,
                                    operationArguments ) )
                        {
                            operationErrorCode = blocked->m_ErrorCode;
                            operationMessage = blocked->m_Message;
                            operationResults.push_back(
                                    parseObjectJson( blocked->m_ResultJson ) );
                            break;
                        }

                        if( isMutationOperation( operation.m_Kind ) )
                        {
                            std::string mutationSignature;

                            if( chatDirectMutationAlreadyApplied(
                                        aRequest, aToolCall, operation.m_Kind,
                                        operationArguments, mutationSignature ) )
                            {
                                AI_TOOL_INVOCATION_RESULT blocked =
                                        blockedChatDirectDuplicateMutation(
                                                aRequest, aToolCall,
                                                operation.m_Kind,
                                                operationArguments,
                                                mutationSignature );

                                operationErrorCode = blocked.m_ErrorCode;
                                operationMessage = blocked.m_Message;
                                operationResults.push_back(
                                        parseObjectJson( blocked.m_ResultJson ) );
                                break;
                            }
                        }

                        currentBoardResult =
                                currentBoardAdapter->RunCurrentBoardAtomicOperation(
                                        operation.m_Kind,
                                        fromJson( operationArguments ) );
                    }
                    else
                    {
                        currentBoardResult.m_Ok = false;
                        currentBoardResult.m_ErrorCode =
                                wxS( "unsupported_chat_direct_script_operation" );
                        currentBoardResult.m_Message = wxString::Format(
                                wxS( "Operation '%s' is not supported inside Chat "
                                     "current-board scripts." ),
                                AiSessionOperationKindId( operation.m_Kind ) );
                        currentBoardResult.m_ResultJson = fromJson(
                                { { "status",
                                    "unsupported_chat_direct_script_operation" },
                                  { "kind",
                                    toUtf8String( AiSessionOperationKindId(
                                            operation.m_Kind ) ) },
                                  { "board_mutated", false } } );
                    }

                    nlohmann::json operationPayload =
                            parseObjectJson( currentBoardResult.m_ResultJson );
                    operationPayload["kind"] =
                            toUtf8String( AiSessionOperationKindId( operation.m_Kind ) );
                    operationResults.push_back( operationPayload );

                    if( !currentBoardResult.m_Ok )
                    {
                        operationErrorCode =
                                currentBoardResult.m_ErrorCode.IsEmpty()
                                        ? wxString( wxS( "current_board_tool_failed" ) )
                                        : currentBoardResult.m_ErrorCode;
                        operationMessage = currentBoardResult.m_Message;
                        break;
                    }

                    if( currentBoardResult.m_Executed )
                    {
                        if( isMutationOperation( operation.m_Kind ) )
                        {
                            rememberChatDirectMutation(
                                    aRequest, aToolCall, operation.m_Kind,
                                    operationArguments );
                        }

                        ++appliedOperationCount;
                    }
                }

                nlohmann::json recordedPythonEvents = currentPythonEventsJson();
                finishPythonEventCapture();

                const bool failed =
                        !workerResult.m_Ok || !operationErrorCode.IsEmpty();
                wxString message = failed ? operationMessage
                                          : wxString( wxS( "Python cell executed." ) );

                if( failed && message.IsEmpty() )
                    message = workerResult.m_Message.IsEmpty()
                                      ? wxString( wxS( "Python worker failed while "
                                                       "running the cell." ) )
                                      : workerResult.m_Message;

                nlohmann::json payload = {
                    { "status", failed ? "cell_failed" : "cell_executed" },
                    { "mode", "chat_direct" },
                    { "cell_id", toUtf8String( cellId ) },
                    { "python_worker", "connected" },
                    { "script_runtime_backend", "current_board_operation_loop" },
                    { "sdk", pythonSdkJson( workerResult ) },
                    { "applied_operation_count", appliedOperationCount },
                    { "journaled_operation_count", 0 },
                    { "operation_count", operationCount },
                    { "max_operation_count", maxOperationCount },
                    { "operation_results", operationResults },
                    { "preloaded_queries", preloadedQuerySummaries },
                    { "events", pythonEventsJson( workerResult.m_Events ) },
                    { "recorded_events", recordedPythonEvents },
                    { "stdout", toUtf8String( workerResult.m_Stdout ) },
                    { "stderr", toUtf8String( workerResult.m_Stderr ) },
                    { "current_board_apply",
                      { { "status", failed ? "failed" : "applied" },
                        { "applied_operation_count", appliedOperationCount } } },
                    { "board_mutated", !failed && appliedOperationCount > 0 }
                };

                if( failed )
                {
                    wxString errorCode = !operationErrorCode.IsEmpty()
                                                 ? operationErrorCode
                                                 : workerResult.m_ErrorCode;

                    if( errorCode.IsEmpty() )
                        errorCode = wxS( "python_cell_failed" );

                    payload["error_code"] = toUtf8String( errorCode );
                    payload["current_board_apply"]["error_code"] =
                            toUtf8String( errorCode );
                    payload["current_board_apply"]["message"] =
                            toUtf8String( message );

                    sanitizeChatLiveJson( payload );
                    clearActiveSessionState( true );

                    AI_TOOL_INVOCATION_RESULT result = deniedChatDirectResult(
                            aRequest, aToolCall, errorCode, message,
                            std::move( payload ) );
                    return result;
                }

                sanitizeChatLiveJson( payload );
                clearActiveSessionState( true );
                return allowedResult( aRequest, aToolCall,
                                      appliedOperationCount > 0, message,
                                      std::move( payload ) );
            }

            const bool hadOpenStep = m_Session->HasOpenStep();
            uint64_t stepId = 0;

            auto ensureCellStepOpen =
                    [&]() -> bool
                    {
                        if( m_Session->HasOpenStep() )
                            return true;

                        if( hadOpenStep )
                            return false;

                        stepId = m_Session->BeginStep( cellStepLabel( workerResult,
                                                                      cellId ) );
                        return stepId != 0;
                    };

            std::vector<uint64_t> operationIds;
            nlohmann::json operationResults = nlohmann::json::array();
            nlohmann::json stepResults = nlohmann::json::array();
            size_t appliedOperationCount = 0;
            bool hasBoardMutationInStep = false;
            bool hasExplicitValidation = false;
            bool hasExplicitPreview = false;
            wxString operationErrorCode;
            wxString operationMessage;
            const size_t operationCount = workerResult.m_Operations.size();

            if( operationCount > static_cast<size_t>( maxOperationCount ) )
            {
                operationErrorCode = wxS( "script_operation_budget_exceeded" );
                operationMessage = wxString::Format(
                        wxS( "Python cell produced %llu operations, exceeding the "
                             "max_operation_count limit of %llu." ),
                        static_cast<unsigned long long>( operationCount ),
                        static_cast<unsigned long long>( maxOperationCount ) );
                operationResults.push_back(
                        { { "status", "script_operation_budget_exceeded" },
                          { "operation_count", operationCount },
                          { "max_operation_count", maxOperationCount },
                          { "board_mutated", false } } );
            }

            for( size_t operationIndex = 0;
                 operationIndex < workerResult.m_Operations.size();
                 ++operationIndex )
            {
                const AI_PYTHON_OPERATION_REQUEST& operation =
                        workerResult.m_Operations[operationIndex];

                if( !operationErrorCode.IsEmpty() )
                    break;

                nlohmann::json operationArguments = nlohmann::json::object();

                if( !parsePythonOperationArguments( operation.m_ArgumentsJson,
                                                    operationArguments,
                                                    operationMessage ) )
                {
                    operationErrorCode = wxS( "malformed_operation_arguments" );
                    break;
                }

                std::string forbiddenPath;
                const std::string operationPath =
                        "operation[" + std::to_string( operationIndex )
                        + "].arguments";

                if( findForbiddenSessionRuntimeCapability(
                            operationArguments, operationPath, forbiddenPath ) )
                {
                    operationErrorCode = wxS( "forbidden_runtime_capability" );
                    operationMessage = wxString::Format(
                            wxS( "Python operation requested forbidden runtime "
                                 "capability: %s." ),
                            wxString::FromUTF8( forbiddenPath.c_str() ) );
                    operationResults.push_back(
                            { { "kind", toUtf8String( AiSessionOperationKindId(
                                              operation.m_Kind ) ) },
                              { "status", "forbidden_runtime_capability" },
                              { "forbidden_field", forbiddenPath },
                              { "board_mutated", false } } );
                    break;
                }

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RunValidation )
                    hasExplicitValidation = true;

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RenderPreview )
                    hasExplicitPreview = true;

                if( sessionOperationNeedsShadowSeed( operation.m_Kind,
                                                     &operationArguments ) )
                {
                    if( !ensureShadowBoardSeeded( aRequest, operationErrorCode,
                                                  operationMessage ) )
                    {
                        break;
                    }
                }

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::Checkpoint )
                {
                    wxString name = optionalString( operationArguments, "name" );

                    if( name.IsEmpty() )
                    {
                        operationErrorCode = wxS( "malformed_arguments" );
                        operationMessage = wxS( "session.checkpoint requires name." );
                        break;
                    }

                    const uint64_t controlCheckpointId =
                            m_Session->Checkpoint( name );
                    rememberCheckpointPreviewState( controlCheckpointId );
                    operationResults.push_back(
                            { { "kind", toUtf8String( AiSessionOperationKindId(
                                                  operation.m_Kind ) ) },
                              { "arguments", operationArguments },
                              { "status", "checkpoint_created" },
                              { "checkpoint_id", controlCheckpointId },
                              { "board_mutated", false } } );
                    continue;
                }

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RollbackTo )
                {
                    uint64_t controlCheckpointId = 0;
                    wxString checkpointName;
                    wxString error;

                    if( !resolveCheckpointReference( *m_Session, operationArguments,
                                                     controlCheckpointId,
                                                     checkpointName, error ) )
                    {
                        operationErrorCode = wxS( "malformed_arguments" );
                        operationMessage = error;
                        break;
                    }

                    if( !m_Session->RollbackTo( controlCheckpointId ) )
                    {
                        operationErrorCode = wxS( "rollback_failed" );
                        operationMessage =
                                wxS( "Checkpoint id is not valid for this session." );
                        break;
                    }

                    nlohmann::json previewRestore =
                            restorePreviewForCheckpoint( controlCheckpointId );
                    nlohmann::json rollbackResult =
                            { { "kind", toUtf8String( AiSessionOperationKindId(
                                                  operation.m_Kind ) ) },
                              { "arguments", operationArguments },
                              { "status", "rolled_back" },
                              { "checkpoint_id", controlCheckpointId },
                              { "preview_restored",
                                previewRestore["preview_restored"] },
                              { "preview", previewRestore["preview"] },
                              { "board_mutated", false } };

                    if( !checkpointName.IsEmpty() )
                        rollbackResult["checkpoint_name"] = toUtf8String( checkpointName );

                    stepId = 0;
                    operationResults.push_back( std::move( rollbackResult ) );
                    continue;
                }

                if( !ensureCellStepOpen() )
                {
                    operationErrorCode = wxS( "step_not_started" );
                    operationMessage = wxS(
                            "Python cell operation requires an open session step." );
                    break;
                }

                if( !isMutationOperation( operation.m_Kind ) )
                {
                    nlohmann::json pythonEvents = pythonEventTimelineJson();
                    SESSION_OPERATION_QUERY_RESULT queryResult =
                            runSessionObservationOperation( *m_Session, operation,
                                                            m_PreviewService, aRequest,
                                                            &pythonEvents );

                    operationResults.push_back( queryResult.m_Payload );

                    if( !queryResult.m_Ok )
                    {
                        operationErrorCode = queryResult.m_ErrorCode;
                        operationMessage = queryResult.m_Message;
                        break;
                    }

                    if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RenderPreview )
                        rememberRenderedPreview( operation.m_ArgumentsJson );

                    continue;
                }

                AI_ATOMIC_EXECUTION_RESULT execution = AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                        *m_Session, operation.m_Kind, operation.m_ArgumentsJson );

                if( !execution.m_Ok )
                {
                    operationErrorCode = execution.m_ErrorCode;
                    operationMessage = execution.m_Message;
                    break;
                }

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RunValidation
                    && !applyValidationServiceResult( *m_Session,
                                                      operation.m_ArgumentsJson,
                                                      execution,
                                                      m_ValidationService,
                                                      operationErrorCode,
                                                      operationMessage ) )
                {
                    break;
                }

                if( operation.m_Kind == AI_SESSION_OPERATION_KIND::RunValidation )
                    projectValidationIssuesToShadowMetadata( *m_Session, execution );

                ++appliedOperationCount;
                operationIds.insert( operationIds.end(), execution.m_OperationIds.begin(),
                                     execution.m_OperationIds.end() );

                if( !isMaintenanceOperation( operation.m_Kind ) )
                    hasBoardMutationInStep = true;

                if( isMaintenanceOperation( operation.m_Kind ) )
                    operationResults.push_back( maintenanceOperationResult( operation, execution ) );
            }

            AI_SESSION_OBSERVATION observation;

            if( stepId != 0 && operationErrorCode.IsEmpty() && hasBoardMutationInStep )
            {
                if( !hasExplicitValidation && m_ValidationService )
                {
                    AI_PYTHON_OPERATION_REQUEST validationOperation;
                    validationOperation.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
                    validationOperation.m_ArgumentsJson =
                            wxS( "{\"scope\":\"session\",\"level\":\"geometry\","
                                 "\"automatic\":true}" );

                    AI_ATOMIC_EXECUTION_RESULT execution =
                            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                                    *m_Session, validationOperation.m_Kind,
                                    validationOperation.m_ArgumentsJson );

                    if( !execution.m_Ok )
                    {
                        operationErrorCode = execution.m_ErrorCode;
                        operationMessage = execution.m_Message;
                    }
                    else if( !applyValidationServiceResult( *m_Session,
                                                            validationOperation.m_ArgumentsJson,
                                                            execution,
                                                            m_ValidationService,
                                                            operationErrorCode,
                                                            operationMessage ) )
                    {
                        // Error state is already populated by the validation helper.
                    }
                    else
                    {
                        projectValidationIssuesToShadowMetadata( *m_Session, execution );
                        ++appliedOperationCount;
                        operationIds.insert( operationIds.end(),
                                             execution.m_OperationIds.begin(),
                                             execution.m_OperationIds.end() );
                        stepResults.push_back(
                                maintenanceOperationResult( validationOperation, execution ) );
                    }
                }

                if( operationErrorCode.IsEmpty() && !hasExplicitPreview
                    && !m_DirectLiveApplyAfterMutation && m_PreviewService )
                {
                    AI_PYTHON_OPERATION_REQUEST previewOperation;
                    previewOperation.m_Kind = AI_SESSION_OPERATION_KIND::RenderPreview;
                    previewOperation.m_ArgumentsJson =
                            wxS( "{\"mode\":\"native\",\"automatic\":true}" );

                    SESSION_OPERATION_QUERY_RESULT previewResult =
                            runSessionObservationOperation( *m_Session, previewOperation,
                                                            m_PreviewService, aRequest );

                    stepResults.push_back( previewResult.m_Payload );

                    if( !previewResult.m_Ok )
                    {
                        operationErrorCode = previewResult.m_ErrorCode;
                        operationMessage = previewResult.m_Message;
                    }
                    else
                    {
                        if( previewResult.m_Payload.contains( "operation_ids" )
                            && previewResult.m_Payload["operation_ids"].is_array() )
                        {
                            for( const nlohmann::json& idJson :
                                 previewResult.m_Payload["operation_ids"] )
                            {
                                if( idJson.is_number_unsigned() )
                                    operationIds.push_back( idJson.get<uint64_t>() );
                            }
                        }

                        rememberRenderedPreview( previewOperation.m_ArgumentsJson );
                    }
                }
            }

            if( stepId != 0 && operationErrorCode.IsEmpty() )
                observation = m_Session->EndStep( stepId );

            const bool failed = !workerResult.m_Ok || !operationErrorCode.IsEmpty();
            nlohmann::json previewRestore = {
                { "preview_restored", false },
                { "preview", nlohmann::json::object() }
            };

            if( failed && workerResult.m_RollbackOnError )
            {
                m_Session->RollbackTo( checkpointId );
                previewRestore = restorePreviewForCheckpoint( checkpointId );
            }

            nlohmann::json recordedPythonEvents = currentPythonEventsJson();
            finishPythonEventCapture();

            if( failed )
            {
                wxString errorCode = !operationErrorCode.IsEmpty()
                                             ? operationErrorCode
                                             : workerResult.m_ErrorCode;

                if( errorCode.IsEmpty() )
                    errorCode = wxS( "python_cell_failed" );

                wxString message = !operationMessage.IsEmpty() ? operationMessage
                                                               : workerResult.m_Message;

                if( message.IsEmpty() )
                    message = wxS( "Python worker failed while running the cell." );

                AI_TOOL_INVOCATION_RESULT result =
                        allowedResult( aRequest, aToolCall, false, message,
                                       { { "status", "cell_failed" },
                                         { "cell_id", toUtf8String( cellId ) },
                                         { "python_worker", "connected" },
                                         { "sdk", pythonSdkJson( workerResult ) },
                                         { "error_code", toUtf8String( errorCode ) },
                                         { "rolled_back", workerResult.m_RollbackOnError },
                                         { "checkpoint_id", checkpointId },
                                         { "applied_operation_count",
                                          appliedOperationCount },
                                         { "operation_count", operationCount },
                                         { "max_operation_count", maxOperationCount },
                                         { "operation_ids", operationIdsJson( operationIds ) },
                                         { "operation_results", operationResults },
                                         { "step_results", stepResults },
                                         { "events", pythonEventsJson( workerResult.m_Events ) },
                                         { "recorded_events", recordedPythonEvents },
                                         { "preview_restored",
                                           previewRestore["preview_restored"] },
                                         { "preview", previewRestore["preview"] },
                                         { "stdout", toUtf8String( workerResult.m_Stdout ) },
                                         { "stderr", toUtf8String( workerResult.m_Stderr ) },
                                         { "session", sessionJson( *m_Session ) },
                                         { "shadow_board_mutated", false },
                                         { "board_mutated", false } } );
                result.m_ErrorCode = errorCode;
                result.m_ResultJson = resultJson(
                        result,
                        { { "status", "cell_failed" },
                          { "cell_id", toUtf8String( cellId ) },
                          { "python_worker", "connected" },
                          { "sdk", pythonSdkJson( workerResult ) },
                          { "error_code", toUtf8String( errorCode ) },
                          { "rolled_back", workerResult.m_RollbackOnError },
                          { "checkpoint_id", checkpointId },
                          { "applied_operation_count", appliedOperationCount },
                          { "operation_count", operationCount },
                          { "max_operation_count", maxOperationCount },
                          { "operation_ids", operationIdsJson( operationIds ) },
                          { "operation_results", operationResults },
                          { "step_results", stepResults },
                          { "events", pythonEventsJson( workerResult.m_Events ) },
                          { "recorded_events", recordedPythonEvents },
                          { "preview_restored", previewRestore["preview_restored"] },
                          { "preview", previewRestore["preview"] },
                          { "stdout", toUtf8String( workerResult.m_Stdout ) },
                          { "stderr", toUtf8String( workerResult.m_Stderr ) },
                          { "session", sessionJson( *m_Session ) },
                          { "shadow_board_mutated", false },
                          { "board_mutated", false } } );
                if( m_DirectLiveApplyAfterMutation )
                {
                    nlohmann::json payload = parseObjectJson( result.m_ResultJson );
                    sanitizeChatLiveJson( payload );
                    clearSessionPreview( m_PreviewService, m_Session->SessionId() );
                    clearPreviewState();
                    stopSessionPythonWorker( m_PythonWorker.get() );
                    m_Session.reset();
                    m_ShadowBoardSeeded = false;
                    m_SessionOpenContextSnapshot = AI_CONTEXT_SNAPSHOT();
                    result.m_ResultJson = resultJson( result, std::move( payload ) );
                }
                return result;
            }

            nlohmann::json observationJson = nlohmann::json::object();

            if( stepId != 0 )
                observationJson = nlohmann::json::parse( toUtf8String( observation.AsJsonText() ) );

            AI_TOOL_INVOCATION_RESULT result = allowedResult(
                    aRequest, aToolCall, true, wxS( "Python cell executed." ),
                    { { "status", "cell_executed" },
                      { "cell_id", toUtf8String( cellId ) },
                      { "python_worker", "connected" },
                      { "sdk", pythonSdkJson( workerResult ) },
                      { "step_id", stepId },
                      { "observation", std::move( observationJson ) },
                      { "applied_operation_count", appliedOperationCount },
                      { "operation_ids", operationIdsJson( operationIds ) },
                      { "operation_results", operationResults },
                      { "step_results", stepResults },
                      { "events", pythonEventsJson( workerResult.m_Events ) },
                      { "recorded_events", recordedPythonEvents },
                      { "session", sessionJson( *m_Session ) },
                      { "shadow_board_mutated", appliedOperationCount > 0 },
                      { "board_mutated", false } } );
            return maybeApplyDirectLiveMutation( aRequest, aToolCall,
                                                 std::move( result ) );
        }

        if( m_DirectLiveApplyAfterMutation )
        {
            if( m_Session )
            {
                clearSessionPreview( m_PreviewService, m_Session->SessionId() );
                clearPreviewState();
                m_Session.reset();
                m_ShadowBoardSeeded = false;
                m_SessionOpenContextSnapshot = AI_CONTEXT_SNAPSHOT();
            }

            return deniedChatDirectResult(
                    aRequest, aToolCall, wxS( "python_worker_unavailable" ),
                    wxS( "Chat current-board script execution requires a connected "
                         "Python worker. Single atomic current-board edits can be "
                         "expressed through kisurf_run_atomic_operation." ) );
        }

        return allowedResult(
                aRequest, aToolCall, false,
                wxS( "Python cell accepted by the session control plane." ),
                { { "status", "cell_received" },
                  { "cell_id", toUtf8String( cellId ) },
                  { "session", sessionJson( *m_Session ) },
                  { "python_worker", "not_connected" },
                  { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_run_atomic_operation" ) )
    {
        if( !arguments.contains( "kind" ) || !arguments["kind"].is_string()
            || arguments["kind"].get_ref<const std::string&>().empty()
            || !arguments.contains( "arguments" ) || !arguments["arguments"].is_object() )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 wxS( "kisurf_run_atomic_operation requires kind and "
                                      "object arguments." ) );
        }

        normalizeAtomicToolEnvelope( arguments );

        const std::string kindName = arguments["kind"].get_ref<const std::string&>();
        const AI_SESSION_OPERATION_KIND operationKind =
                operationKindForAtomicOperationId( kindName );

        if( operationKind == AI_SESSION_OPERATION_KIND::Unknown )
        {
            return deniedForMode(
                    wxS( "unsupported_operation_kind" ),
                    wxString::Format( wxS( "Unsupported KiSurf atomic operation '%s'." ),
                                      wxString::FromUTF8( kindName.c_str() ) ) );
        }

        std::string forbiddenPath;
        if( findForbiddenSessionRuntimeCapability( arguments, std::string(),
                                                   forbiddenPath ) )
        {
            nlohmann::json payload = {
                { "status", "forbidden_runtime_capability" },
                { "kind", kindName },
                { "forbidden_field", forbiddenPath },
                { "board_mutated", false }
            };
            const wxString message = wxString::Format(
                    wxS( "Atomic operation requested forbidden runtime "
                         "capability: %s." ),
                    wxString::FromUTF8( forbiddenPath.c_str() ) );

            if( m_DirectLiveApplyAfterMutation )
            {
                return deniedChatDirectResult(
                        aRequest, aToolCall, wxS( "forbidden_runtime_capability" ),
                        message, std::move( payload ) );
            }

            return deniedResult(
                    aRequest, aToolCall, wxS( "forbidden_runtime_capability" ),
                    message, std::move( payload ) );
        }

        if( m_DirectLiveApplyAfterMutation && !currentBoardAdapter )
        {
            return deniedChatDirectResult(
                    aRequest, aToolCall, wxS( "current_board_tool_unavailable" ),
                    wxS( "Chat current-board atomic operations require an editor "
                         "adapter that exposes current-board mutation tools." ),
                    { { "status", "current_board_tool_unavailable" },
                      { "mode", "chat_direct" },
                      { "board_mutated", false },
                      { "current_board_apply",
                        { { "status", "unavailable" },
                          { "error_code", "current_board_tool_unavailable" },
                          { "message",
                            "No current-board tool adapter is configured for this "
                            "editor." } } } } );
        }

        if( !m_Session || m_Session->Status() != AI_EXECUTION_SESSION_STATUS::Open )
            openSessionFromRequest( aRequest, wxEmptyString, contextBaseHash( aRequest ) );

        if( m_Session->SelectionRevisionConflicts( effectiveContextVersion( aRequest ) ) )
        {
            return deniedForMode( wxS( "selection_conflict" ),
                                 wxS( "Session selection changed after it was opened. "
                                      "Query the current selection, roll back, or reject "
                                      "the session before running another atomic operation." ) );
        }

        if( sessionOperationNeedsShadowSeed( operationKind,
                                             arguments.contains( "arguments" )
                                                     && arguments["arguments"].is_object()
                                                     ? &arguments["arguments"]
                                                     : nullptr ) )
        {
            wxString seedErrorCode;
            wxString seedMessage;

            if( !ensureShadowBoardSeeded( aRequest, seedErrorCode, seedMessage ) )
                return deniedForMode( seedErrorCode, seedMessage );
        }

        const bool hadOpenStep = m_Session->HasOpenStep();
        uint64_t   stepId = 0;

        if( !hadOpenStep )
        {
            stepId = m_Session->BeginStep(
                    wxString::Format( wxS( "atomic %s" ),
                                      wxString::FromUTF8( kindName.c_str() ) ) );

            if( stepId == 0 )
            {
                return deniedForMode( wxS( "step_not_started" ),
                                     wxS( "Unable to start an AI execution step for the "
                                          "atomic operation." ) );
            }
        }

        const wxString operationArgumentsJson = fromJson( arguments["arguments"] );
        AI_ATOMIC_EXECUTION_RESULT execution = AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                *m_Session, operationKind, operationArgumentsJson );

        if( !execution.m_Ok )
        {
            if( stepId != 0 )
                m_Session->FailStep( stepId, execution.m_Message );

            return deniedForMode( execution.m_ErrorCode,
                                 execution.m_Message );
        }

        wxString validationErrorCode;
        wxString validationMessage;

        if( operationKind == AI_SESSION_OPERATION_KIND::RunValidation
            && !applyValidationServiceResult( *m_Session, operationArgumentsJson,
                                              execution, m_ValidationService,
                                              validationErrorCode, validationMessage ) )
        {
            if( stepId != 0 )
                m_Session->FailStep( stepId, validationMessage );

            return deniedForMode( validationErrorCode,
                                 validationMessage );
        }

        if( operationKind == AI_SESSION_OPERATION_KIND::RunValidation )
            projectValidationIssuesToShadowMetadata( *m_Session, execution );

        AI_SESSION_OBSERVATION observation;

        if( stepId != 0 )
            observation = m_Session->EndStep( stepId );

        nlohmann::json payload = {
            { "status", "atomic_operation_executed" },
            { "kind", kindName },
            { "arguments", arguments["arguments"] },
            { "applied_operation_count", execution.m_OperationIds.size() },
            { "operation_ids", operationIdsJson( execution.m_OperationIds ) },
            { "created_handles", handlesJson( execution.m_CreatedHandles ) },
            { "resolved_handles", handlesJson( execution.m_ResolvedHandles ) },
            { "warnings", warningsJson( execution.m_Warnings ) },
            { "result", parseObjectJson( execution.m_ResultJson ) },
            { "step_id", stepId },
            { "observation",
              stepId != 0 ? parseObjectJson( observation.AsJsonText() )
                          : nlohmann::json::object() },
            { "session", sessionJson( *m_Session ) },
            { "shadow_board_mutated",
              isMutationOperation( operationKind ) && !execution.m_OperationIds.empty() },
            { "board_mutated", false }
        };

        AI_TOOL_INVOCATION_RESULT result = allowedResult(
                aRequest, aToolCall, true,
                wxS( "KiSurf atomic operation executed in the session." ),
                std::move( payload ) );
        return maybeApplyDirectLiveMutation( aRequest, aToolCall,
                                             std::move( result ) );
    }

    if( m_DirectLiveApplyAfterMutation
        && directLiveObservationRefreshRequested( aToolCall.m_ToolName, arguments )
        && m_Session && m_Session->Status() == AI_EXECUTION_SESSION_STATUS::Open )
    {
        clearSessionPreview( m_PreviewService, m_Session->SessionId() );
        clearPreviewState();
        stopSessionPythonWorker( m_PythonWorker.get() );
        m_Session.reset();
        m_ShadowBoardSeeded = false;
        m_SessionOpenContextSnapshot = AI_CONTEXT_SNAPSHOT();
    }

    if( ( !m_Session || m_Session->Status() != AI_EXECUTION_SESSION_STATUS::Open )
        && isSessionObservationToolName( aToolCall.m_ToolName ) )
    {
        openSessionFromRequest( aRequest, wxEmptyString, contextBaseHash( aRequest ) );
    }

    if( !m_Session || m_Session->Status() != AI_EXECUTION_SESSION_STATUS::Open )
    {
        return deniedForMode( wxS( "no_active_session" ),
                             wxS( "Open a KiSurf AI execution session first." ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_begin_step" ) )
    {
        wxString label = optionalString( arguments, "label" );

        if( label.IsEmpty() )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 wxS( "kisurf_begin_step requires label." ) );
        }

        wxString optionsJson = wxS( "{}" );

        if( arguments.contains( "options" ) && arguments["options"].is_object() )
            optionsJson = fromJson( arguments["options"] );

        const uint64_t stepId = m_Session->BeginStep( label, optionsJson );

        if( stepId == 0 )
        {
            return deniedForMode( wxS( "step_not_started" ),
                                 wxS( "The session already has an open step." ) );
        }

        return allowedResult( aRequest, aToolCall, true, wxS( "Step started." ),
                              { { "status", "step_open" },
                                { "step_id", stepId },
                                { "session", sessionJson( *m_Session ) },
                                { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_end_step" )
        || aToolCall.m_ToolName == wxS( "kisurf_observe_step" ) )
    {
        uint64_t stepId = 0;
        wxString error;

        if( !getRequiredUint64( arguments, "step_id", stepId, error ) )
            return deniedForMode( wxS( "malformed_arguments" ), error );

        const bool endStep = aToolCall.m_ToolName == wxS( "kisurf_end_step" );
        AI_SESSION_OBSERVATION observation = endStep ? m_Session->EndStep( stepId )
                                                     : m_Session->ObserveStep( stepId );

        return allowedResult(
                aRequest, aToolCall, true, wxS( "Step observed." ),
                { { "status", endStep ? "step_completed" : "step_observed" },
                  { "observation",
                    nlohmann::json::parse( toUtf8String( observation.AsJsonText() ) ) },
                  { "session", sessionJson( *m_Session ) },
                  { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_query_board_summary" ) )
    {
        wxString seedErrorCode;
        wxString seedMessage;

        if( !ensureShadowBoardSeeded( aRequest, seedErrorCode, seedMessage ) )
            return deniedForMode( seedErrorCode, seedMessage );

        nlohmann::json payload = {
            { "status", "board_summary" },
            { "summary",
              nlohmann::json::parse(
                      toUtf8String( m_Session->ShadowBoard().QueryBoardSummary() ) ) },
            { "session", sessionJson( *m_Session ) },
            { "board_mutated", false }
        };

        if( m_DirectLiveApplyAfterMutation )
            sanitizeChatLiveJson( payload );

        return allowedResult(
                aRequest, aToolCall, false, wxS( "Current board summary returned." ),
                std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_query_items" ) )
    {
        wxString seedErrorCode;
        wxString seedMessage;

        if( liveBoardSeedRequested( arguments )
            && !ensureShadowBoardSeeded( aRequest, seedErrorCode, seedMessage ) )
        {
            return deniedForMode( seedErrorCode, seedMessage );
        }

        wxString filterJson = fromJson( queryItemsFilterFromArguments( arguments ) );

        std::vector<AI_SHADOW_ITEM> queriedItems =
                m_Session->ShadowBoard().QueryItems( filterJson );

        nlohmann::json filter = nlohmann::json::parse( toUtf8String( filterJson ) );
        uint64_t maxItems = DEFAULT_QUERY_ITEM_LIMIT;
        uint64_t offset = 0;
        wxString limitError;

        if( !queryItemLimitFromFilter( filter, maxItems, limitError ) )
            return deniedForMode( wxS( "malformed_arguments" ), limitError );

        wxString offsetError;

        if( !queryItemOffsetFromFilter( filter, offset, offsetError ) )
            return deniedForMode( wxS( "malformed_arguments" ), offsetError );

        nlohmann::json items = nlohmann::json::array();

        for( size_t ii = static_cast<size_t>( std::min<uint64_t>(
                          offset, static_cast<uint64_t>( queriedItems.size() ) ) );
             ii < queriedItems.size(); ++ii )
        {
            if( items.size() >= maxItems )
                break;

            items.push_back( shadowItemJson( queriedItems[ii] ) );
        }

        nlohmann::json payload = {
            { "status", "items" },
            { "total_count", queriedItems.size() },
            { "returned_count", items.size() },
            { "truncated", offset + items.size() < queriedItems.size() },
            { "max_items", maxItems },
            { "offset", offset },
            { "filter", filter },
            { "items", std::move( items ) },
            { "session", sessionJson( *m_Session ) },
            { "board_mutated", false }
        };

        if( selectionFilterRequested( filter ) )
            payload["selection_revision"] =
                    selectionRevisionJson( *m_Session, aRequest );

        if( m_DirectLiveApplyAfterMutation )
            sanitizeChatLiveJson( payload );

        return allowedResult( aRequest, aToolCall, false,
                              wxS( "Current board items returned." ),
                              std::move( payload ) );
    }

    const AI_SESSION_OPERATION_KIND queryKind =
            operationKindForSessionQueryTool( aToolCall.m_ToolName );

    if( queryKind != AI_SESSION_OPERATION_KIND::Unknown )
    {
        if( sessionOperationNeedsShadowSeed( queryKind, &arguments ) )
        {
            wxString seedErrorCode;
            wxString seedMessage;

            if( !ensureShadowBoardSeeded( aRequest, seedErrorCode, seedMessage ) )
                return deniedForMode( seedErrorCode, seedMessage );
        }

        AI_PYTHON_OPERATION_REQUEST operation;
        operation.m_Kind = queryKind;
        operation.m_ArgumentsJson = fromJson( arguments );
        nlohmann::json pythonEvents = pythonEventTimelineJson();
        SESSION_OPERATION_QUERY_RESULT queryResult =
                runSessionObservationOperation( *m_Session, operation, m_PreviewService,
                                                aRequest, &pythonEvents );
        nlohmann::json payload = queryResult.m_Payload;
        payload["session"] = sessionJson( *m_Session );
        if( m_DirectLiveApplyAfterMutation )
            sanitizeChatLiveJson( payload );

        if( !queryResult.m_Ok )
        {
            AI_TOOL_INVOCATION_RESULT result =
                    m_DirectLiveApplyAfterMutation
                            ? deniedChatDirectResult( aRequest, aToolCall,
                                                      queryResult.m_ErrorCode,
                                                      queryResult.m_Message,
                                                      std::move( payload ) )
                            : deniedResult( aRequest, aToolCall,
                                            queryResult.m_ErrorCode,
                                            queryResult.m_Message );
            if( !m_DirectLiveApplyAfterMutation )
                result.m_ResultJson = resultJson( result, std::move( payload ) );
            return result;
        }

        return allowedResult( aRequest, aToolCall, false,
                              m_DirectLiveApplyAfterMutation
                                      ? wxString( wxS( "Current-board observation returned." ) )
                                      : wxString( wxS( "Session observation returned." ) ),
                              std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_checkpoint" ) )
    {
        wxString name = optionalString( arguments, "name" );

        if( name.IsEmpty() )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 wxS( "kisurf_checkpoint requires name." ) );
        }

        const uint64_t checkpointId = m_Session->Checkpoint( name );
        rememberCheckpointPreviewState( checkpointId );

        return allowedResult( aRequest, aToolCall, true, wxS( "Checkpoint created." ),
                              { { "status", "checkpoint_created" },
                                { "checkpoint_id", checkpointId },
                                { "session", sessionJson( *m_Session ) },
                                { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_rollback_to" ) )
    {
        uint64_t checkpointId = 0;
        wxString checkpointName;
        wxString error;

        if( !resolveCheckpointReference( *m_Session, arguments, checkpointId,
                                         checkpointName, error ) )
            return deniedForMode( wxS( "malformed_arguments" ), error );

        if( !m_Session->RollbackTo( checkpointId ) )
        {
            return deniedForMode( wxS( "rollback_failed" ),
                                 wxS( "Checkpoint id is not valid for this session." ) );
        }

        nlohmann::json previewRestore = restorePreviewForCheckpoint( checkpointId );
        nlohmann::json payload = { { "status", "rolled_back" },
                                   { "checkpoint_id", checkpointId },
                                   { "preview_restored",
                                     previewRestore["preview_restored"] },
                                   { "preview", previewRestore["preview"] },
                                   { "session", sessionJson( *m_Session ) },
                                   { "board_mutated", false } };

        if( !checkpointName.IsEmpty() )
            payload["checkpoint_name"] = toUtf8String( checkpointName );

        return allowedResult( aRequest, aToolCall, true, wxS( "Rolled back." ),
                              std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_render_preview" ) )
    {
        wxString argumentError;

        if( !validateRenderPreviewArguments( arguments, argumentError ) )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 argumentError );
        }

        SESSION_OPERATION_QUERY_RESULT previewResult =
                renderSessionPreviewOperation( *m_Session, m_PreviewService,
                                               fromJson( arguments ) );
        nlohmann::json payload = previewResult.m_Payload;
        payload["session"] = sessionJson( *m_Session );

            if( !previewResult.m_Ok )
            {
                if( m_DirectLiveApplyAfterMutation )
                {
                    return deniedChatDirectResult(
                            aRequest, aToolCall, previewResult.m_ErrorCode,
                            previewResult.m_Message, std::move( payload ) );
                }

                AI_TOOL_INVOCATION_RESULT result =
                        deniedResult( aRequest, aToolCall,
                                      previewResult.m_ErrorCode,
                                      previewResult.m_Message );
                result.m_ResultJson = resultJson( result, std::move( payload ) );
                return result;
            }

        const bool executed = m_PreviewService != nullptr;

        if( executed )
            rememberRenderedPreview( fromJson( arguments ) );

        wxString message = previewResult.m_Message.IsEmpty()
                                   ? wxString( wxS( "Session preview rendered." ) )
                                   : previewResult.m_Message;
        return allowedResult( aRequest, aToolCall, executed, message,
                              std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_run_validation" ) )
    {
        wxString argumentError;

        if( !validateRunValidationArguments( arguments, argumentError ) )
        {
            return deniedForMode( wxS( "malformed_arguments" ),
                                 argumentError );
        }

        const bool hadOpenStep = m_Session->HasOpenStep();
        uint64_t stepId = 0;

        if( !hadOpenStep )
            stepId = m_Session->BeginStep( wxS( "session validation" ) );

        AI_ATOMIC_EXECUTION_RESULT execution = AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                *m_Session, AI_SESSION_OPERATION_KIND::RunValidation,
                fromJson( arguments ) );

        if( !execution.m_Ok )
        {
            if( stepId != 0 )
                m_Session->FailStep( stepId, execution.m_Message );

            return deniedForMode( execution.m_ErrorCode,
                                 execution.m_Message );
        }

        wxString validationErrorCode;
        wxString validationMessage;

        if( !applyValidationServiceResult( *m_Session, fromJson( arguments ), execution,
                                           m_ValidationService, validationErrorCode,
                                           validationMessage ) )
        {
            if( stepId != 0 )
                m_Session->FailStep( stepId, validationMessage );

            return deniedForMode( validationErrorCode,
                                 validationMessage );
        }

        projectValidationIssuesToShadowMetadata( *m_Session, execution );

        AI_SESSION_OBSERVATION observation;

        if( stepId != 0 )
            observation = m_Session->EndStep( stepId );

        AI_PYTHON_OPERATION_REQUEST operation;
        operation.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
        operation.m_ArgumentsJson = fromJson( arguments );

        nlohmann::json payload = maintenanceOperationResult( operation, execution );
        payload["step_id"] = stepId;
        payload["observation"] =
                stepId != 0 ? parseObjectJson( observation.AsJsonText() )
                            : nlohmann::json::object();
        payload["session"] = sessionJson( *m_Session );
        if( m_DirectLiveApplyAfterMutation )
            sanitizeChatLiveJson( payload );

        return allowedResult( aRequest, aToolCall, true,
                              m_DirectLiveApplyAfterMutation
                                      ? wxString( wxS( "Live-board validation completed." ) )
                                      : wxString( wxS( "Session validation completed." ) ),
                              std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_accept_session" ) )
    {
        wxString baseHash = optionalString( arguments, "base_hash" );

        if( baseHash.IsEmpty() )
            baseHash = contextBaseHash( aRequest );

        const AI_CONTEXT_VERSION currentVersion = effectiveContextVersion( aRequest );

        if( m_AcceptAdapter )
        {
            const uint64_t sessionId = m_Session->SessionId();
            AI_ACCEPT_APPLY_RESULT applyResult = AI_ACCEPT_APPLIER::Apply(
                    *m_Session, baseHash, currentVersion, *m_AcceptAdapter );

            if( !applyResult.m_Ok )
            {
                return deniedForMode( applyResult.m_ErrorCode,
                                     applyResult.m_Message );
            }

            nlohmann::json payload = {
                { "status", "accepted" },
                { "session_id", sessionId },
                { "board_mutated", applyResult.m_BoardMutated },
                { "accept_replay", "applied" },
                { "applied_operation_count", applyResult.m_AppliedOperationCount }
            };
            clearSessionPreview( m_PreviewService, sessionId );
            clearPreviewState();
            stopSessionPythonWorker( m_PythonWorker.get() );
            m_Session.reset();
            return allowedResult( aRequest, aToolCall, true, applyResult.m_Message,
                                  std::move( payload ) );
        }

        if( !m_Session->AcceptSession( baseHash, currentVersion ) )
        {
            if( m_Session->Status() == AI_EXECUTION_SESSION_STATUS::Open
                && m_Session->BaseHash() == baseHash
                && m_Session->SelectionRevisionConflicts( currentVersion ) )
            {
                return deniedForMode( wxS( "selection_conflict" ),
                                     wxS( "Session selection changed after it was opened." ) );
            }

            return deniedForMode( wxS( "stale_session" ),
                                 wxS( "Session base hash does not match the live board." ) );
        }

        const uint64_t sessionId = m_Session->SessionId();
        nlohmann::json payload = { { "status", "accepted" },
                                   { "session_id", sessionId },
                                   { "board_mutated", false },
                                   { "accept_replay", "not_connected" } };
        clearSessionPreview( m_PreviewService, sessionId );
        clearPreviewState();
        stopSessionPythonWorker( m_PythonWorker.get() );
        m_Session.reset();
        return allowedResult( aRequest, aToolCall, true,
                              wxS( "Session accepted by the control plane." ),
                              std::move( payload ) );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_reject_session" ) )
    {
        const uint64_t sessionId = m_Session->SessionId();
        m_Session->RejectSession();
        clearSessionPreview( m_PreviewService, sessionId );
        clearPreviewState();
        stopSessionPythonWorker( m_PythonWorker.get() );
        m_Session.reset();
        return allowedResult( aRequest, aToolCall, true, wxS( "Session rejected." ),
                              { { "status", "rejected" },
                                { "session_id", sessionId },
                                { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_cancel_session" ) )
    {
        const uint64_t sessionId = m_Session->SessionId();
        m_Session->CancelSession( optionalString( arguments, "reason" ) );
        clearSessionPreview( m_PreviewService, sessionId );
        clearPreviewState();
        stopSessionPythonWorker( m_PythonWorker.get() );
        m_Session.reset();
        return allowedResult( aRequest, aToolCall, true, wxS( "Session cancelled." ),
                              { { "status", "cancelled" },
                                { "session_id", sessionId },
                                { "board_mutated", false } } );
    }

    if( aToolCall.m_ToolName == wxS( "kisurf_close_session" ) )
    {
        const uint64_t sessionId = m_Session->SessionId();
        m_Session->CloseSession();
        clearSessionPreview( m_PreviewService, sessionId );
        clearPreviewState();
        stopSessionPythonWorker( m_PythonWorker.get() );
        m_Session.reset();
        return allowedResult( aRequest, aToolCall, true, wxS( "Session closed." ),
                              { { "status", "closed" },
                                { "session_id", sessionId },
                                { "board_mutated", false } } );
    }

    return deniedForMode( wxS( "unknown_tool" ),
                         wxS( "Tool is not an AI execution session tool." ) );
}


const AI_EXECUTION_SESSION* AI_SESSION_TOOL_CALL_HANDLER::ActiveSession() const
{
    return m_Session ? &( *m_Session ) : nullptr;
}


bool AI_SESSION_TOOL_CALL_HANDLER::CancelActiveSession( const wxString& aReason )
{
    if( !m_Session )
        return false;

    const uint64_t sessionId = m_Session->SessionId();
    m_Session->CancelSession( aReason );
    clearSessionPreview( m_PreviewService, sessionId );
    clearPreviewState();
    stopSessionPythonWorker( m_PythonWorker.get() );
    m_Session.reset();
    return true;
}


bool AI_SESSION_TOOL_CALL_HANDLER::HasPendingSessionPreview() const
{
    return m_Session
           && m_Session->Status() == AI_EXECUTION_SESSION_STATUS::Open
           && !m_Session->Journal().Operations().empty();
}


wxString AI_SESSION_TOOL_CALL_HANDLER::ToolCatalogJson() const
{
    return fromJson( m_DirectLiveApplyAfterMutation ? chatDirectToolCatalogJson()
                                                    : sessionToolCatalogJson() );
}


bool AI_SESSION_TOOL_CALL_HANDLER::ensureShadowBoardSeeded(
        const AI_PROVIDER_REQUEST& aRequest, wxString& aErrorCode,
        wxString& aMessage )
{
    if( !m_Session )
    {
        aErrorCode = wxS( "no_active_session" );
        aMessage = wxS( "Open a KiSurf AI execution session first." );
        return false;
    }

    if( m_ShadowBoardSeeded )
        return true;

    try
    {
        if( m_ShadowBoardSeeder )
        {
            m_ShadowBoardSeeder->Seed( *m_Session, aRequest );
            m_ShadowBoardSeeded = true;
            return true;
        }

        if( seedShadowBoardFromContextSnapshot( *m_Session,
                                                m_SessionOpenContextSnapshot ) )
        {
            m_ShadowBoardSeeded = true;
            return true;
        }

        if( seedShadowBoardFromContextSnapshot( *m_Session,
                                                aRequest.m_ContextSnapshot ) )
        {
            m_ShadowBoardSeeded = true;
            return true;
        }

        m_ShadowBoardSeeded = true;
        return true;
    }
    catch( const std::exception& e )
    {
        aErrorCode = wxS( "shadow_seed_failed" );
        aMessage = wxString::FromUTF8( e.what() );
        return false;
    }
    catch( ... )
    {
        aErrorCode = wxS( "shadow_seed_failed" );
        aMessage = wxS( "Live board shadow seeding failed." );
        return false;
    }
}


AI_EXECUTION_SESSION& AI_SESSION_TOOL_CALL_HANDLER::openSessionFromRequest(
        const AI_PROVIDER_REQUEST& aRequest, const wxString& aBoardId,
        const wxString& aBaseHash )
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = m_NextSessionId++;
    options.m_EditorKind = effectiveEditorKind( aRequest );
    options.m_ContextVersion = effectiveContextVersion( aRequest );
    options.m_BoardId = aBoardId.IsEmpty() ? defaultBoardId( options.m_EditorKind ) : aBoardId;
    options.m_BaseHash = aBaseHash.IsEmpty() ? contextBaseHash( aRequest ) : aBaseHash;
    clearPreviewState();
    m_ShadowBoardSeeded = false;
    m_SessionOpenContextSnapshot = aRequest.m_ContextSnapshot;
    m_Session.emplace( std::move( options ) );

    return *m_Session;
}
