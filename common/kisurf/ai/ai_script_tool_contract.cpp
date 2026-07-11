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

#include <nlohmann/json.hpp>

namespace KISURF_AI_SCRIPT_TOOL_CONTRACT
{

namespace
{

constexpr int RUN_SCRIPT_QUERY_ITEM_LIMIT = 1000;


nlohmann::json currentBoardItemTypeFilterEnumJson()
{
    return nlohmann::json::array(
            { "routing", "track_segment", "via", "zone", "footprint",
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


nlohmann::json lengthSchema( const char* aDescription, double aMinimum )
{
    const std::string description =
            std::string( aDescription )
            + " Accepts internal integer units, or a positive number below "
              "1000 as millimeters.";

    return { { "type", "number" },
             { "minimum", aMinimum },
             { "description", description } };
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


nlohmann::json queryItemsFilterSchema()
{
    return { { "type", "object" },
             { "description", "Optional current-board item filter." },
             { "additionalProperties", false },
             { "properties",
               { { "type",
                   currentBoardItemTypeFilterSchemaJson() },
                 { "net", { { "type", "string" } } },
                 { "layer", { { "type", "string" } } },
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


nlohmann::json typedPropertiesSchema()
{
    return { { "type", "object" },
             { "additionalProperties", true },
             { "description",
               "Typed property patch for existing PCB items. Supported fields are "
               "applied according to the target item type." },
             { "properties",
               { { "diameter", { { "type", "integer" }, { "minimum", 1 } } },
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
                 { "orientation_degrees", { { "type", "number" } } } } } };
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
                    { "allOf", nlohmann::json::array( { queryItemsFilterSchema() } ) } } } } },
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


nlohmann::json AtomicOperationParametersJson()
{
    return {
        { "type", "object" },
        { "required", nlohmann::json::array( { "kind", "arguments" } ) },
        { "$defs", { { "operation_contracts", OperationContractsJson() } } },
        { "properties",
          { { "kind",
              { { "type", "string" },
                { "enum", AtomicOperationEntriesJson() },
                { "description", "Approved typed atomic operation to run." } } },
            { "arguments",
              { { "type", "object" },
                { "description",
                  "Arguments for the selected atomic operation. Per-kind "
                  "contracts are published in $defs.operation_contracts." },
                { "additionalProperties", true } } } } },
        { "additionalProperties", false }
    };
}


nlohmann::json CurrentBoardQueryFilterSchemaJson()
{
    return currentBoardQueryFilterSchemaJson();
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

    return {
        { "entry_object", "session" },
        { "execution_target", aExecutionTarget ? aExecutionTarget : "" },
        { "script_lowers_to_atomic_ops", true },
        { "query_result_contract", queryResultContract },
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
                  "session.move_items(handles=[item['handle'] for item in "
                  "ordered], target_positions=[{'x': 10000000 + i * "
                  "2000000, 'y': 7000000} for i, item in "
                  "enumerate(ordered)])" } } },
            { "delete_items",
              { { "supports_handles", true },
                { "supports_filter", true },
                { "example",
                  "session.delete_items(filter={'type':'routing'})" } } },
            { "query_unplaced_footprints",
              { { "prefetch_kind", "query.unplaced_footprints" },
                { "returns_prefetched_fact", true },
                { "example",
                  "unplaced = session.query_unplaced_footprints()" } } } } },
        { "example",
          "for row in range(3):\n"
          "    for col in range(3):\n"
          "        session.create_via(position={'x': 1000 + col * 1000, "
          "'y': 2000 + row * 1000}, net='GND', diameter=600000, "
          "drill=300000, alias=f'via_{row}_{col}')" }
    };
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

    std::string scriptDescription =
            "Python code executed by the KiSurf script runtime. "
            "The script entry object is session; call methods such "
            "as session.create_via(...), session.create_track_segment(...), "
            "session.create_track_polyline(...), session.move_items(...), "
            "session.delete_items(...), session.query_items(...), and "
            "session.query_board_summary() or "
            "session.query_unplaced_footprints(). The runtime profile binds "
            "this tool to the declared execution target; scripts never "
            "receive raw board access.";

    if( aAllowQueryPrefetch )
    {
        scriptDescription +=
                " Use queries[] when Python logic needs observed facts for "
                "loops, sorting, or batch planning.";
    }
    else
    {
        scriptDescription +=
                " Query helpers emit query operations for the tool result; "
                "this profile does not support same-tool query prefetch.";
    }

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
               { { "operation_contracts", OperationContractsJson() },
                 { "script_runtime_contract", runtimeContract },
                 { "python_sdk_contract",
                   PythonSdkContractJson( aExecutionTarget,
                                          aAllowQueryPrefetch ) } } },
             { "properties", properties },
             { "additionalProperties", false } };
}

}
