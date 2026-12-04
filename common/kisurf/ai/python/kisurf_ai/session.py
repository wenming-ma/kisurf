import ast
import contextlib
import inspect
import io
import json
import math
import traceback
from typing import Any


SDK_NAME = "kisurf-ai-session-sdk"
__version__ = "0.1.0"
PROTOCOL_VERSION = "kisurf.ai.session.v1"
_INTERNAL_SESSION_METHODS = frozenset({"emit", "facts", "to_result"})


class QueryResultUnavailableError(RuntimeError):
    def __init__(self, kind: str, filter_value: dict[str, Any] | None = None) -> None:
        self.kind = str(kind)
        self.filter = _clean(filter_value or {})
        super().__init__(
            "No exactly matching prefetched query result is available for "
            f"kind={self.kind} filter={json.dumps(self.filter, separators=(',', ':'))}."
        )


class DeferredQueryResult:
    def __init__(self, kind: str, filter_value: dict[str, Any] | None = None) -> None:
        self._kind = str(kind)
        self._filter = _clean(filter_value or {})

    def _unavailable(self) -> None:
        raise QueryResultUnavailableError(self._kind, self._filter)

    def __getitem__(self, key: Any) -> Any:
        self._unavailable()

    def __iter__(self):
        self._unavailable()

    def __len__(self) -> int:
        self._unavailable()

    def __bool__(self) -> bool:
        self._unavailable()

    def __getattr__(self, name: str) -> Any:
        self._unavailable()

    def get(self, key: Any, default: Any = None) -> Any:
        del key, default
        self._unavailable()

    def keys(self) -> Any:
        self._unavailable()

    def values(self) -> Any:
        self._unavailable()

    def items(self) -> Any:
        self._unavailable()


