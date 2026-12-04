/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#include <kisurf/ai/ai_script_tool_contract.h>

#include <cstdint>
#include <climits>
#include <map>

#include <remote_provider_utils.h>
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

namespace KISURF_AI_SCRIPT_TOOL_CONTRACT
{

namespace
{

constexpr int RUN_SCRIPT_QUERY_ITEM_LIMIT = 1000;


nlohmann::json currentBoardItemTypeFilterEnumJson()
{
    return nlohmann::json::array(
            { "routing", "track_segment", "track_arc", "via", "zone", "footprint",
              "pad", "shape", "drawing", "item" } );
}


nlohmann::json currentBoardItemTypeFilterSchemaJson()
{
    const nlohmann::json typeEnum = currentBoardItemTypeFilterEnumJson();

    return { { "description",
               "Current-board item type filter. Use canonical PCB values from "
               "the enum; do not pass natural-language labels." },
             { "oneOf",
               nlohmann::json::array(
                       { { { "type", "string" }, { "enum", typeEnum } },
                         { { "type", "array" },
                           { "minItems", 1 },
                           { "items",
                             { { "type", "string" },
                               { "enum", typeEnum } } } } } ) } };
}


nlohmann::json currentBoardQueryFilterSchemaJson()
{
    return { { "type", "object" },
             { "description",
               "Filter for current-board item queries. Omit filter to query all "
               "bounded items." },
             { "properties",
               { { "type", currentBoardItemTypeFilterSchemaJson() },
                 { "net", { { "type", "string" } } },
                 { "layer", { { "type", "string" } } },
                 { "alias", { { "type", "string" } } },
                 { "handle",
                   { { "oneOf",
                       nlohmann::json::array(
                               { { { "type", "string" } },
                                 { { "type", "object" },
                                   { "additionalProperties", true } } } ) } } },
                 { "selection", { { "type", "boolean" } } },
                 { "bbox",
                   { { "type", "object" },
                     { "description",
                       "Board rectangle in integer nanometers (1 mm = 1000000 nm). "
                       "Use {x,y,width,height}: x,y are the minimum corner and "
                       "both extents are positive. Example: "
                       "{\"x\":9000000,\"y\":9000000,\"width\":2000000,\"height\":2000000}." },
                     { "additionalProperties", true } } },
                 { "max_items",
                   { { "type", "integer" },
                     { "minimum", 1 },
                     { "maximum", RUN_SCRIPT_QUERY_ITEM_LIMIT } } },
                 { "offset",
                   { { "type", "integer" }, { "minimum", 0 } } } } },
             { "additionalProperties", false } };
}


nlohmann::json runScriptQueriesSchemaJson()
{
    return { { "type", "array" },
             { "description",
               "Optional same-call current-board query prefetches. Use this "
               "when script needs session.query_items(...) or "
               "session.query_board_summary() results for Python loops, "
               "sorting, or batch planning. Results are injected into the "
               "Python capability facade before script execution." },
             { "items",
               { { "type", "object" },
                 { "required", nlohmann::json::array( { "kind" } ) },
                 { "properties",
                   { { "kind",
                       { { "type", "string" },
                         { "enum",
                           nlohmann::json::array(
                                   { "query.items",
                                     "query.item",
                                     "query.board_summary",
                                     "query.nets",
                                     "query.unplaced_footprints" } ) } } },
                     { "filter", currentBoardQueryFilterSchemaJson() } } } } } };
}


nlohmann::json pointSchema( const char* aDescription )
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
                       { directPoint( "Internal-coordinate point with x/y values.", true ),
                         { { "type", "object" },
                           { "description", "Millimeter point with x_mm/y_mm values." },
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
                             "Two-number millimeter point: [x_mm, y_mm]." },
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
                                               "mid", "midpoint", "bbox_min", "bbox_max",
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


nlohmann::json lengthSchema( const char* aDescription, double aMinimum )
{
    const std::string description =
            std::string( aDescription )
            + " Accepts internal integer units, or a positive number below "
              "1000 as millimeters.";

    nlohmann::json schema = {
        { "type", "number" },
        { "description", description }
    };

    if( aMinimum > 0.0 )
        schema["exclusiveMinimum"] = 0.0;
    else
        schema["minimum"] = 0.0;

    return schema;
}


nlohmann::json handleSchema( const char* aDescription = "Session handle or alias." )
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


nlohmann::json handleArraySchema( const char* aDescription )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", handleSchema() },
             { "minItems", 1 } };
}


nlohmann::json stringArraySchema( const char* aDescription )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", { { "type", "string" } } },
             { "minItems", 1 } };
}


nlohmann::json pointArraySchema( const char* aDescription, int aMinItems )
{
    return { { "type", "array" },
             { "description", aDescription },
             { "items", pointSchema( "Internal-coordinate x/y point." ) },
             { "minItems", aMinItems } };
}


nlohmann::json boxSchema( const char* aDescription )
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
                             { { "min", pointSchema( "Minimum box corner." ) },
                               { "max", pointSchema( "Maximum box corner." ) } } },
                           { "required",
                             nlohmann::json::array( { "min", "max" } ) } } } ) } };
}


nlohmann::json operationScopeSchema( const char* aDescription )
{
    return { { "type", "string" },
             { "description", aDescription },
             { "enum",
               nlohmann::json::array(
                       { "session", "affected_area", "selection", "region" } ) } };
}


nlohmann::json deleteFilterSchema()
{
    return { { "type", "object" },
             { "description", "Delete all items matching these predicates. Query pagination does not apply." },
             { "minProperties", 1 },
             { "additionalProperties", false },
             { "properties",
               { { "type",
                   currentBoardItemTypeFilterSchemaJson() },
                 { "net", { { "type", "string" } } },
                 { "layer", { { "type", "string" }, { "minLength", 1 } } },
                 { "alias", { { "type", "string" } } },
                 { "selection", { { "type", "boolean" } } },
                 { "bbox",
                   boxSchema(
                           "Bounding box intersection filter in internal coordinates." ) },
                 { "handle", handleSchema( "Handle filter." ) } } } };
}


nlohmann::json surfacePatchSchema()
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
                     { "minItems", 1 } } } } },
             { "required", nlohmann::json::array( { "operations" } ) } };
}


nlohmann::json geometryPatchSchema()
{
    return { { "type", "object" },
             { "additionalProperties", true },
             { "description",
               "Partial shape geometry patch. Segment/rectangle use start/end; "
               "circle uses center/radius; arc uses start/mid/end; polygon uses points." },
             { "properties",
               { { "start", pointSchema( "Patched start point." ) },
                 { "end", pointSchema( "Patched end point." ) },
                 { "center", pointSchema( "Patched circle center." ) },
                 { "mid", pointSchema( "Patched arc midpoint." ) },
                 { "radius", { { "type", "integer" }, { "minimum", 1 } } },
                 { "points",
                   pointArraySchema(
                           "Patched polygon outline points using internal coordinates.",
                           3 ) } } } };
}


nlohmann::json zoneOutlineSchema()
{
    return { { "type", "object" },
             { "additionalProperties", true },
             { "description",
               "Zone outline geometry. Use points for the ordered polygon outline "
               "in internal coordinates." },
             { "properties",
               { { "points",
                   pointArraySchema(
                           "Zone polygon outline points using internal coordinates.",
                           3 ) } } } };
}


const std::map<std::string, nlohmann::json>& typedPropertySchemas()
{
    using JSON = nlohmann::json;
    static const auto schemas = []()
    {
        const JSON positive = { { "type", "integer" }, { "minimum", 1 }, { "maximum", INT_MAX } };
        const JSON nonnegative = { { "type", "integer" }, { "minimum", 0 }, { "maximum", INT_MAX } };
        const JSON string = { { "type", "string" } };
        std::map<std::string, JSON> fields = {
            { "via", { { "diameter", positive }, { "drill", positive } } },
            { "track_segment", { { "width", positive } } },
            { "track_arc", { { "width", positive } } },
            { "shape", { { "width", nonnegative }, { "fill", { { "type", "boolean" } } } } },
            { "zone", { { "clearance", nonnegative }, { "priority", nonnegative },
                        { "fill_mode", { { "enum", { "solid", "hatch_pattern", "copper_thieving" } } } } } },
            { "footprint", { { "reference", string }, { "value", string },
                             { "side", { { "enum", { "F.Cu", "B.Cu" } } } },
                             { "orientation_degrees", { { "type", "number" } } } } }
        };
        for( auto& [type, schema] : fields )
        {
            JSON properties = std::move( schema );
            schema = { { "type", "object" }, { "title", type }, { "minProperties", 1 },
                       { "additionalProperties", false }, { "properties", std::move( properties ) } };
        }
        return fields;
    }();
    return schemas;
}


nlohmann::json typedPropertiesSchema()
{
    nlohmann::json alternatives = nlohmann::json::array();
    for( const auto& entry : typedPropertySchemas() )
        alternatives.push_back( entry.second );
    return { { "description", "Writable properties by resolved PCB item type. Lengths are in nm." },
             { "anyOf", std::move( alternatives ) } };
}

} // namespace


nlohmann::json AtomicOperationEntriesJson()
{
    return nlohmann::json::array(
            { "pcb.create_via",
              "pcb.create_track_segment",
              "pcb.create_track_polyline",
              "pcb.create_zone",
              "pcb.create_shape",
              "pcb.move_items",
              "pcb.delete_items",
              "pcb.update_item_geometry",
              "pcb.set_item_net",
              "pcb.set_item_layer",
              "pcb.set_item_properties",
              "pcb.set_metadata",
              "pcb.refill_zones",
              "pcb.rebuild_connectivity",
              "pcb.run_validation",
              "surface.apply_patch" } );
}