class KiSurfSession:
    def __init__(self, request: dict[str, Any] | None = None,
                 event_sink: Any | None = None) -> None:
        self._request = request or {}
        self._event_sink = event_sink
        self._operations: list[dict[str, Any]] = []
        self._events: list[dict[str, Any]] = []
        self._step_label = ""
        prefetched = self._request.get("prefetched_facts", {})
        self._prefetched_facts = prefetched if isinstance(prefetched, dict) else {}

    @contextlib.contextmanager
    def step(self, label: str):
        previous_label = self._step_label
        self._step_label = label
        try:
            yield self
        finally:
            if not self._step_label:
                self._step_label = previous_label

    def emit(self, kind: str, **arguments: Any) -> None:
        self._operations.append({"kind": kind, "arguments": _clean(arguments)})

    def event(self, kind: str, *, message: str = "",
              payload: dict[str, Any] | list[Any] | None = None) -> None:
        event = {
            "kind": str(kind),
            "message": str(message),
            "payload": _clean(payload or {}),
        }
        self._events.append(event)

        if self._event_sink:
            self._event_sink(event)

    def checkpoint(self, name: str) -> None:
        self.emit("session.checkpoint", name=name)

    def rollback_to(self, checkpoint_id: int | None = None, *, name: str = "") -> None:
        args: dict[str, Any] = {}

        if checkpoint_id is not None:
            args["checkpoint_id"] = int(checkpoint_id)

        _set_optional(args, "checkpoint_name", name)

        if not args:
            raise ValueError("rollback_to requires checkpoint_id or name")

        self.emit("session.rollback_to", **args)

    def point_relative_to(self, reference: Any, *, anchor: str = "center",
                          offset: Any = None) -> dict[str, Any]:
        point: dict[str, Any] = {"relative_to": reference}
        _set_optional(point, "anchor", anchor)
        _set_optional(point, "offset", offset)
        return point

    def point_between(self, first: Any, second: Any, *, t: float | None = None,
                      percent: float | None = None, offset: Any = None) -> dict[str, Any]:
        point: dict[str, Any] = {"between": [first, second]}
        _set_optional(point, "t", t)
        _set_optional(point, "percent", percent)
        _set_optional(point, "offset", offset)
        return point

    def create_via(self, *, position: Any, net: str = "", diameter: Any = None,
                   drill: Any = None, layer_pair: Any = None, alias: str = "",
                   metadata: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {"position": position}
        _set_optional(args, "net", net)
        _set_optional(args, "diameter", diameter)
        _set_optional(args, "drill", drill)
        _set_optional(args, "layer_pair", layer_pair)
        _set_optional(args, "alias", alias)
        _set_optional(args, "metadata", metadata)
        self.emit("pcb.create_via", **args)

    def create_track_segment(self, *, start: Any = None, end: Any = None,
                             parallel_to: Any = None, offset: Any = None,
                             layer: str = "", net: str = "", width: Any = None,
                             alias: str = "",
                             metadata: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {}
        _set_optional(args, "start", start)
        _set_optional(args, "end", end)
        _set_optional(args, "parallel_to", parallel_to)
        _set_optional(args, "offset", offset)
        _set_optional(args, "layer", layer)
        _set_optional(args, "net", net)
        _set_optional(args, "width", width)
        _set_optional(args, "alias", alias)
        _set_optional(args, "metadata", metadata)
        self.emit("pcb.create_track_segment", **args)

    def create_parallel_track_segment(self, *, parallel_to: Any, offset: Any,
                                      layer: str = "", net: str = "",
                                      width: Any = None, alias: str = "",
                                      metadata: dict[str, Any] | None = None) -> None:
        self.create_track_segment(
            parallel_to=parallel_to,
            offset=offset,
            layer=layer,
            net=net,
            width=width,
            alias=alias,
            metadata=metadata,
        )

    def create_track_polyline(self, *, points: list[Any], layer: str = "",
                              net: str = "", width: Any = None, alias: str = "") -> None:
        args: dict[str, Any] = {"points": points}
        _set_optional(args, "layer", layer)
        _set_optional(args, "net", net)
        _set_optional(args, "width", width)
        _set_optional(args, "alias", alias)
        self.emit("pcb.create_track_polyline", **args)

    def create_zone(self, *, outline: Any, layer_set: Any = None, net: str = "",
                    clearance: Any = None, priority: Any = None, fill_mode: str = "",
                    alias: str = "", metadata: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {"outline": outline}
        _set_optional(args, "layer_set", layer_set)
        _set_optional(args, "net", net)
        _set_optional(args, "clearance", clearance)
        _set_optional(args, "priority", priority)
        _set_optional(args, "fill_mode", fill_mode)
        _set_optional(args, "alias", alias)
        _set_optional(args, "metadata", metadata)
        self.emit("pcb.create_zone", **args)

    def create_shape(self, *, shape_type: str, geometry: Any, layer: str = "",
                     width: Any = None, fill: Any = None, alias: str = "",
                     metadata: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {"shape_type": shape_type, "geometry": geometry}
        _set_optional(args, "layer", layer)
        _set_optional(args, "width", width)
        _set_optional(args, "fill", fill)
        _set_optional(args, "alias", alias)
        _set_optional(args, "metadata", metadata)
        self.emit("pcb.create_shape", **args)

    def move_items(self, *, handles: list[Any], delta: Any = None,
                   target_positions: Any = None) -> None:
        args: dict[str, Any] = {"handles": handles}
        _set_optional(args, "delta", delta)
        _set_optional(args, "target_positions", target_positions)
        self.emit("pcb.move_items", **args)

    def delete_items(self, *, handles: list[Any] | None = None,
                     filter: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {}
        _set_optional(args, "handles", handles)
        _set_optional(args, "filter", filter)

        if not args:
            raise ValueError("delete_items requires handles or filter")

        self.emit("pcb.delete_items", **args)

    def update_item_geometry(self, *, handle: Any, geometry_patch: Any) -> None:
        self.emit("pcb.update_item_geometry", handle=handle, geometry_patch=geometry_patch)

    def set_item_net(self, *, handle: Any, net: str) -> None:
        self.emit("pcb.set_item_net", handle=handle, net=net)

    def set_item_layer(self, *, handle: Any, layer: Any = None,
                       layer_set: Any = None) -> None:
        args: dict[str, Any] = {"handle": handle}
        _set_optional(args, "layer", layer)
        _set_optional(args, "layer_set", layer_set)
        self.emit("pcb.set_item_layer", **args)

    def set_item_properties(self, *, handle: Any, typed_props: dict[str, Any]) -> None:
        self.emit("pcb.set_item_properties", handle=handle, typed_props=typed_props)

    def set_metadata(self, *, handle: Any, key_values: dict[str, Any]) -> None:
        self.emit("pcb.set_metadata", handle=handle, key_values=key_values)

    def refill_zones(self, *, handles: list[Any] | None = None,
                     affected_area: Any = None, all: bool = False) -> None:
        args: dict[str, Any] = {"all": all}
        _set_optional(args, "handles", handles)
        _set_optional(args, "affected_area", affected_area)
        self.emit("pcb.refill_zones", **args)

    def rebuild_connectivity(self, *, scope: Any = "session") -> None:
        self.emit("pcb.rebuild_connectivity", scope=scope)

    def run_validation(self, *, scope: Any = "session", level: str | None = None,
                       offset: int = 0, max_results: int = 50) -> None:
        args = {"scope": scope, "offset": offset, "max_results": max_results}
        _set_optional(args, "level", level)
        self.emit("pcb.run_validation", **args)

    def apply_surface_patch(self, *, surface_id: str, patch: dict[str, Any],
                            table_id: str = "", target_scope: Any = None,
                            alias: str = "",
                            write_policy: str = "",
                            expected_surface_revision: Any = None,
                            expected_schema_version: Any = None,
                            expected_selection_fingerprint: Any = None,
                            expected_overlap_set: Any = None,
                            metadata: dict[str, Any] | None = None) -> None:
        args: dict[str, Any] = {
            "surface_id": surface_id,
            "patch": patch,
        }
        _set_optional(args, "table_id", table_id)
        _set_optional(args, "target_scope", target_scope)
        _set_optional(args, "alias", alias)
        _set_optional(args, "write_policy", write_policy)
        _set_optional(args, "expected_surface_revision", expected_surface_revision)
        _set_optional(args, "expected_schema_version", expected_schema_version)
        _set_optional(args, "expected_selection_fingerprint",
                      expected_selection_fingerprint)
        _set_optional(args, "expected_overlap_set", expected_overlap_set)
        _set_optional(args, "metadata", metadata)
        self.emit("surface.apply_patch", **args)

    def apply_surface_patch_ops(self, *, surface_id: str,
                                operations: list[dict[str, Any]],
                                table_id: str = "", target_scope: Any = None,
                                alias: str = "",
                                write_policy: str = "",
                                expected_surface_revision: Any = None,
                                expected_schema_version: Any = None,
                                expected_selection_fingerprint: Any = None,
                                expected_overlap_set: Any = None,
                                metadata: dict[str, Any] | None = None) -> None:
        if not operations:
            raise ValueError("apply_surface_patch_ops requires operations")

        self.apply_surface_patch(
            surface_id=surface_id,
            table_id=table_id,
            target_scope=target_scope,
            patch={"kind": "SurfacePatch", "operations": operations},
            alias=alias,
            write_policy=write_policy,
            expected_surface_revision=expected_surface_revision,
            expected_schema_version=expected_schema_version,
            expected_selection_fingerprint=expected_selection_fingerprint,
            expected_overlap_set=expected_overlap_set,
            metadata=metadata,
        )

    def surface_set_cell_op(self, *, row_id: str, column_id: str, value: Any,
                            table_id: str = "") -> dict[str, Any]:
        op: dict[str, Any] = {
            "op": "set_cell",
            "row_id": row_id,
            "column_id": column_id,
            "value": value,
        }
        _set_optional(op, "table_id", table_id)
        return op

    def surface_fill_row_op(self, *, row_id: str,
                            values: dict[str, Any],
                            table_id: str = "") -> dict[str, Any]:
        if not isinstance(values, dict) or not values:
            raise ValueError("surface_fill_row_op requires non-empty values")

        op: dict[str, Any] = {
            "op": "fill_row",
            "row_id": row_id,
            "values": values,
        }
        _set_optional(op, "table_id", table_id)
        return op

    def surface_fill_column_op(self, *, column_id: str,
                               values: dict[str, Any],
                               table_id: str = "") -> dict[str, Any]:
        if not isinstance(values, dict) or not values:
            raise ValueError("surface_fill_column_op requires non-empty values")

        op: dict[str, Any] = {
            "op": "fill_column",
            "column_id": column_id,
            "values": values,
        }
        _set_optional(op, "table_id", table_id)
        return op

    def surface_fill_range_op(self, *,
                              cells: list[dict[str, Any]],
                              table_id: str = "") -> dict[str, Any]:
        if not cells:
            raise ValueError("surface_fill_range_op requires cells")

        op: dict[str, Any] = {
            "op": "fill_range",
            "cells": cells,
        }
        _set_optional(op, "table_id", table_id)
        return op

    def surface_set_field_op(self, *, field_id: str,
                             value: Any) -> dict[str, Any]:
        return {
            "op": "set_field",
            "field_id": field_id,
            "value": value,
        }

    def surface_set_property_op(self, *, property_id: str,
                                value: Any) -> dict[str, Any]:
        return {
            "op": "set_property",
            "property_id": property_id,
            "value": value,
        }

    def fill_surface_row(self, *, surface_id: str, row_id: str,
                         values: dict[str, Any], table_id: str = "",
                         **patch_options: Any) -> None:
        self.apply_surface_patch_ops(
            surface_id=surface_id,
            table_id=table_id,
            operations=[self.surface_fill_row_op(row_id=row_id, values=values)],
            **patch_options,
        )

    def fill_surface_column(self, *, surface_id: str, column_id: str,
                            values: dict[str, Any], table_id: str = "",
                            **patch_options: Any) -> None:
        self.apply_surface_patch_ops(
            surface_id=surface_id,
            table_id=table_id,
            operations=[
                self.surface_fill_column_op(column_id=column_id, values=values)
            ],
            **patch_options,
        )

    def fill_surface_range(self, *, surface_id: str,
                           cells: list[dict[str, Any]], table_id: str = "",
                           **patch_options: Any) -> None:
        self.apply_surface_patch_ops(
            surface_id=surface_id,
            table_id=table_id,
            operations=[self.surface_fill_range_op(cells=cells)],
            **patch_options,
        )

    def set_surface_property(self, *, surface_id: str, property_id: str,
                             value: Any, **patch_options: Any) -> None:
        self.apply_surface_patch_ops(
            surface_id=surface_id,
            operations=[
                self.surface_set_property_op(property_id=property_id, value=value)
            ],
            **patch_options,
        )

    def facts(self) -> dict[str, Any]:
        return _clean(self._prefetched_facts)

    def query_board_summary(self) -> Any:
        prefetched = self._prefetched_query_result("query.board_summary", None)

        if prefetched is not None:
            return prefetched

        self.emit("query.board_summary")
        return DeferredQueryResult("query.board_summary")

    def query_items(self, *, filter: dict[str, Any] | None = None) -> Any:
        prefetched = self._prefetched_query_result("query.items", filter)

        if prefetched is not None:
            return prefetched

        args: dict[str, Any] = {}
        _set_optional(args, "filter", filter)
        self.emit("query.items", **args)
        return DeferredQueryResult("query.items", filter)

    def query_unplaced_footprints(self) -> Any:
        prefetched = self._prefetched_query_result(
            "query.unplaced_footprints", None
        )

        if prefetched is not None:
            return prefetched

        self.emit("query.unplaced_footprints")
        return DeferredQueryResult("query.unplaced_footprints")

    def query_item(self, *, handle: Any = None, alias: str = "") -> Any:
        args: dict[str, Any] = {}
        _set_optional(args, "handle", handle)
        _set_optional(args, "alias", alias)

        prefetched = self._prefetched_query_result("query.item", args)

        if prefetched is not None:
            return prefetched

        self.emit("query.item", **args)
        return DeferredQueryResult("query.item", args)

    def query_selection(self) -> Any:
        self.emit("query.selection")
        return DeferredQueryResult("query.selection")

    def query_nets(self) -> Any:
        prefetched = self._prefetched_query_result("query.nets", None)

        if prefetched is not None:
            return prefetched

        self.emit("query.nets")
        return DeferredQueryResult("query.nets")

    def query_layers(self) -> Any:
        self.emit("query.layers")
        return DeferredQueryResult("query.layers")

    def query_design_rules(self) -> Any:
        self.emit("query.design_rules")
        return DeferredQueryResult("query.design_rules")

    def query_viewport(self) -> Any:
        self.emit("query.viewport")
        return DeferredQueryResult("query.viewport")

    def query_activity_timeline(self) -> Any:
        self.emit("query.activity_timeline")
        return DeferredQueryResult("query.activity_timeline")

    def observe_step(self, *, step_id: int) -> None:
        self.emit("observe.step", step_id=step_id)

    def render_preview(self, *, region: Any = None, layer_mask: list[Any] | None = None,
                       mode: str = "native") -> None:
        args: dict[str, Any] = {}
        _set_optional(args, "region", region)
        _set_optional(args, "layer_mask", layer_mask)
        _set_optional(args, "mode", mode)
        self.emit("render.preview", **args)

    def _prefetched_query_result(self, kind: str,
                                filter: dict[str, Any] | None) -> Any | None:
        queries = _prefetched_queries(self._prefetched_facts)
        normalized_filter = _normalize_query_filter(filter or {})

        for query in queries:
            if not isinstance(query, dict):
                continue

            if str(query.get("kind", "")) != kind:
                continue

            query_filter = query.get("filter", {})
            query_filter = query_filter if isinstance(query_filter, dict) else {}

            if _normalize_query_filter(query_filter) != normalized_filter:
                continue

            if "result" in query:
                return _clean(query["result"])

        return None

    def create_via_ring(self, *, center: dict[str, float], radius: float, count: int,
                        net: str = "", diameter: Any = None, drill: Any = None,
                        layer_pair: Any = None, alias_prefix: str = "via",
                        metadata: dict[str, Any] | None = None) -> None:
        if count <= 0:
            raise ValueError("count must be positive")

        cx = float(center["x"])
        cy = float(center["y"])

        for index in range(count):
            theta = 2.0 * math.pi * index / count
            self.create_via(
                position={"x": cx + radius * math.cos(theta), "y": cy + radius * math.sin(theta)},
                net=net,
                diameter=diameter,
                drill=drill,
                layer_pair=layer_pair,
                alias=f"{alias_prefix}_{index}",
                metadata=metadata,
            )

    def create_annular_zone(self, *, center: dict[str, float], inner_radius: float,
                            outer_radius: float, segments: int = 64,
                            layer_set: Any = None, net: str = "",
                            clearance: Any = None, priority: Any = None,
                            fill_mode: str = "", alias: str = "",
                            metadata: dict[str, Any] | None = None) -> None:
        if segments < 3:
            raise ValueError("segments must be at least 3")
        if inner_radius <= 0 or outer_radius <= 0:
            raise ValueError("radii must be positive")
        if outer_radius <= inner_radius:
            raise ValueError("outer_radius must be greater than inner_radius")

        outline = {
            "type": "annulus",
            "center": {"x": float(center["x"]), "y": float(center["y"])},
            "inner_radius": float(inner_radius),
            "outer_radius": float(outer_radius),
            "outer": _circle_points(center=center, radius=outer_radius, count=segments),
            "inner": list(reversed(_circle_points(center=center, radius=inner_radius,
                                                  count=segments))),
        }

        self.create_zone(
            outline=outline,
            layer_set=layer_set,
            net=net,
            clearance=clearance,
            priority=priority,
            fill_mode=fill_mode,
            alias=alias,
            metadata=metadata,
        )

    def stitch_zone(self, *, center: dict[str, float], radius: float, count: int,
                    net: str = "", diameter: Any = None, drill: Any = None,
                    layer_pair: Any = None, alias_prefix: str = "stitch",
                    metadata: dict[str, Any] | None = None) -> None:
        self.create_via_ring(
            center=center,
            radius=radius,
            count=count,
            net=net,
            diameter=diameter,
            drill=drill,
            layer_pair=layer_pair,
            alias_prefix=alias_prefix,
            metadata=metadata,
        )

    def fanout_pad(self, *, pad_position: Any, via_position: Any, layer: str,
                   net: str = "", width: Any = None, via_diameter: Any = None,
                   via_drill: Any = None, layer_pair: Any = None,
                   alias_prefix: str = "fanout",
                   metadata: dict[str, Any] | None = None) -> None:
        self.create_track_segment(
            start=pad_position,
            end=via_position,
            layer=layer,
            net=net,
            width=width,
            alias=f"{alias_prefix}_escape",
            metadata=metadata,
        )
        self.create_via(
            position=via_position,
            net=net,
            diameter=via_diameter,
            drill=via_drill,
            layer_pair=layer_pair,
            alias=f"{alias_prefix}_via",
            metadata=metadata,
        )

    def to_result(self, *, ok: bool = True, error_code: str = "", message: str = "",
                  stdout: str = "", stderr: str = "",
                  include_operations: bool = True) -> dict[str, Any]:
        return {
            "protocol": PROTOCOL_VERSION,
            "type": "script_result",
            "sdk": {
                "name": SDK_NAME,
                "version": __version__,
                "protocol": PROTOCOL_VERSION,
            },
            "session": _clean(self._request.get("session", {})),
            "ok": ok,
            "error_code": error_code,
            "message": message,
            "stdout": stdout,
            "stderr": stderr,
            "step_label": self._step_label,
            "rollback_on_error": True,
            "events": self._events,
            "operations": self._operations if include_operations else [],
        }


def _source_excerpt(script_text: str, line_number: int | None) -> str:
    if not line_number or line_number < 1:
        return ""

    lines = script_text.splitlines()

    if line_number > len(lines):
        return ""

    return lines[line_number - 1].strip()


def _script_exception_line(exc: BaseException) -> int | None:
    frames = traceback.extract_tb(exc.__traceback__)

    for frame in reversed(frames):
        if frame.filename == "<string>":
            return int(frame.lineno)

    return int(frames[-1].lineno) if frames else None


def _session_sdk_methods(session: KiSurfSession) -> list[str]:
    return sorted(
        name
        for name in dir(session)
        if (
            not name.startswith("_")
            and name not in _INTERNAL_SESSION_METHODS
            and callable(getattr(session, name, None))
        )
    )


def _script_preflight(script_text: str, session: KiSurfSession) -> dict[str, Any] | None:
    try:
        tree = ast.parse(script_text, filename="<string>", mode="exec")
    except SyntaxError as exc:
        line = int(exc.lineno) if exc.lineno else None
        return {
            "error_code": "python_syntax_error",
            "message": str(exc.msg),
            "failed_stage": "python_syntax",
            "line": line,
            "column": int(exc.offset) if exc.offset else None,
            "source_excerpt": _source_excerpt(script_text, line),
        }

    valid_methods = _session_sdk_methods(session)

    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue

        function = node.func

        if not isinstance(function, ast.Attribute):
            continue

        if not isinstance(function.value, ast.Name) or function.value.id != "session":
            continue

        method_name = function.attr
        method = getattr(session, method_name, None)
        line = int(getattr(node, "lineno", 0)) or None

        if method_name not in valid_methods or not callable(method):
            return {
                "error_code": "python_sdk_method_not_found",
                "message": f"Unknown KiSurf session SDK method: session.{method_name}",
                "failed_stage": "sdk_preflight",
                "method": method_name,
                "line": line,
                "source_excerpt": _source_excerpt(script_text, line),
                "valid_methods": valid_methods,
            }

        if any(isinstance(argument, ast.Starred) for argument in node.args):
            continue

        if any(keyword.arg is None for keyword in node.keywords):
            continue

        signature = inspect.signature(method)
        positional = [object() for _ in node.args]
        keywords = {str(keyword.arg): object() for keyword in node.keywords}

        try:
            signature.bind(*positional, **keywords)
        except TypeError as exc:
            return {
                "error_code": "python_sdk_signature_error",
                "message": (
                    f"session.{method_name} call does not match "
                    f"{method_name}{signature}: {exc}"
                ),
                "failed_stage": "sdk_preflight",
                "method": method_name,
                "line": line,
                "source_excerpt": _source_excerpt(script_text, line),
                "expected_signature": f"session.{method_name}{signature}",
                "provided_positional_count": len(node.args),
                "provided_keywords": [str(keyword.arg) for keyword in node.keywords],
            }

    return None


def run_script(request_json: str, namespace: dict[str, Any] | None = None,
               event_sink: Any | None = None) -> str:
    request = json.loads(request_json)
    session = KiSurfSession(request, event_sink=event_sink)
    scope = namespace if namespace is not None else {}
    scope["session"] = session
    scope.setdefault("math", math)

    stdout = io.StringIO()
    stderr = io.StringIO()
    script_text = str(request.get("script", {}).get("text", ""))
    preflight = _script_preflight(script_text, session)

    if preflight is not None:
        session.event(
            "script.preflight_error",
            message=str(preflight.get("message", "")),
            payload=preflight,
        )
        return json.dumps(
            session.to_result(
                ok=False,
                error_code=str(preflight.get("error_code", "python_preflight_error")),
                message=str(preflight.get("message", "")),
                stdout=stdout.getvalue(),
                stderr=stderr.getvalue(),
                include_operations=False,
            ),
            separators=(",", ":"),
        )

    try:
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            exec(script_text, scope, scope)
    except QueryResultUnavailableError as exc:
        line = _script_exception_line(exc)
        diagnostics = {
            "error_code": "query_result_unavailable",
            "failed_stage": "python_execution",
            "exception_type": type(exc).__name__,
            "message": str(exc),
            "line": line,
            "source_excerpt": _source_excerpt(script_text, line),
            "query_kind": exc.kind,
            "filter": exc.filter,
            "required_prefetch_kind": exc.kind,
        }
        session.event(
            "script.query_result_unavailable",
            message=str(exc),
            payload=diagnostics,
        )
        traceback.print_exc(file=stderr)
        return json.dumps(
            session.to_result(
                ok=False,
                error_code="query_result_unavailable",
                message=str(exc),
                stdout=stdout.getvalue(),
                stderr=stderr.getvalue(),
                include_operations=False,
            ),
            separators=(",", ":"),
        )
    except KeyboardInterrupt:
        traceback.print_exc(file=stderr)
        return json.dumps(
            session.to_result(
                ok=False,
                error_code="python_cancelled",
                message="session cancelled",
                stdout=stdout.getvalue(),
                stderr=stderr.getvalue(),
                include_operations=False,
            ),
            separators=(",", ":"),
        )
    except Exception as exc:
        line = _script_exception_line(exc)
        diagnostics = {
            "error_code": "python_exception",
            "failed_stage": "python_execution",
            "exception_type": type(exc).__name__,
            "message": str(exc),
            "line": line,
            "source_excerpt": _source_excerpt(script_text, line),
        }
        session.event(
            "script.python_exception",
            message=str(exc),
            payload=diagnostics,
        )
        traceback.print_exc(file=stderr)
        return json.dumps(
            session.to_result(
                ok=False,
                error_code="python_exception",
                message=str(exc),
                stdout=stdout.getvalue(),
                stderr=stderr.getvalue(),
                include_operations=False,
            ),
            separators=(",", ":"),
        )

    return json.dumps(
        session.to_result(stdout=stdout.getvalue(), stderr=stderr.getvalue()),
        separators=(",", ":"),
    )


def _set_optional(target: dict[str, Any], key: str, value: Any) -> None:
    if value is not None and value != "":
        target[key] = value


def _circle_points(*, center: dict[str, float], radius: float, count: int) -> list[dict[str, float]]:
    cx = float(center["x"])
    cy = float(center["y"])
    return [
        {
            "x": cx + float(radius) * math.cos(2.0 * math.pi * index / count),
            "y": cy + float(radius) * math.sin(2.0 * math.pi * index / count),
        }
        for index in range(count)
    ]


def _clean(value: Any) -> Any:
    if isinstance(value, dict):
        return {str(key): _clean(inner) for key, inner in value.items()}
    if isinstance(value, (list, tuple)):
        return [_clean(inner) for inner in value]
    return value


def _normalize_query_filter(filter_value: Any) -> Any:
    return _clean(filter_value or {})


def _query_kind_for_payload(payload: dict[str, Any]) -> str:
    status = payload.get("status")

    if status == "items" or "items" in payload:
        return "query.items"

    if status == "board_summary" or "summary" in payload:
        return "query.board_summary"

    return ""


def _prefetched_queries(facts: dict[str, Any]) -> list[dict[str, Any]]:
    queries: list[dict[str, Any]] = []

    existing = facts.get("queries", [])
    if isinstance(existing, list):
        for query in existing:
            if isinstance(query, dict):
                queries.append(query)

    candidates: list[dict[str, Any]] = []

    if isinstance(facts.get("payload"), dict):
        candidates.append(facts["payload"])

    for key in ("kisurf_query_items", "query_items"):
        if isinstance(facts.get(key), dict):
            candidates.append(facts[key])

    if _query_kind_for_payload(facts):
        candidates.append(facts)

    for payload in candidates:
        kind = _query_kind_for_payload(payload)

        if not kind:
            continue

        queries.append({
            "kind": kind,
            "filter": payload.get("filter", {}),
            "result": payload,
        })

    return queries