nlohmann::json OperationContractsJson()
{
    return {
        { "pcb.create_via",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "position", pointSchema( "Via center position." ) },
                { "net", { { "type", "string" } } },
                { "diameter", lengthSchema( "Via diameter.", 1 ) },
                { "drill", lengthSchema( "Via drill.", 1 ) },
                { "layer_pair",
                  { { "description", "Via layer pair, usually [start, end]." },
                    { "anyOf",
                      nlohmann::json::array(
                              { stringArraySchema( "Layer-pair names." ),
                                { { "type", "object" },
                                  { "additionalProperties", true } } } ) } } },
                { "alias", { { "type", "string" } } },
                { "metadata",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "required", nlohmann::json::array( { "position" } ) } } },
        { "pcb.create_track_segment",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "start", pointSchema( "Track segment start point." ) },
                { "end", pointSchema( "Track segment end point." ) },
                { "layer", { { "type", "string" } } },
                { "net", { { "type", "string" } } },
                { "width", lengthSchema( "Track width.", 1 ) },
                { "parallel_to",
                  { { "description",
                      "Optional reference track segment. When start/end are omitted, "
                      "the executor copies the reference start/end and applies offset." },
                    { "anyOf",
                      nlohmann::json::array(
                              { { { "type", "string" } },
                                { { "type", "integer" }, { "minimum", 1 } },
                                { { "type", "object" },
                                  { "additionalProperties", true } } } ) } } },
                { "offset", pointSchema( "Relative or parallel point offset." ) },
                { "alias", { { "type", "string" } } },
                { "metadata",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "anyOf",
              nlohmann::json::array(
                      { { { "required", nlohmann::json::array( { "start", "end" } ) } },
                        { { "required",
                            nlohmann::json::array( { "parallel_to", "offset" } ) } } } ) } } },
        { "pcb.create_track_polyline",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "points",
                  pointArraySchema(
                          "Ordered route polyline points using internal coordinates.",
                          2 ) },
                { "layer", { { "type", "string" } } },
                { "net", { { "type", "string" } } },
                { "width", lengthSchema( "Track width.", 1 ) },
                { "alias", { { "type", "string" } } } } },
            { "required", nlohmann::json::array( { "points" } ) } } },
        { "pcb.create_zone",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "outline", zoneOutlineSchema() },
                { "layer_set", stringArraySchema( "Copper layers." ) },
                { "net", { { "type", "string" } } },
                { "clearance", lengthSchema( "Zone clearance.", 0 ) },
                { "priority", { { "type", "number" }, { "minimum", 0 } } },
                { "fill_mode",
                  { { "type", "string" },
                    { "enum",
                      nlohmann::json::array( { "solid", "hatch_pattern",
                                                "copper_thieving" } ) } } },
                { "alias", { { "type", "string" } } },
                { "metadata",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "required", nlohmann::json::array( { "outline" } ) } } },
        { "pcb.create_shape",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "shape_type",
                  { { "type", "string" },
                    { "enum",
                      nlohmann::json::array( { "segment", "line", "rectangle",
                                                "circle", "arc", "polygon",
                                                "poly" } ) },
                    { "description",
                      "Shape primitive to create. Polygon/poly use geometry.points." } } },
                { "geometry",
                  { { "type", "object" },
                    { "additionalProperties", true },
                    { "description",
                      "Shape geometry. Segment/rectangle use start/end; circle uses "
                      "center/radius; arc uses start/mid/end; polygon uses points." },
                    { "properties",
                      { { "start", pointSchema( "Shape start point." ) },
                        { "end", pointSchema( "Shape end point." ) },
                        { "center", pointSchema( "Circle center point." ) },
                        { "mid", pointSchema( "Arc midpoint." ) },
                        { "radius", lengthSchema( "Circle radius.", 1 ) },
                        { "points",
                          pointArraySchema(
                                  "Polygon outline points using internal coordinates.",
                                  3 ) } } } } },
                { "layer", { { "type", "string" } } },
                { "width", lengthSchema( "Shape stroke width.", 0 ) },
                { "fill", { { "type", "boolean" } } },
                { "alias", { { "type", "string" } } },
                { "metadata",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "required", nlohmann::json::array( { "shape_type", "geometry" } ) } } },
        { "pcb.move_items",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handles", handleArraySchema( "Items to move." ) },
                { "delta", pointSchema( "Movement delta." ) },
                { "target_positions",
                  { { "description",
                      "Single target point, ordered target array, or keyed target map." },
                    { "anyOf",
                      nlohmann::json::array(
                              { pointSchema( "Single target point." ),
                                { { "type", "array" },
                                  { "items",
                                    pointSchema( "Ordered target point." ) } },
                                { { "type", "object" },
                                  { "additionalProperties", true } } } ) } } } } } } },
        { "pcb.delete_items",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handles", handleArraySchema( "Items to delete." ) },
                { "filter",
                  { { "description",
                      "Bulk delete matching current-board items. Prefer "
                      "{\"type\":\"routing\"} for deleting all routed objects, "
                      "or {\"type\":\"track_segment\"} for track segments only, "
                      "instead of enumerating every handle." },
                    { "allOf", nlohmann::json::array( { deleteFilterSchema() } ) } } } } },
            { "required", nlohmann::json::array() } } },
        { "pcb.update_item_geometry",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "handle", handleSchema( "Item to update." ) },
                { "geometry_patch", geometryPatchSchema() } } },
            { "required", nlohmann::json::array( { "handle", "geometry_patch" } ) } } },
        { "pcb.set_item_net",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handle", handleSchema( "Item to update." ) },
                { "net", { { "type", "string" } } } } },
            { "required", nlohmann::json::array( { "handle", "net" } ) } } },
        { "pcb.set_item_layer",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handle", handleSchema( "Item to update." ) },
                { "layer", { { "type", "string" } } },
                { "layer_set", stringArraySchema( "Layer set for multilayer items." ) } } },
            { "required", nlohmann::json::array( { "handle" } ) } } },
        { "pcb.set_item_properties",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handle", handleSchema( "Item to update." ) },
                { "typed_props", typedPropertiesSchema() } } },
            { "required", nlohmann::json::array( { "handle", "typed_props" } ) } } },
        { "pcb.set_metadata",
          { { "type", "object" },
            { "additionalProperties", false },
            { "properties",
              { { "handle", handleSchema( "Item to update." ) },
                { "key_values",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "required", nlohmann::json::array( { "handle", "key_values" } ) } } },
        { "pcb.refill_zones",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "handles", handleArraySchema( "Zone handles to refill." ) },
                { "affected_area",
                  boxSchema( "Zone refill area in internal coordinates." ) },
                { "all", { { "type", "boolean" } } } } } } },
        { "pcb.rebuild_connectivity",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "scope",
                  operationScopeSchema( "Connectivity rebuild scope." ) } } } } },
        { "pcb.run_validation",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "scope", operationScopeSchema( "Validation scope." ) },
                { "level",
                  { { "type", "string" },
                    { "enum",
                      nlohmann::json::array(
                              { "geometry", "drc_lite", "full_drc" } ) } } } } } } },
        { "surface.apply_patch",
          { { "type", "object" },
            { "additionalProperties", true },
            { "properties",
              { { "surface_id", { { "type", "string" } } },
                { "table_id", { { "type", "string" } } },
                { "target_scope",
                  { { "type", "object" }, { "additionalProperties", true } } },
                { "patch", surfacePatchSchema() },
                { "write_policy",
                  { { "type", "string" },
                    { "enum",
                      nlohmann::json::array(
                              { "fill_empty_only", "allow_overwrite" } ) } } },
                { "expected_surface_revision",
                  { { "description", "Surface revision expected at accept time." } } },
                { "expected_schema_version",
                  { { "description", "Surface schema version expected at accept time." } } },
                { "expected_selection_fingerprint",
                  { { "description", "Focused selection fingerprint expected at accept time." } } },
                { "expected_overlap_set",
                  { { "description", "Protected overlap set expected at accept time." } } },
                { "alias", { { "type", "string" } } },
                { "metadata",
                  { { "type", "object" }, { "additionalProperties", true } } } } },
            { "required", nlohmann::json::array( { "surface_id", "patch" } ) } } }
    };
}


namespace
{

nlohmann::json atomicPythonMethodContractsJson()
{
    auto methodContract =
            []( const char* aOperation, const char* aSignature,
                std::initializer_list<const char*> aRequiredArguments )
            {
                nlohmann::json required = nlohmann::json::array();

                for( const char* argument : aRequiredArguments )
                    required.push_back( argument );

                return nlohmann::json{
                    { "emits", aOperation },
                    { "signature", aSignature },
                    { "required_arguments", std::move( required ) }
                };
            };

    return {
        { "create_via",
          methodContract(
                  "pcb.create_via",
                  "create_via(*, position, net='', diameter=None, drill=None, "
                  "layer_pair=None, alias='', metadata=None)",
                  { "position" } ) },
        { "create_track_segment",
          methodContract(
                  "pcb.create_track_segment",
                  "create_track_segment(*, start=None, end=None, parallel_to=None, "
                  "offset=None, layer='', net='', width=None, alias='', metadata=None)",
                  {} ) },
        { "create_track_polyline",
          methodContract(
                  "pcb.create_track_polyline",
                  "create_track_polyline(*, points, layer='', net='', width=None, "
                  "alias='')",
                  { "points" } ) },
        { "create_zone",
          methodContract(
                  "pcb.create_zone",
                  "create_zone(*, outline, layer_set=None, net='', clearance=None, "
                  "priority=None, fill_mode='', alias='', metadata=None)",
                  { "outline" } ) },
        { "create_shape",
          methodContract(
                  "pcb.create_shape",
                  "create_shape(*, shape_type, geometry, layer='', width=None, "
                  "fill=None, alias='', metadata=None)",
                  { "shape_type", "geometry" } ) },
        { "move_items",
          methodContract(
                  "pcb.move_items",
                  "move_items(*, handles, delta=None, target_positions=None)",
                  { "handles" } ) },
        { "delete_items",
          methodContract(
                  "pcb.delete_items",
                  "delete_items(*, handles=None, filter=None)", {} ) },
        { "update_item_geometry",
          methodContract(
                  "pcb.update_item_geometry",
                  "update_item_geometry(*, handle, geometry_patch)",
                  { "handle", "geometry_patch" } ) },
        { "set_item_net",
          methodContract( "pcb.set_item_net", "set_item_net(*, handle, net)",
                          { "handle", "net" } ) },
        { "set_item_layer",
          methodContract(
                  "pcb.set_item_layer",
                  "set_item_layer(*, handle, layer=None, layer_set=None)",
                  { "handle" } ) },
        { "set_item_properties",
          methodContract(
                  "pcb.set_item_properties",
                  "set_item_properties(*, handle, typed_props)",
                  { "handle", "typed_props" } ) },
        { "set_metadata",
          methodContract(
                  "pcb.set_metadata", "set_metadata(*, handle, key_values)",
                  { "handle", "key_values" } ) },
        { "refill_zones",
          methodContract(
                  "pcb.refill_zones",
                  "refill_zones(*, handles=None, affected_area=None, all=False)",
                  {} ) },
        { "rebuild_connectivity",
          methodContract(
                  "pcb.rebuild_connectivity",
                  "rebuild_connectivity(*, scope='session')", {} ) },
        { "run_validation",
          methodContract(
                  "pcb.run_validation",
                  "run_validation(*, scope='session', level=None, offset=0, "
                  "max_results=50)", {} ) },
        { "apply_surface_patch",
          methodContract(
                  "surface.apply_patch",
                  "apply_surface_patch(*, surface_id, patch, table_id='', "
                  "target_scope=None, alias='', write_policy='', "
                  "expected_surface_revision=None, expected_schema_version=None, "
                  "expected_selection_fingerprint=None, expected_overlap_set=None, "
                  "metadata=None)",
                  { "surface_id", "patch" } ) }
    };
}


nlohmann::json queryResultShapesJson()
{
    const nlohmann::json point = {
        { "type", "object" },
        { "required", nlohmann::json::array( { "x", "y" } ) },
        { "properties",
          { { "x", { { "type", "integer" } } },
            { "y", { { "type", "integer" } } } } }
    };
    const nlohmann::json bbox = {
        { "type", "object" },
        { "required", nlohmann::json::array( { "x", "y", "width", "height" } ) }
    };

    return {
        { "query_items",
          { { "return_type", "object" },
            { "items_path", "payload['items']" },
            { "count_paths",
              nlohmann::json::array(
                      { "payload['total_count']", "payload['returned_count']" } ) },
            { "item_fields",
              nlohmann::json::array(
                      { "handle", "uuid", "type", "alias", "layer", "net",
                        "geometry", "selected" } ) } } },
        { "query_board_summary",
          { { "return_type", "object" },
            { "summary_path", "payload['summary']" },
            { "summary_fields",
              nlohmann::json::array(
                      { "items_total", "track_segments", "track_arcs", "vias", "zones",
                        "footprints", "pads", "nets" } ) } } },
        { "item_geometry_by_type",
          { { "track_segment",
              { { "start", point }, { "end", point },
                { "width", { { "type", "integer" } } } } },
            { "track_arc",
              { { "start", point }, { "mid", point }, { "end", point },
                { "width", { { "type", "integer" } } } } },
            { "via",
              { { "position", point },
                { "diameter", { { "type", "integer" } } },
                { "drill", { { "type", "integer" } } },
                { "layer_pair", { { "type", "array" } } } } },
            { "footprint",
              { { "position", point }, { "center", point }, { "bbox", bbox },
                { "size",
                  { { "type", "object" },
                    { "required", nlohmann::json::array( { "width", "height" } ) } } },
                { "area", { { "type", "integer" } } },
                { "orientation_degrees", { { "type", "number" } } },
                { "is_placed", { { "type", "boolean" } } } } },
            { "pad",
              { { "position", point },
                { "number", { { "type", "string" } } },
                { "orientation_degrees", { { "type", "number" } } },
                { "has_hole", { { "type", "boolean" } } } } },
            { "zone", { { "bbox", bbox } } },
            { "shape",
              { { "start", point }, { "end", point },
                { "width", { { "type", "integer" } } },
                { "fill", { { "type", "boolean" } } } } } } }
    };
}


nlohmann::json runScriptExamplesJson( bool aAllowQueryPrefetch )
{
    auto examples = nlohmann::json::array(
            { { { "language", "python" },
                { "metadata", { { "script_id", "create-via-grid" } } },
                { "script",
                  "for row in range(3):\n"
                  "    for col in range(3):\n"
                  "        session.create_via(\n"
                  "            position={'x_mm': 100 + col * 2, "
                  "'y_mm': 80 + row * 2},\n"
                  "            net='GND', diameter=0.6, drill=0.3,\n"
                  "            alias=f'via_{row}_{col}')" } } } );
    if( !aAllowQueryPrefetch )
        return examples;

    examples.push_back( { { "language", "python" },
                { "metadata", { { "script_id", "sort-footprints" } } },
                { "queries",
                  nlohmann::json::array(
                          { { { "kind", "query.items" },
                              { "filter",
                                { { "type", "footprint" },
                                  { "max_items", 1000 } } } } } ) },
                { "script",
                  "query_filter = {'type': 'footprint', 'max_items': 1000}\n"
                  "payload = session.query_items(filter=query_filter)\n"
                  "if payload['truncated']:\n"
                  "    raise ValueError('Footprint query is incomplete')\n"
                  "ordered = sorted(payload['items'], key=lambda i: "
                  "(i['geometry']['area'], i['reference'], i['uuid']))\n"
                  "if ordered:\n"
                  "    # Single staging row, 1 mm between physical bounding boxes.\n"
                  "    left = min(i['geometry']['bbox']['x'] for i in ordered)\n"
                  "    top = min(i['geometry']['bbox']['y'] for i in ordered)\n"
                  "    targets = []\n"
                  "    for item in ordered:\n"
                  "        g = item['geometry']\n"
                  "        box, anchor = g['bbox'], g['position']\n"
                  "        targets.append({'x': left + anchor['x'] - box['x'], "
                  "'y': top + anchor['y'] - box['y']})\n"
                  "        left += box['width'] + 1000000\n"
                  "    session.move_items(handles=[i['handle'] for i in ordered], "
                  "target_positions=targets)" } } );
    examples.push_back( { { "language", "python" },
                { "metadata", { { "script_id", "replace-one-track" } } },
                { "queries",
                  nlohmann::json::array(
                          { { { "kind", "query.items" },
                              { "filter",
                                { { "type", "track_segment" },
                                  { "max_items", 1 } } } } } ) },
                { "script",
                  "query_filter = {'type': 'track_segment', 'max_items': 1}\n"
                  "payload = session.query_items(filter=query_filter)\n"
                  "track = payload['items'][0]\n"
                  "geometry = track['geometry']\n"
                  "session.delete_items(handles=[track['handle']])\n"
                  "session.create_track_segment(\n"
                  "    start=geometry['start'], end=geometry['end'],\n"
                  "    layer=track['layer'], net=track.get('net', ''),\n"
                  "    width=geometry['width'], alias='replacement_track')" } } );
    return examples;
}

} // namespace


nlohmann::json CurrentBoardQueryFilterSchemaJson()
{
    return currentBoardQueryFilterSchemaJson();
}


bool ValidateDeleteFilter( const nlohmann::json& aFilter, wxString& aError )
{
    static const nlohmann::json_schema::json_validator validator( deleteFilterSchema() );
    COLLECTING_JSON_ERROR_HANDLER errors;
    validator.validate( aFilter, errors );
    if( !errors.HasErrors() )
        return true;

    aError = wxS( "DeleteItems filter" ) + errors.FirstError();
    return false;
}


bool ValidateTrackArcGeometryPatch( const nlohmann::json& aPatch, wxString& aError )
{
    if( !aPatch.is_object() || aPatch.empty() )
    {
        aError = wxS( "track_arc geometry_patch requires at least one field." );
        return false;
    }

    auto iu = []( const nlohmann::json& n )
    {
        if( n.is_number_unsigned() )
            return n.get<uint64_t>() <= INT_MAX;
        return n.is_number_integer() && n.get<int64_t>() >= INT_MIN && n.get<int64_t>() <= INT_MAX;
    };

    for( const auto& [key, value] : aPatch.items() )
    {
        if( key == "width" && iu( value ) && value > 0 )
            continue;
        if( ( key == "start" || key == "mid" || key == "end" ) && value.is_object()
            && value.size() == 2 && value.contains( "x" ) && value.contains( "y" )
            && iu( value.at( "x" ) ) && iu( value.at( "y" ) ) )
            continue;

        aError = wxS( "Invalid track_arc geometry field: " ) + wxString::FromUTF8( key )
                 + wxS( ". Expected start/mid/end {x, y} in integer nm, or a positive width." );
        return false;
    }

    return true;
}


bool ValidateTypedProperties( const wxString& aItemType, const nlohmann::json& aPatch,
                              wxString& aError )
{
    const std::string type = aItemType.ToStdString();
    const auto& schemas = typedPropertySchemas();
    const auto found = schemas.find( type );
    if( found == schemas.end() )
    {
        aError = wxS( "No writable typed properties for " ) + aItemType + wxS( "." );
        return false;
    }

    const auto& fields = found->second.at( "properties" );
    for( const auto& [key, value] : aPatch.items() )
    {
        if( aPatch.is_object() && !fields.contains( key ) )
        {
            aError = wxString::Format( wxS( "Property '%s' is not writable on %s." ),
                                       wxString::FromUTF8( key ), aItemType );
            return false;
        }
    }

    static const auto validators = []()
    {
        std::map<std::string, nlohmann::json_schema::json_validator> result;
        for( const auto& [key, schema] : typedPropertySchemas() )
            result.try_emplace( key, schema );
        return result;
    }();
    COLLECTING_JSON_ERROR_HANDLER errors;
    validators.at( type ).validate( aPatch, errors );
    if( !errors.HasErrors() )
        return true;

    aError = aItemType + wxS( " typed_props" ) + errors.FirstError();
    return false;
}


nlohmann::json CurrentBoardQueryItemTypeFilterEnumJson()
{
    return currentBoardItemTypeFilterEnumJson();
}


nlohmann::json RuntimeContractJson( const char* aExecutionTarget,
                                    bool        aAllowQueryPrefetch )
{
    const std::string executionTarget =
            aExecutionTarget ? aExecutionTarget : "";
    const std::string backend =
            executionTarget == "current_board"
                    ? "current_board_operation_loop"
                    : "shared_session_operation_lowering";

    nlohmann::json queryResultContract = {
        { "synchronous_prefetched_facts", aAllowQueryPrefetch },
        { "live_cxx_query_rpc", false },
        { "script_query_helpers",
          aAllowQueryPrefetch
                  ? "emit_operations_or_return_matching_prefetched_facts"
                  : "emit_operations_for_tool_result" }
    };

    if( aAllowQueryPrefetch )
    {
        queryResultContract["accepted_prefetched_fact_shapes"] =
                nlohmann::json::array( { "queries[]" } );
    }

    return { { "backend", backend },
             { "execution_target", executionTarget },
             { "raw_board_access", false },
             { "script_lowers_to_atomic_ops", true },
             { "query_result_contract", queryResultContract },
             { "atomic_operation_entries", AtomicOperationEntriesJson() } };
}


nlohmann::json PythonSdkContractJson( const char* aExecutionTarget,
                                      bool        aAllowQueryPrefetch )
{
    nlohmann::json queryResultContract = {
        { "synchronous_prefetched_facts", aAllowQueryPrefetch },
        { "live_cxx_query_rpc", false },
        { "same_tool_query_prefetch", aAllowQueryPrefetch },
        { "script_query_helpers",
          aAllowQueryPrefetch
                  ? "emit_operations_or_return_matching_prefetched_facts"
                  : "emit_operations_for_tool_result" }
    };

    if( aAllowQueryPrefetch )
    {
        queryResultContract["accepted_prefetched_fact_shapes"] =
                nlohmann::json::array( { "queries[]" } );
        queryResultContract["run_script_queries_argument"] =
                "Use kisurf_run_script.queries[] to prefetch current-board "
                "query.items/query.board_summary/query.nets/"
                "query.unplaced_footprints facts before Python execution "
                "when the script needs those facts for loops, sorting, or "
                "batch planning.";
    }

    nlohmann::json sdk = {
        { "entry_object", "session" },
        { "execution_target", aExecutionTarget ? aExecutionTarget : "" },
        { "script_lowers_to_atomic_ops", true },
        { "query_result_contract", queryResultContract },
        { "execution_model",
          { { "python_phase", "build_typed_atomic_operation_list" },
            { "apply_phase", "validate_and_apply_after_python_finishes" },
            { "query_snapshot", aAllowQueryPrefetch ? "prefetched_current_board_before_mutations"
                                                    : "query_operations_reported_after_execution" },
            { "intermediate_observation", "later_tool_call" },
            { "failed_script_operations_discarded", true } } },
        { "atomic_method_contracts", atomicPythonMethodContractsJson() },
        { "value_conventions",
          { { "point",
              "Use {x_mm,y_mm}, {x,y,units:'mm'}, or [x_mm,y_mm] for explicit "
              "millimeters. Small direct x/y numbers are millimeters; large integers "
              "and geometry returned by queries are KiCad internal units." },
            { "length",
              "Positive numeric values below 1000 are millimeters; large integer "
              "values returned by queries are KiCad internal units." },
            { "handle",
              "Pass the item['handle'] object returned by query_items, a session alias, "
              "or a supported session-local handle id." } } },
        { "common_methods",
          nlohmann::json::array(
                  { "create_via",
                    "create_track_segment",
                    "create_track_polyline",
                    "create_zone",
                    "create_shape",
                    "move_items",
                    "delete_items",
                    "update_item_geometry",
                    "set_item_net",
                    "set_item_layer",
                    "set_item_properties",
                    "set_metadata",
                    "refill_zones",
                    "rebuild_connectivity",
                    "run_validation",
                    "query_board_summary",
                    "query_items",
                    "query_unplaced_footprints",
                    "query_item",
                    "query_selection",
                    "query_nets",
                    "query_layers",
                    "query_design_rules",
                    "query_viewport",
                    "query_activity_timeline" } ) },
        { "method_details",
          { { "move_items",
              { { "supports_handles", true },
                { "supports_target_positions", true },
                { "target_positions_shapes",
                  nlohmann::json::array(
                          { "single_point", "ordered_array", "keyed_map" } ) },
                { "example",
                  "session.move_items(handles=[item['handle']], "
                  "target_positions=[{'x_mm': 20, 'y_mm': 7}])" } } },
            { "delete_items",
              { { "supports_handles", true },
                { "supports_filter", true },
                { "example",
                  "session.delete_items(filter={'type':'routing'})" } } } } },
        { "example",
          "for row in range(3):\n"
          "    for col in range(3):\n"
          "        session.create_via(position={'x_mm': 100 + col * 2, "
          "'y_mm': 80 + row * 2}, net='GND', diameter=0.6, "
          "drill=0.3, alias=f'via_{row}_{col}')" }
    };
    if( aAllowQueryPrefetch )
    {
        sdk["query_result_shapes"] = queryResultShapesJson();
        auto& methods = sdk["method_details"];
        methods["query_items"] = {
            { "prefetch_kind", "query.items" }, { "same_filter_required", true },
            { "returns_prefetched_fact", true }, { "items_path", "payload['items']" },
            { "example", "items = session.query_items(filter=query_filter)['items']" }
        };
        methods["query_board_summary"] = {
            { "prefetch_kind", "query.board_summary" }, { "returns_prefetched_fact", true },
            { "summary_path", "payload['summary']" }
        };
        methods["query_nets"] = { { "prefetch_kind", "query.nets" }, { "returns_prefetched_fact", true } };
        methods["query_unplaced_footprints"] = {
            { "prefetch_kind", "query.unplaced_footprints" }, { "returns_prefetched_fact", true },
            { "example", "unplaced = session.query_unplaced_footprints()" }
        };
    }
    return sdk;
}


nlohmann::json RunScriptParametersJson( const char* aExecutionTarget,
                                        bool        aAllowQueryPrefetch,
                                        uint64_t    aMaxOperationCount )
{
    nlohmann::json runtimeContract =
            RuntimeContractJson( aExecutionTarget, aAllowQueryPrefetch );
    const std::string executionTarget =
            aExecutionTarget ? aExecutionTarget : "";

    if( executionTarget == "hidden_attempt" )
        runtimeContract["live_board_touched_before_accept"] = false;

    // Some provider bridges discard schema examples and $defs but keep property descriptions.
    std::string scriptDescription =
            "Python code. The SDK object session is already bound; no import or raw board access. "
            "Independent examples (choose arguments for the task): "
            "session.create_via(position={'x_mm': 10, 'y_mm': 10}, net='GND', "
            "diameter=0.6, drill=0.3, alias='V1') creates a 0.6 mm via with a 0.3 mm hole. "
            "session.move_items(handles=[ref], delta={'x_mm': 0.5, 'y_mm': 0}) moves right 0.5 mm. "
            "session.delete_items(handles=[ref]) removes that item. ";

    scriptDescription += executionTarget == "hidden_attempt"
            ? "Use the attempt item's handle or its session alias for ref. For a blank table cell, "
              "use the IDs from observation_read and a proposed value: "
              "session.apply_surface_patch(surface_id=surface_id, table_id=table_id, "
              "patch={'kind':'SurfacePatch','operations':[{'op':'set_cell','row_id':row_id,"
              "'column_id':column_id,'value':value}]}, write_policy='fill_empty_only')."
            : "For a queried live board item, ref = item['uuid'] (UUID string).";

    if( aAllowQueryPrefetch )
    {
        scriptDescription +=
                " Use queries[] when Python logic needs observed facts for "
                "loops, sorting, or batch planning. A queries[] filter and "
                "the filter passed to the matching session query helper must "
                "exactly match. session.query_items(...) returns a payload "
                "object; read its item array as payload['items'] rather than "
                "iterating the payload object. Prefetched facts describe the "
                "board before this script's mutations.";
    }
    else
    {
        scriptDescription +=
                " Query helpers emit query operations for the tool result; "
                 "this profile does not support same-tool query prefetch.";
    }

    scriptDescription +=
            " Python builds typed operations first; the runtime validates and "
            "applies them only after Python finishes. Observe mutation results "
            "with a later tool call, not with a query after a mutation inside "
            "the same script.";

    nlohmann::json properties =
            { { "script",
                { { "type", "string" },
                  { "description", scriptDescription } } },
              { "language",
                { { "type", "string" },
                  { "enum", nlohmann::json::array( { "python" } ) },
                  { "description",
                    "Script language. The current KiSurf runtime supports only "
                    "python." } } },
              { "metadata",
                { { "type", "object" },
                  { "description",
                    "Optional factual metadata for observability. The current "
                    "schema accepts only script_id." },
                  { "properties",
                    { { "script_id",
                        { { "type", "string" },
                          { "description",
                            "Model-provided identifier for tracing this script "
                            "execution in logs and tool results." } } } } },
                  { "additionalProperties", false } } },
              { "max_operation_count",
                { { "type", "integer" },
                  { "minimum", 1 },
                  { "maximum", aMaxOperationCount },
                  { "description",
                    "Optional cap on operations emitted by this script within "
                    "the active execution target." } } } };

    if( aAllowQueryPrefetch )
        properties["queries"] = runScriptQueriesSchemaJson();

    return { { "type", "object" },
             { "required", nlohmann::json::array( { "script" } ) },
             { "$defs",
               { { "script_runtime_contract", runtimeContract },
                 { "python_sdk_contract",
                   PythonSdkContractJson( aExecutionTarget,
                                           aAllowQueryPrefetch ) } } },
             { "examples", runScriptExamplesJson( aAllowQueryPrefetch ) },
             { "properties", properties },
             { "additionalProperties", false } };
}

}
