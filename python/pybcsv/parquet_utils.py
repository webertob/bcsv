"""Parquet <-> BCSV conversion utilities.

Core conversion logic and CLI entry points for parquet2bcsv and bcsv2parquet.
"""

import argparse
import hashlib
import json
import math
import os
import sys
import time
import warnings
from typing import Any, Dict, List, Optional, Set, Tuple, Union

import numpy as np
import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

import pybcsv
from .companion import SUFFIX as _COMPANION_SUFFIX

# ---- Constants ----
#
# Type-mapping notes
# ------------------
# Parquet types without a 1:1 BCSV equivalent are widened or collapsed:
#   • bfloat16  ->  BCSV FLOAT  (widened to IEEE 754 binary32)
#   • string / large_string  ->  BCSV STRING  (BCSV has no length distinction)


_FLAT_ARROW_TYPES = {
    pa.bool_(),
    pa.int8(),
    pa.int16(),
    pa.int32(),
    pa.int64(),
    pa.uint8(),
    pa.uint16(),
    pa.uint32(),
    pa.uint64(),
    pa.float16(),
    pa.float32(),
    pa.float64(),
    pa.string(),
    pa.large_string(),
}

_ARROW_TO_BCSV = {
    pa.bool_(): pybcsv.ColumnType.BOOL,
    pa.int8(): pybcsv.ColumnType.INT8,
    pa.int16(): pybcsv.ColumnType.INT16,
    pa.int32(): pybcsv.ColumnType.INT32,
    pa.int64(): pybcsv.ColumnType.INT64,
    pa.uint8(): pybcsv.ColumnType.UINT8,
    pa.uint16(): pybcsv.ColumnType.UINT16,
    pa.uint32(): pybcsv.ColumnType.UINT32,
    pa.uint64(): pybcsv.ColumnType.UINT64,
    pa.float16(): pybcsv.ColumnType.FLOAT16,
    pa.float32(): pybcsv.ColumnType.FLOAT,
    pa.float64(): pybcsv.ColumnType.DOUBLE,
    pa.string(): pybcsv.ColumnType.STRING,
    pa.large_string(): pybcsv.ColumnType.STRING,
}

# Empty where this PyArrow build has no bfloat16.
_WIDENED_TYPES = {pa.bfloat16()} if hasattr(pa, "bfloat16") else set()

# Maps BCSV types to Arrow for the unflatten path (BCSV -> Parquet).
# BCSV STRING maps to Arrow string (not large_string) — the common case.
_BCSV_TO_ARROW = {
    pybcsv.ColumnType.BOOL: pa.bool_(),
    pybcsv.ColumnType.INT8: pa.int8(),
    pybcsv.ColumnType.INT16: pa.int16(),
    pybcsv.ColumnType.INT32: pa.int32(),
    pybcsv.ColumnType.INT64: pa.int64(),
    pybcsv.ColumnType.UINT8: pa.uint8(),
    pybcsv.ColumnType.UINT16: pa.uint16(),
    pybcsv.ColumnType.UINT32: pa.uint32(),
    pybcsv.ColumnType.UINT64: pa.uint64(),
    pybcsv.ColumnType.FLOAT16: pa.float16(),
    pybcsv.ColumnType.FLOAT8_E4M3: pa.float32(),   # Arrow has no 8-bit float
    pybcsv.ColumnType.FLOAT8_E5M2: pa.float32(),
    pybcsv.ColumnType.FLOAT: pa.float32(),
    pybcsv.ColumnType.DOUBLE: pa.float64(),
    pybcsv.ColumnType.STRING: pa.string(),
}

_MAX_FLATTEN_DEPTH = 64
_MAX_FIXED_LIST_SIZE = 64
_MAX_ESCAPES = 64

# Escape protocol: trailing underscores on parent identifier resolve name collisions.
# Consequence: column names ending with '_' are ambiguous — we cannot distinguish a
# legitimate trailing underscore from escape suffixes during unflattening.
# Enforcement: reject column names that end with '_' at every entry point.


def _check_underscore_name(name: str) -> None:
    """Raise if name ends with '_' (incompatible with escape protocol)."""
    if name.endswith("_"):
        raise ValueError(
            f"Column name '{name}' ends with '_'. Column names ending with "
            "underscore are not supported because the unflatten algorithm uses "
            "trailing underscores to resolve name collisions in nested schemas."
        )


# ---- Schema flattening (Parquet -> BCSV) ----


def _collect_reserved_names(schema: pa.Schema) -> Set[str]:
    """Collect top-level flat column names that reserve dot-notation paths."""
    reserved: Set[str] = set()
    for field in schema:
        if field.type in _FLAT_ARROW_TYPES or field.type in _WIDENED_TYPES:
            reserved.add(field.name)
    return reserved


def _resolve_collision(
    name: str,
    dtype: pa.DataType,
    path: str,
    suffix: str,
    reserved: Set[str],
) -> Tuple[str, pa.DataType]:
    """Escape parent identifier with underscores until no collision."""
    for esc in range(_MAX_ESCAPES):
        if path:
            candidate = (
                f"{path}{'_' * (esc + 1)}.{suffix}"
                if suffix
                else f"{path}{'_' * (esc + 1)}"
            )
        else:
            candidate = (
                f"{'_' * (esc + 1)}.{suffix}" if suffix else f"{'_' * (esc + 1)}"
            )
        if candidate not in reserved:
            reserved.add(candidate)
            return (candidate, dtype)
    raise ValueError(
        f"Cannot resolve name collision for '{name}' "
        f"(exceeded {_MAX_ESCAPES} escape attempts)."
    )


def _flatten_node(
    field: pa.Field,
    path: str,
    reserved: Set[str],
    depth: int = 0,
) -> List[Tuple[str, pa.DataType]]:
    """Recursively flatten a schema node into (flat_name, arrow_type) pairs."""
    if depth > _MAX_FLATTEN_DEPTH:
        raise ValueError(
            f"Nesting depth exceeds {_MAX_FLATTEN_DEPTH} for field '{field.name}'."
        )

    _check_underscore_name(field.name)
    name = f"{path}.{field.name}" if path else field.name

    if field.type in _FLAT_ARROW_TYPES or field.type in _WIDENED_TYPES:
        actual_type = pa.float32() if field.type in _WIDENED_TYPES else field.type
        if name in reserved:
            c, d = _resolve_collision(name, actual_type, path, field.name, reserved)
            return [(c, d)]
        reserved.add(name)
        return [(name, actual_type)]

    if pa.types.is_struct(field.type):
        result: List[Tuple[str, pa.DataType]] = []
        for i in range(field.type.num_fields):
            child = field.type.field(i)
            result.extend(_flatten_node(child, name, reserved, depth + 1))
        return result

    if pa.types.is_fixed_size_list(field.type):
        list_size = field.type.list_size
        value_type = field.type.value_type

        if list_size > _MAX_FIXED_LIST_SIZE:
            raise ValueError(
                f"FixedSizeList<{list_size}> in column '{name}' exceeds "
                f"max {_MAX_FIXED_LIST_SIZE} elements."
            )

        if pa.types.is_struct(value_type):
            result = []
            for idx in range(list_size):
                bracket = f"{name}[{idx}]"
                for j in range(value_type.num_fields):
                    child = value_type.field(j)
                    result.extend(_flatten_node(child, bracket, reserved, depth + 1))
            return result

        if value_type not in _FLAT_ARROW_TYPES and value_type not in _WIDENED_TYPES:
            raise _unsupported_type_error(name, field.type)

        widened_type = pa.float32() if value_type in _WIDENED_TYPES else value_type
        items = [(f"{name}[{i}]", widened_type) for i in range(list_size)]
        for n, _ in items:
            reserved.add(n)
        return items

    if pa.types.is_list(field.type) or pa.types.is_large_list(field.type):
        raise ValueError(
            f"Column '{name}' is a variable-length list. "
            "Only fixed-length lists supported."
        )

    if pa.types.is_map(field.type):
        raise ValueError(f"Column '{name}' is a Map type. Maps are not supported.")

    raise _unsupported_type_error(name, field.type)


def flatten_parquet_schema(schema: pa.Schema) -> List[Tuple[str, pa.DataType]]:
    """Flatten Parquet schema into (flat_name, arrow_type) pairs."""
    reserved = _collect_reserved_names(schema)
    result: List[Tuple[str, pa.DataType]] = []
    for field in schema:
        if field.type in _FLAT_ARROW_TYPES or field.type in _WIDENED_TYPES:
            _check_underscore_name(field.name)
            actual_type = pa.float32() if field.type in _WIDENED_TYPES else field.type
            result.append((field.name, actual_type))
        else:
            _check_underscore_name(field.name)
            result.extend(_flatten_node(field, "", reserved))
    return result


# ---- Flatten batch data ----


def flatten_batch(
    batch: pa.RecordBatch,
    flat_schema: List[Tuple[str, pa.DataType]],
    cached_schema: Optional[pa.Schema] = None,
) -> pa.RecordBatch:
    """Extract and reorder columns from a batch to match flat_schema.

    Passing a pre-built `cached_schema` avoids rebuilding a pa.Schema on every call.
    """
    output_arrays: List[pa.Array] = []
    output_schema = (
        cached_schema
        if cached_schema is not None
        else pa.schema([(name, dtype) for name, dtype in flat_schema])
    )

    for name, _dtype in flat_schema:
        arr = _extract_flat_array(batch, name)
        output_arrays.append(arr)

    return pa.RecordBatch.from_arrays(output_arrays, schema=output_schema)


def _extract_flat_array(batch: pa.RecordBatch, flat_name: str) -> pa.Array:
    """Navigate into nested columns to extract a flat array.

    For already-flattened Parquet files whose column names contain literal
    dots, tries an exact match first.  If found, returns the column
    directly without decomposition.
    """
    # Fast path: flat_name matches a literal column name (common for
    # pre-flattened Parquet files with dot-separated identifiers).
    col_idx = batch.schema.get_field_index(flat_name)
    if col_idx >= 0:
        return batch.column(col_idx)

    # Undo collision-escape underscores before navigating: a struct path whose
    # flattened name collided with a literal dotted column was escaped (e.g.
    # 'a.b' -> 'a_.b') during flattening.  The batch's actual struct is named
    # 'a', so strip the escape suffixes to navigate it.  Real identifiers can
    # never end with '_' (rejected at flatten time), so this is unambiguous.
    parts = _strip_escape_suffixes(_decompose_name(flat_name))
    root_name: str = parts[0]  # type: ignore[assignment]

    col_idx = batch.schema.get_field_index(root_name)
    if col_idx < 0:
        raise ValueError(f"Column '{root_name}' not found in batch schema")

    arr = batch.column(col_idx)

    # list_element() and struct_field() hand the nulls of a list or struct down to
    # its elements; the child arrays themselves can hold any value there.
    for part in parts[1:]:
        if isinstance(part, int):
            arr = pc.list_element(arr, part)
            continue
        index = arr.type.get_field_index(part) if pa.types.is_struct(arr.type) else -1
        if index < 0:
            raise ValueError(f"Field '{part}' of '{flat_name}' not found in {arr.type}")
        arr = pc.struct_field(arr, [index])

    return arr


def _source_nullable(schema: pa.Schema, flat_name: str) -> bool:
    """Whether the source field of a flat column, or a struct or list around it, is nullable."""
    if schema.get_field_index(flat_name) >= 0:
        return schema.field(flat_name).nullable
    parts = _strip_escape_suffixes(_decompose_name(flat_name))
    field = schema.field(parts[0])
    nullable = field.nullable
    for part in parts[1:]:
        field = field.type.value_field if isinstance(part, int) else field.type.field(part)
        nullable |= field.nullable
    return nullable


# ---- Name decomposition ----


def _decompose_name(name: str) -> List[Union[str, int]]:
    """Split a flat column name into hierarchical path components.

    Examples:
        'location.lat'    -> ['location', 'lat']
        'vals[0]'         -> ['vals', 0]
        'loc.readings[2]' -> ['loc', 'readings', 2]
        'a_.b'            -> ['a_', 'b']
        'id'              -> ['id']
    """
    parts: List[Union[str, int]] = []
    current = ""
    i = 0

    while i < len(name):
        ch = name[i]
        if ch == "[":
            if current:
                parts.append(current)
                current = ""
            close = name.index("]", i)
            idx = int(name[i + 1 : close])
            parts.append(idx)
            i = close + 1
            if i < len(name) and name[i] == ".":
                i += 1
        elif ch == ".":
            if current:
                parts.append(current)
                current = ""
            i += 1
        else:
            current += ch
            i += 1

    if current:
        parts.append(current)

    return parts


def _strip_escape_suffixes(parts: List[Union[str, int]]) -> List[Union[str, int]]:
    """Remove trailing underscores from each string part."""
    return [p.rstrip("_") if isinstance(p, str) else p for p in parts]


def _render_path(parts: List[Union[str, int]]) -> str:
    """Render decomposed path components back into a flat column name."""
    out = ""
    for part in parts:
        if isinstance(part, int):
            out += f"[{part}]"
        else:
            out = f"{out}.{part}" if out else part
    return out


# ---- Unflattening (BCSV -> Parquet) ----

# Trie node: maps to either a pa.DataType (leaf) or another trie (internal)
_TrieNode = dict


def _build_trie(names: List[str], types: List[pa.DataType]) -> _TrieNode:
    """Build a trie of column paths -> arrow types.

    Returns a dict where keys are component names (str for struct field,
    int for list index), and values are either pa.DataType (leaf) or
    nested dict (internal).
    """
    root: _TrieNode = {}

    def _conflict(name: str, prefix: List[Union[str, int]]) -> ValueError:
        path = _render_path(prefix)
        return ValueError(
            f"Cannot unflatten: column '{name}' requires '{path}' to be both a "
            "leaf column and a nested parent. Re-run with --no-unflatten to "
            "keep the flat columns."
        )

    for name, arrow_type in zip(names, types):
        parts = _decompose_name(name)
        stripped = _strip_escape_suffixes(parts)
        node = root
        for depth, part in enumerate(stripped[:-1]):
            if part not in node:
                node[part] = {}
            elif not isinstance(node[part], dict):
                # 'a' already holds a type and 'a.b' wants to descend into it.
                raise _conflict(name, stripped[: depth + 1])
            node = node[part]  # type: ignore[assignment]
        leaf = stripped[-1]
        if isinstance(node.get(leaf), dict):
            # 'a.b' already built a subtree and 'a' wants the same slot; keeping
            # either one silently discards the other.
            raise _conflict(name, stripped)
        node[leaf] = arrow_type  # type: ignore[index]

    return root


def _trie_node_to_type(node: object, path: str) -> pa.DataType:
    """Convert one trie node into the Arrow type it describes.

    A node is either a pa.DataType (leaf column), a dict with str keys
    (struct), or a dict with int keys (fixed-size list).  List elements are
    built by recursing, so a list of structs reconstructs as
    fixed_size_list<struct<...>> rather than collapsing to a scalar type.
    """
    if not isinstance(node, dict):
        return node  # type: ignore[return-value]

    if not node:
        return pa.struct([])

    int_keys = sorted(k for k in node if isinstance(k, int))
    str_keys = [k for k in node if isinstance(k, str)]

    if int_keys and str_keys:
        raise ValueError(
            f"Cannot unflatten '{path}': it is indexed as a list "
            f"({path}[{int_keys[0]}]) and used as a struct ({path}.{str_keys[0]}) "
            "at the same time. Re-run with --no-unflatten to keep the flat columns."
        )

    if int_keys:
        if int_keys != list(range(len(int_keys))):
            missing = sorted(set(range(max(int_keys) + 1)) - set(int_keys))
            raise ValueError(
                f"Cannot unflatten '{path}': list indices are not dense from 0 "
                f"(missing {', '.join(f'{path}[{i}]' for i in missing)}). "
                "Re-run with --no-unflatten to keep the flat columns."
            )
        element_types = [
            _trie_node_to_type(node[i], f"{path}[{i}]") for i in int_keys
        ]
        first = element_types[0]
        for idx, etype in zip(int_keys, element_types):
            if etype != first:
                raise ValueError(
                    f"Cannot unflatten '{path}': element {idx} has type "
                    f"'{etype}' but element {int_keys[0]} has type '{first}'. "
                    "All elements of a fixed-size list must share one type. "
                    "Re-run with --no-unflatten to keep the flat columns."
                )
        return pa.list_(first, len(int_keys))

    return pa.struct(
        [
            pa.field(k, _trie_node_to_type(node[k], f"{path}.{k}"))
            for k in str_keys
        ]
    )


def _trie_to_arrow_field(trie: _TrieNode) -> List[pa.Field]:
    """Convert a trie root to a list of top-level Arrow fields.

    The root trie contains multiple top-level entries. Each entry is either:
    - A flat field (value is pa.DataType)
    - A struct (value is a dict with str keys)
    - A fixed-size list (value is a dict with int keys)
    """
    fields: List[pa.Field] = []

    for key, value in trie.items():
        if isinstance(key, int):
            continue
        str_key = str(key)
        fields.append(pa.field(str_key, _trie_node_to_type(value, str_key)))

    return fields


def unflatten_schema_to_arrow(
    names: List[str],
    types: List[pybcsv.ColumnType],
) -> pa.Schema:
    """Build Arrow schema from BCSV layout, reconstructing nesting."""
    arrow_types: List[pa.DataType] = []
    for t in types:
        if t in _BCSV_TO_ARROW:
            arrow_types.append(_BCSV_TO_ARROW[t])
        else:
            raise ValueError(
                f"Cannot map BCSV type '{t.name.lower()}' to Arrow. "
                f"Supported: {', '.join(sorted(k.name.lower() for k in _BCSV_TO_ARROW))}."
            )
    for n in names:
        _check_underscore_name(n)
    # Two distinct flat names that collapse to the same nested path (e.g. a
    # literal 'a.b' column and a struct path escaped to 'a_.b') cannot be
    # reconstructed unambiguously — the trie would silently merge them and drop
    # data.  Detect this and fail loudly; --no-unflatten preserves the columns.
    _seen_paths: dict = {}
    for n in names:
        key = tuple(_strip_escape_suffixes(_decompose_name(n)))
        if key in _seen_paths:
            path_str = ".".join(str(p) for p in key)
            raise ValueError(
                f"Cannot unflatten: columns '{_seen_paths[key]}' and '{n}' both "
                f"map to nested path '{path_str}'. Re-run with --no-unflatten to "
                "keep the flat columns."
            )
        _seen_paths[key] = n
    trie = _build_trie(names, arrow_types)
    fields = _trie_to_arrow_field(trie)
    return pa.schema(fields)


def unflatten_batch(
    batch: pa.RecordBatch,
    bcsv_layout: pybcsv.Layout,
    *,
    cached_schema: Optional[pa.Schema] = None,
) -> pa.RecordBatch:
    """Reconstruct nested Arrow structures from flat BCSV columns.

    When called in a tight loop, pass `cached_schema` (pre-computed via
    unflatten_schema_to_arrow) to avoid rebuilding the schema on every batch.
    """
    target_schema = cached_schema
    if target_schema is None:
        target_schema = unflatten_schema_to_arrow(
            bcsv_layout.get_column_names(), bcsv_layout.get_column_types()
        )

    col_map: dict = {}
    for i in range(len(batch.schema)):
        col_map[batch.schema.field(i).name] = batch.column(i)

    if len(target_schema) == len(batch.schema):
        target_names = [target_schema.field(i).name for i in range(len(target_schema))]
        batch_names = [batch.schema.field(i).name for i in range(len(batch.schema))]
        if target_names == batch_names:
            return batch

    output_arrays: List[pa.Array] = []
    for i in range(len(target_schema)):
        field = target_schema.field(i)
        arr = _build_nested_array(field, col_map, field.name)
        output_arrays.append(arr)

    return pa.RecordBatch.from_arrays(output_arrays, schema=target_schema)


def _build_nested_array(
    field: pa.Field,
    col_map: dict,
    lookup_key: str = "",
) -> pa.Array:
    """Build a nested array (struct or list) from flat columns."""
    if not pa.types.is_struct(field.type) and not pa.types.is_fixed_size_list(
        field.type
    ):
        arr = col_map.get(lookup_key)
        if arr is not None:
            return arr
        raise ValueError(f"Cannot find array for column '{lookup_key}'")

    if pa.types.is_fixed_size_list(field.type):
        list_size = field.type.list_size
        element_field = field.type.value_field
        element_is_nested = pa.types.is_struct(
            element_field.type
        ) or pa.types.is_fixed_size_list(element_field.type)
        chunks: List[pa.Array] = []
        for idx in range(list_size):
            bracket = f"{lookup_key}[{idx}]"
            if element_is_nested:
                # Elements are structs (or lists) — their leaves live in flat
                # columns named 'parent[idx].sub...', so recurse instead of
                # looking for a single column called 'parent[idx]'.
                chunks.append(_build_nested_array(element_field, col_map, bracket))
                continue
            arr = col_map.get(bracket)
            if arr is not None:
                chunks.append(arr)
            else:
                raise ValueError(f"Cannot find array for '{bracket}'")
        # `chunks[i]` holds element `i` of every row (element-major).  The Arrow
        # FixedSizeList child must be row-major (child[r*list_size + i]), so
        # re-interleave: child[r*list_size + i] = chunks[i][r] = merged[i*num_rows + r].
        merged = pa.concat_arrays(chunks)
        num_rows = len(chunks[0])
        gather = pa.array(
            [
                (p % list_size) * num_rows + (p // list_size)
                for p in range(num_rows * list_size)
            ],
            type=pa.int64(),
        )
        child = merged.take(gather)
        return pa.FixedSizeListArray.from_arrays(child, list_size)

    struct_fields = field.type
    child_arrays: List[pa.Array] = []
    for i in range(struct_fields.num_fields):
        sf = struct_fields.field(i)
        child_key = f"{lookup_key}.{sf.name}"
        child_arr = _build_nested_array(sf, col_map, child_key)
        child_arrays.append(child_arr)

    return pa.StructArray.from_arrays(child_arrays, fields=struct_fields)


# ---- Validation ----


def _unsupported_type_error(name: str, arrow_type: pa.DataType) -> ValueError:
    type_name = str(arrow_type)
    if pa.types.is_timestamp(arrow_type):
        type_name = "timestamp"
    elif pa.types.is_date(arrow_type):
        type_name = "date"
    elif pa.types.is_time(arrow_type):
        type_name = "time"
    elif pa.types.is_duration(arrow_type):
        type_name = "duration"
    elif pa.types.is_decimal(arrow_type):
        type_name = "decimal"
    elif pa.types.is_interval(arrow_type):
        type_name = "interval"
    return ValueError(f"Unsupported Parquet type '{type_name}' for column '{name}'.")


def _flat_schema_to_bcsv_layout(
    flat_schema: List[Tuple[str, pa.DataType]],
) -> pybcsv.Layout:
    """Build a pybcsv.Layout from a flattened Parquet schema.

    Arrow types are mapped to BCSV types using _ARROW_TO_BCSV.  Types
    without a mapping are rejected with a clear error.
    """
    layout = pybcsv.Layout()
    for name, arrow_type in flat_schema:
        btype = _ARROW_TO_BCSV.get(arrow_type)
        if btype is None:
            raise ValueError(
                f"Cannot map Parquet type '{arrow_type}' to BCSV for column "
                f"'{name}'. Supported leaf types: bool, int8/16/32/64, "
                "uint8/16/32/64, float16/32/64, string, large_string."
            )
        layout.add_column(name, btype)
    return layout


def validate_parquet_schema(pf: pq.ParquetFile) -> None:
    """Reject Parquet files with schema evolution across row groups."""
    meta = pf.metadata
    if meta.num_row_groups <= 1:
        return

    rg0 = meta.row_group(0)
    base_cols = rg0.num_columns
    base_names = [rg0.column(i).path_in_schema for i in range(base_cols)]
    base_types = [rg0.column(i).physical_type for i in range(base_cols)]

    for gi in range(1, meta.num_row_groups):
        rg = meta.row_group(gi)
        if rg.num_columns != base_cols:
            raise ValueError(
                f"Schema evolution: row group {gi} has {rg.num_columns} "
                f"columns, expected {base_cols}. BCSV requires constant schema."
            )
        for ci in range(base_cols):
            actual = rg.column(ci).path_in_schema
            expected = base_names[ci]
            if actual != expected:
                raise ValueError(
                    f"Schema evolution: col {ci} in rg {gi} is "
                    f"'{actual}', expected '{expected}'. "
                    f"BCSV requires constant schema."
                )
            actual_type = rg.column(ci).physical_type
            if actual_type != base_types[ci]:
                raise ValueError(
                    f"Schema evolution: col '{expected}' in rg {gi} has type "
                    f"{actual_type}, expected {base_types[ci]}. "
                    f"BCSV requires constant schema."
                )


def _first_null(col: pa.Array) -> int:
    return pc.index(pc.is_null(col), True).as_py()


def _check_nulls(batch: pa.RecordBatch, row_offset: int) -> None:
    """Raise ValueError on the first null in any column of the batch.

    Uses pyarrow-native null location, which is offset-safe for sliced arrays
    (a hand-rolled bitmap scan mis-attributes the row number when the array has
    a non-zero offset, e.g. an element extracted from a FixedSizeList).
    """
    for i in range(len(batch.schema)):
        col = batch.column(i)
        if col.null_count == 0:
            continue

        field_name = batch.schema.field(i).name
        raise ValueError(
            f"Null value detected in column '{field_name}' at row "
            f"{row_offset + _first_null(col)}. "
            "BCSV does not support nulls. Filter before conversion."
        )


NULL_POLICIES = ("reject", "nan", "zero")

# Float types whose nulls "nan" may fill.
_FLOAT_ARROW_TYPES = (pa.float16(), pa.float32(), pa.float64())


def _zero_scalar(arrow_type: pa.DataType) -> pa.Scalar:
    """The BCSV default value for `arrow_type`, as an Arrow scalar.

    Matches what an unset BCSV cell holds: Row zero-initialises its scalar
    storage (see include/bcsv/row.hpp), and the string path writes "".
    """
    if arrow_type in (pa.string(), pa.large_string()):
        return pa.scalar("", type=arrow_type)
    if arrow_type == pa.bool_():
        return pa.scalar(False, type=arrow_type)
    return pa.scalar(0, type=arrow_type)


def _apply_null_policy(
    batch: pa.RecordBatch, row_offset: int, policy: str
) -> Tuple[pa.RecordBatch, int]:
    """Enforce `policy` on the nulls in `batch`, returning (batch, filled_count).

    `batch` is a RecordBatch or a Table. Also used by write_from_arrow().

    ``"reject"`` (default) is the historical behaviour: any null in any column
    raises.

    ``"nan"`` fills nulls in float columns with NaN -- a real IEEE-754 value
    that BCSV round-trips bit-exactly -- and still raises for every other type,
    because there is no such value for an integer or a bool.  The asymmetry is
    deliberate: it keeps the missing-ness visible in the data.

    ``"zero"`` fills nulls in *every* column with the BCSV default -- 0, False
    or "" -- which is what an unset BCSV cell holds.  This is lossy in a way
    ``"nan"`` is not: a filled zero is indistinguishable from a measured zero,
    so nothing downstream can tell that the sample was missing.  It is the only
    policy that can carry nulls in integer, bool and string columns.

    See docs/INTEROPERABILITY.md.
    """
    if policy not in NULL_POLICIES:
        raise ValueError(
            f"Invalid null_policy: {policy!r}. Valid: {', '.join(NULL_POLICIES)}"
        )

    if policy == "reject":
        _check_nulls(batch, row_offset)
        return batch, 0

    filled = 0
    columns = None  # built lazily; None means "nothing changed"
    for i in range(len(batch.schema)):
        col = batch.column(i)
        if col.null_count == 0:
            continue

        field = batch.schema.field(i)
        if policy == "nan" and field.type not in _FLOAT_ARROW_TYPES:
            # Same message shape as _check_nulls, so the caller sees the same
            # column-and-row detail whichever policy refused.
            raise ValueError(
                f"Null value detected in column '{field.name}' at row "
                f"{row_offset + _first_null(col)}, of type {field.type}. null_policy='nan' fills nulls in float columns "
                "only -- there is no NaN for this type. Use null_policy='zero' to "
                "fill it with the BCSV default, or filter the column before "
                "conversion."
            )

        if columns is None:
            columns = [batch.column(c) for c in range(len(batch.schema))]
        filled += col.null_count
        fill = (
            pa.scalar(math.nan, type=field.type)
            if policy == "nan"
            else _zero_scalar(field.type)
        )
        columns[i] = pc.fill_null(col, fill)

    if columns is None:
        return batch, 0
    return type(batch).from_arrays(columns, schema=batch.schema), filled


# ---- Metadata ----

# pyarrow keeps its own data under these keys. It describes the Parquet file, not the measurement.
_ARROW_INTERNAL_METADATA_KEYS = {b"ARROW:schema", b"pandas"}


def _file_sha256(path: str) -> str:
    with open(path, "rb") as fh:
        return hashlib.file_digest(fh, "sha256").hexdigest()


def _parquet_key_value_metadata(pf: pq.ParquetFile) -> Dict[str, Union[str, bytes]]:
    """File-level key/value metadata of `pf`, minus pyarrow's internal keys."""
    out: Dict[str, Union[str, bytes]] = {}
    for key, value in (pf.metadata.metadata or {}).items():
        if key in _ARROW_INTERNAL_METADATA_KEYS:
            continue
        name = key.decode("utf-8", "replace")
        if name.startswith("bcsv.") or name.encode("utf-8") != key:
            raise ValueError(
                f"The Parquet metadata key {key!r} cannot be stored in a BCSV file: keys are UTF-8 "
                "and 'bcsv.' is reserved. Pass metadata= (CLI: --no-metadata) to replace the "
                "metadata of the source."
            )
        try:
            out[name] = value.decode("utf-8")
        except UnicodeDecodeError:
            out[name] = value
    return out


def _to_parquet_value(value: Any) -> bytes:
    """Parquet metadata is untyped: str and bytes stay as they are, anything else becomes JSON text."""
    if isinstance(value, bytes):
        return value
    return (value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)).encode("utf-8")


def _columns_to_restore(
    reader: pybcsv.ReaderDirectAccess, names: List[str], types: List[pybcsv.ColumnType]
) -> Set[str]:
    """The columns in which every NaN was a null in the source. Raises where that is not certain."""
    policy = reader.header_metadata().get("bcsv.provenance.null_policy")
    if policy is None:
        raise ValueError(
            "Cannot restore nulls: the file does not record how nulls were converted. "
            "parquet_to_bcsv() records it since 1.6."
        )
    attributes = reader.column_metadata()
    nans = {
        name: 0 for name in names if attributes.get(name, {}).get("source_nullable")
    }
    if nans and policy != "nan":
        column = max(nans, key=lambda name: attributes[name].get("nulls_filled", 0))
        raise ValueError(
            f"Cannot restore the nulls of column '{column}': the file was "
            f"converted with null_policy='{policy}', not 'nan'."
        )
    floats = [
        n for n, t in zip(names, types) if n in nans and _BCSV_TO_ARROW[t] in _FLOAT_ARROW_TYPES
    ]
    if floats:
        for batch in pybcsv.iter_arrow_batches(reader, columns=floats):
            for name, column in zip(floats, batch.columns):
                nans[name] += int(np.isnan(column.to_numpy(zero_copy_only=False)).sum())
    for name, count in nans.items():
        filled = attributes[name].get("nulls_filled", 0)
        if count != filled:
            raise ValueError(
                f"Cannot restore the nulls of column '{name}': it holds {count} NaN, but the file "
                f"records {filled} filled null(s), so it is unknown which NaN was a null."
            )
    return {name for name in floats if nans[name]}


def _restore_nulls(batch: pa.RecordBatch, names: Set[str]) -> pa.RecordBatch:
    columns, fields = list(batch.columns), list(batch.schema)
    for i, field in enumerate(fields):
        if field.name in names:
            values = columns[i].to_numpy(zero_copy_only=False)
            columns[i] = pa.array(values, type=field.type, mask=np.isnan(values))
            fields[i] = field.with_nullable(True)
    return pa.RecordBatch.from_arrays(columns, schema=pa.schema(fields))


# ---- Selection & helpers ----


def _parse_selection(
    layout: pybcsv.Layout,
    total_rows: int,
    columns: Optional[List[str]],
    row_slice: Optional[str],
) -> Tuple[List[str], List[pybcsv.ColumnType], int, Optional[int]]:
    """Parse column subset and row slice specification."""
    all_names = layout.get_column_names()
    all_types = layout.get_column_types()

    if columns:
        col_names = columns
        col_types: List[pybcsv.ColumnType] = []
        for cn in col_names:
            idx = layout.column_index(cn)
            col_types.append(all_types[idx])
    else:
        col_names = list(all_names)
        col_types = list(all_types)

    slice_start = 0
    slice_end: Optional[int] = None

    if row_slice:
        parts = row_slice.split(":")
        if len(parts) == 1:
            slice_start = int(parts[0])
        elif len(parts) == 2:
            slice_start = int(parts[0]) if parts[0] else 0
            slice_end = int(parts[1]) if parts[1] else total_rows
        else:
            raise ValueError(f"Invalid slice: '{row_slice}'. Use 'start:end'.")

        if not (0 <= slice_start <= total_rows):
            raise ValueError(
                f"Slice start {slice_start} out of range [0, {total_rows}]."
            )
        if slice_end is not None and not (slice_start <= slice_end <= total_rows):
            raise ValueError(
                f"Slice end {slice_end} out of range [{slice_start}, {total_rows}]."
            )

    return col_names, col_types, slice_start, slice_end


def _flat_arrow_schema(names: List[str], types: List[pybcsv.ColumnType]) -> pa.Schema:
    """Build a flat Arrow schema (no nesting) from column names + BCSV types."""
    fields: List[pa.Field] = []
    for n, t in zip(names, types):
        if t not in _BCSV_TO_ARROW:
            raise ValueError(
                f"Cannot map BCSV type '{t.name.lower()}' to Arrow. "
                f"Supported: {', '.join(sorted(k.name.lower() for k in _BCSV_TO_ARROW))}."
            )
        fields.append(pa.field(n, _BCSV_TO_ARROW[t]))
    return pa.schema(fields)


_FILE_CODECS = ("packet_lz4_batch", "packet_zstd_batch", "packet_lz4", "packet", "stream_lz4", "stream")


def _resolve_codec_flags(
    file_codec: str, compression_level: int
) -> Tuple[pybcsv.FileFlags, int]:
    """Map --file-codec + --compression-level to (FileFlags, effective_level)."""
    F = pybcsv.FileFlags
    if file_codec not in _FILE_CODECS:
        raise ValueError(
            f"Unknown --file-codec: {file_codec}. Valid: {', '.join(_FILE_CODECS)}"
        )

    compressed = file_codec not in ("packet", "stream")
    has_batch = file_codec in ("packet_lz4_batch", "packet_zstd_batch")
    is_stream = file_codec in ("stream_lz4", "stream")

    flags = F.NONE
    if has_batch:
        flags = F(int(flags) | int(F.BATCH_COMPRESS))
    if file_codec == "packet_zstd_batch":
        flags = F(int(flags) | int(F.ZSTD_COMPRESS))
    if is_stream:
        flags = F(int(flags) | int(F.STREAM_MODE))

    effective_level = compression_level if compressed else 0
    return flags, effective_level


# ---- Main conversion loops ----


def parquet_to_bcsv(
    input_path: str,
    output_path: str,
    row_codec: str = "delta",
    file_codec: str = "packet_lz4_batch",
    compression_level: int = pybcsv.DEFAULT_COMPRESSION_LEVEL,
    packet_size_kb: int = pybcsv.DEFAULT_PACKET_SIZE_KB,
    chunk_size: int = 512000,
    force: bool = False,
    verbose: bool = False,
    benchmark: bool = False,
    json_output: bool = False,
    null_policy: str = "reject",
    source_hash: bool = True,
    metadata: Optional[Dict[str, Any]] = None,
    creation_time: Optional[int] = None,
) -> dict:
    """Convert a Parquet file to BCSV with streaming batches.

    The BCSV layout is derived automatically from the Parquet schema.

    Args:
        packet_size_kb: BCSV packet size in KB (default: DEFAULT_PACKET_SIZE_KB,
            the same 8192 KB default as every other writer entry point).
        null_policy: How to handle Parquet nulls, which BCSV has no type for:

            * ``"reject"`` (default) -- raise on the first null in any column.
            * ``"nan"`` -- fill nulls in float columns (float16/32/64, i.e. C++
              ``float`` and ``double``) with NaN, and still raise for every
              other type.  NaN is a real IEEE-754 value that BCSV round-trips
              bit-exactly; there is no equivalent for an integer or a bool, so a
              null there stays an error.
            * ``"zero"`` -- fill nulls in *every* column with the BCSV default
              (0, False or ""), matching what an unset BCSV cell holds.  The
              only policy that can carry nulls in integer, bool and string
              columns.

            Both filling policies lose information, but differently.  ``"nan"``
            keeps the missing-ness visible unless the column also holds genuine
            NaNs, in which case the two collapse and ``bcsv_to_parquet`` cannot
            separate them again.  ``"zero"`` is unconditionally lossy: a filled
            zero is indistinguishable from a measured zero.  Prefer ``"nan"``
            for float columns, and reach for ``"zero"`` only when a downstream
            consumer genuinely treats 0/False/"" as "absent".
        source_hash: Record the SHA-256 of the Parquet file as
            ``bcsv.provenance.source_sha256``.  Set False to save reading a big
            input twice.
        metadata: Metadata for the header of the BCSV file.  Default: the
            file-level key/value pairs of the Parquet file; given pairs replace
            them.  File name, converter, null policy and the nullability of each
            column are recorded in any case, and the number of filled nulls in
            the footer, which stream codecs do not have.
        creation_time: Seconds since 1970 for the header, 0 = unknown; None:
            now.  With 0 and source_hash=False, equal data from a file of the
            same name gives equal bytes (with one release of bcsv).

    Returns:
        dict with ``rows``, ``elapsed_s`` and ``nulls_filled``.
    """
    if null_policy not in NULL_POLICIES:
        raise ValueError(
            f"Invalid null_policy: {null_policy!r}. Valid: {', '.join(NULL_POLICIES)}"
        )

    if not force and os.path.exists(output_path):
        raise FileExistsError(
            f"Output file '{output_path}' already exists. Use --force to overwrite."
        )

    t0 = time.monotonic()
    pf = pq.ParquetFile(input_path)

    validate_parquet_schema(pf)

    source_schema = pf.schema_arrow  # a property that builds the schema each time
    flat_schema = flatten_parquet_schema(source_schema)
    flat_arrow_schema = pa.schema(flat_schema)
    bcsv_layout = _flat_schema_to_bcsv_layout(flat_schema)

    num_cols = len(bcsv_layout.get_column_names())
    total_rows = 0
    rg_count = pf.metadata.num_row_groups
    flags, effective_level = _resolve_codec_flags(file_codec, compression_level)

    header: Dict[str, Any] = {
        "bcsv.provenance.source_path": os.path.basename(input_path).encode("utf-8", "replace").decode(),
        "bcsv.provenance.converter": f"pybcsv {pybcsv.__version__}",
        "bcsv.provenance.null_policy": null_policy,
    }
    for i, (name, _) in enumerate(flat_schema):
        header[f"bcsv.col.{i}.source_nullable"] = _source_nullable(source_schema, name)
    if metadata is None:
        metadata = _parquet_key_value_metadata(pf)
    if twice := header.keys() & metadata.keys():
        raise ValueError(f"metadata: '{min(twice)}' is set by parquet_to_bcsv()")
    if source_hash:
        header["bcsv.provenance.source_sha256"] = _file_sha256(input_path)

    # Stream-mode files carry no packets, so ReaderDirectAccess.read(index) fails
    # on them.  Warn rather than refuse -- sequential-only output is a legitimate
    # choice, it just must not be a surprise.
    if file_codec in ("stream", "stream_lz4"):
        warnings.warn(
            f"file_codec='{file_codec}' writes a sequential-only BCSV file: it has "
            "no packet index, so random access (ReaderDirectAccess / "
            "BcsvReader.Read(index)) will fail on the output. Use a 'packet*' "
            "codec if you need row-level random access.",
            stacklevel=2,
        )

    if verbose:
        print(
            f"Converting {pf.metadata.num_rows} rows, "
            f"{rg_count} row group(s) -> "
            f"{num_cols} BCSV columns",
            file=sys.stderr,
        )

    nulls_filled: Dict[str, int] = {}
    with pybcsv.Writer(bcsv_layout, row_codec) as writer:
        writer.open(
            output_path,
            overwrite=True,
            compression_level=effective_level,
            block_size_kb=packet_size_kb,
            flags=flags,
            metadata={**header, **metadata},
            creation_time=creation_time,
        )
        for batch in pf.iter_batches(batch_size=chunk_size):
            flat = flatten_batch(batch, flat_schema, flat_arrow_schema)
            for i, column in enumerate(flat.columns):
                if column.null_count:
                    key = f"bcsv.col.{i}.nulls_filled"
                    nulls_filled[key] = nulls_filled.get(key, 0) + column.null_count
            flat, _ = _apply_null_policy(flat, total_rows, null_policy)
            writer.write_batch(flat)
            total_rows += len(flat)
            del batch, flat
        if nulls_filled and file_codec not in ("stream", "stream_lz4"):
            writer.set_footer_metadata(nulls_filled)

    elapsed = time.monotonic() - t0
    _emit_benchmark(benchmark, json_output, total_rows, elapsed)

    if verbose:
        if nulls_filled:
            what = "NaN" if null_policy == "nan" else "the BCSV default (0/False/\"\")"
            print(
                f"Filled {sum(nulls_filled.values())} null(s) with {what} "
                f"(null_policy='{null_policy}')",
                file=sys.stderr,
            )
        print(f"Output written: {output_path}", file=sys.stderr)

    return {
        "rows": total_rows,
        "elapsed_s": round(elapsed, 4),
        "nulls_filled": sum(nulls_filled.values()),
    }


def bcsv_to_parquet(
    input_path: str,
    output_path: str,
    columns: Optional[List[str]] = None,
    row_slice: Optional[str] = None,
    parquet_compression: str = "snappy",
    row_group_size: Optional[int] = None,
    unflatten: bool = True,
    chunk_size: int = 512000,
    force: bool = False,
    verbose: bool = False,
    benchmark: bool = False,
    json_output: bool = False,
    metadata: Optional[Dict[str, Any]] = None,
    restore_nulls: bool = False,
) -> dict:
    """Convert a BCSV file to Parquet with streaming batches.

    Args:
        metadata: File-level key/value pairs for the Parquet file.  Default: the
            metadata of the BCSV file without the reserved ``bcsv.*`` keys, i.e.
            without column attributes and provenance; given pairs replace it.
            ``str`` and ``bytes`` are written as they are, other types as JSON
            text, because Parquet does not know types here.
        restore_nulls: Turn NaN back into null in the columns that were nullable
            in the source of ``parquet_to_bcsv``.  This is only done if
            null_policy was ``"nan"`` and each of these columns still holds as
            many NaNs as nulls were filled; otherwise ValueError names the
            column.  Needs an extra pass over these columns.
    """
    if not force and os.path.exists(output_path):
        raise FileExistsError(
            f"Output file '{output_path}' already exists. Use --force to overwrite."
        )

    t0 = time.monotonic()

    total_written = 0
    pq_writer: Optional[pq.ParquetWriter] = None

    def _create_writer(schema: pa.Schema) -> pq.ParquetWriter:
        # Merge onto whatever pyarrow already put there (ARROW:schema).
        merged = dict(schema.metadata or {})
        merged.update({k.encode("utf-8"): _to_parquet_value(v) for k, v in metadata.items()})
        return pq.ParquetWriter(
            output_path, schema.with_metadata(merged), compression=parquet_compression
        )

    with pybcsv.ReaderDirectAccess() as reader:
        reader.open(input_path)
        bcsv_layout = reader.layout()
        total_rows = reader.row_count()
        if metadata is None:
            metadata = reader.metadata()
            if (
                os.path.exists(f"{input_path}{_COMPANION_SUFFIX}")
                and "bcsv.provenance.source_path" not in reader.header_metadata()
            ):
                warnings.warn(
                    f"The metadata in '{input_path}{_COMPANION_SUFFIX}' is not read any more. "
                    f"Run 'bcsv-import-companion {input_path}' once to move it into the BCSV file.",
                    stacklevel=2,
                )

        col_names, col_types, slice_start, slice_end = _parse_selection(
            bcsv_layout, total_rows, columns, row_slice
        )

        if row_slice and total_rows == 0:
            raise ValueError(
                "Cannot apply --slice: the file has no rows."
            )

        arrow_schema = (
            unflatten_schema_to_arrow(col_names, col_types)
            if unflatten
            else _flat_arrow_schema(col_names, col_types)
        )
        rows_to_write: Optional[int] = (
            (slice_end - slice_start) if slice_end is not None else None
        )
        restore = _columns_to_restore(reader, col_names, col_types) if restore_nulls else set()

        if verbose:
            col_desc = ", ".join(col_names[:5]) + (
                f" ... ({len(col_names)} total)" if len(col_names) > 5 else ""
            )
            print(
                f"Converting {total_rows} rows, "
                f"slice={'all' if not row_slice else row_slice}, "
                f"columns=[{col_desc}]",
                file=sys.stderr,
            )

        for batch in pybcsv.iter_arrow_batches(
            reader, columns=col_names, batch_size=chunk_size, start_row=slice_start
        ):
            if rows_to_write is not None and total_written >= rows_to_write:
                break

            if restore:
                batch = _restore_nulls(batch, restore)
            if unflatten:
                batch = unflatten_batch(batch, bcsv_layout, cached_schema=arrow_schema)

            if pq_writer is None:
                pq_writer = _create_writer(batch.schema)

            if rows_to_write is not None:
                remaining = rows_to_write - total_written
                if len(batch) > remaining:
                    batch = batch.slice(0, remaining)

            pq_writer.write_batch(batch, row_group_size=row_group_size)
            total_written += len(batch)
            del batch

    if pq_writer:
        pq_writer.close()
    else:
        writer = _create_writer(arrow_schema)
        writer.close()

    elapsed = time.monotonic() - t0
    _emit_benchmark(benchmark, json_output, total_written, elapsed)

    if verbose:
        print(f"Output written: {output_path}", file=sys.stderr)

    return {"rows": total_written, "elapsed_s": round(elapsed, 4)}


def _emit_benchmark(
    benchmark: bool,
    json_output: bool,
    total_rows: int,
    elapsed: float,
) -> None:
    """Print benchmark output to stderr."""
    if not benchmark:
        return
    rate = total_rows / elapsed if elapsed > 0 else 0
    if json_output:
        print(
            json.dumps({"rows": total_rows, "elapsed_s": round(elapsed, 4)}),
            file=sys.stdout,
            flush=True,
        )
    else:
        print(
            f"Convert complete: {total_rows} rows in {elapsed:.3f}s "
            f"({rate:.0f} rows/sec)",
            file=sys.stderr,
        )


# ---- CLI Entry Points ----


def parquet2bcsv_cli() -> None:
    """CLI entry point for parquet2bcsv."""
    parser = argparse.ArgumentParser(
        prog="parquet2bcsv",
        description="Convert Parquet files to BCSV format.",
    )
    parser.add_argument(
        "--version",
        action="version",
        version=f"%(prog)s {pybcsv.__version__}",
    )
    parser.add_argument("input", help="Input Parquet file")
    parser.add_argument(
        "-o",
        "--output",
        default=None,
        help="Output BCSV file (default: INPUT.bcsv)",
    )
    parser.add_argument(
        "-f",
        "--force",
        action="store_true",
        help="Overwrite existing output",
    )
    parser.add_argument(
        "--row-codec",
        default="delta",
        choices=["delta", "delta_sparse", "zoh", "flat"],
        help="Row codec (default: delta)",
    )
    parser.add_argument(
        "--file-codec",
        default="packet_lz4_batch",
        choices=_FILE_CODECS,
        help="File codec (default: packet_lz4_batch)",
    )
    parser.add_argument(
        "--compression-level",
        type=int,
        default=pybcsv.DEFAULT_COMPRESSION_LEVEL,
        help=(
            "Compression level of the file codec 0-9 "
            f"(default: {pybcsv.DEFAULT_COMPRESSION_LEVEL})"
        ),
    )
    parser.add_argument(
        "--packet-size-kb",
        type=int,
        default=pybcsv.DEFAULT_PACKET_SIZE_KB,
        help=f"Packet size in KB (default: {pybcsv.DEFAULT_PACKET_SIZE_KB})",
    )
    parser.add_argument(
        "--chunk-size",
        type=int,
        default=512000,
        help="Internal batch size (default: 512000)",
    )
    parser.add_argument(
        "--null-policy",
        default="reject",
        choices=list(NULL_POLICIES),
        help="Parquet nulls: 'reject' aborts (default); 'nan' fills float "
        "columns with NaN and aborts on any other type; 'zero' fills every "
        "column with the BCSV default (0/False/\"\") -- lossy, a filled zero "
        "is indistinguishable from a measured one",
    )
    parser.add_argument(
        "--no-metadata",
        action="store_true",
        help="Do not store the file-level key/value metadata of the source",
    )
    parser.add_argument(
        "--creation-time",
        type=int,
        help="Creation time in the header, seconds since 1970, 0 = unknown (default: now)",
    )
    parser.add_argument(
        "--no-source-hash",
        action="store_true",
        help="Do not record the SHA-256 of the input (faster on large inputs)",
    )
    parser.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="Verbose output to stderr",
    )
    parser.add_argument(
        "-b",
        "--benchmark",
        action="store_true",
        help="Print timing stats to stderr",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="With --benchmark: JSON timing to stdout",
    )

    args = parser.parse_args()
    if args.creation_time is not None and args.creation_time < 0:
        parser.error("--creation-time must be 0 or more")
    output = args.output or f"{args.input}.bcsv"

    try:
        parquet_to_bcsv(
            input_path=args.input,
            output_path=output,
            row_codec=args.row_codec,
            file_codec=args.file_codec,
            compression_level=args.compression_level,
            packet_size_kb=args.packet_size_kb,
            chunk_size=args.chunk_size,
            force=args.force,
            verbose=args.verbose,
            benchmark=args.benchmark,
            json_output=args.json,
            null_policy=args.null_policy,
            source_hash=not args.no_source_hash,
            metadata={} if args.no_metadata else None,
            creation_time=args.creation_time,
        )
    except (ValueError, FileExistsError, FileNotFoundError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        sys.exit(1 if isinstance(exc, (ValueError, FileNotFoundError)) else 2)


def bcsv2parquet_cli() -> None:
    """CLI entry point for bcsv2parquet."""
    parser = argparse.ArgumentParser(
        prog="bcsv2parquet",
        description="Convert BCSV files to Parquet format.",
    )
    parser.add_argument(
        "--version",
        action="version",
        version=f"%(prog)s {pybcsv.__version__}",
    )
    parser.add_argument("input", help="Input BCSV file")
    parser.add_argument(
        "-o",
        "--output",
        default=None,
        help="Output Parquet file (default: INPUT.parquet)",
    )
    parser.add_argument(
        "-f",
        "--force",
        action="store_true",
        help="Overwrite existing output",
    )
    parser.add_argument(
        "--columns",
        default=None,
        help='Column selection by name: "col1,col2,..."',
    )
    parser.add_argument(
        "--slice",
        default=None,
        help="Python-style row slice: '10:100', ':1000', '500:'",
    )
    parser.add_argument(
        "--parquet-compression",
        default="snappy",
        choices=["none", "snappy", "gzip", "zstd", "lz4"],
        help="Parquet compression (default: snappy)",
    )
    parser.add_argument(
        "--row-group-size",
        type=int,
        default=None,
        help="Max rows per Parquet row group (applied per streamed batch; "
        "values larger than --chunk-size are bounded by the batch size)",
    )
    mut_unflatten = parser.add_mutually_exclusive_group()
    mut_unflatten.add_argument(
        "--unflatten",
        action="store_true",
        default=True,
        help="Reconstruct nested structs (default)",
    )
    mut_unflatten.add_argument(
        "--no-unflatten",
        action="store_false",
        dest="unflatten",
        help="Export flat columns without nesting",
    )
    parser.add_argument(
        "--chunk-size",
        type=int,
        default=512000,
        help="Internal batch size (default: 512000)",
    )
    parser.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="Verbose output to stderr",
    )
    parser.add_argument(
        "-b",
        "--benchmark",
        action="store_true",
        help="Print timing stats to stderr",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="With --benchmark: JSON timing to stdout",
    )
    parser.add_argument(
        "--no-metadata",
        action="store_true",
        help="Do not write the metadata of the BCSV file to the Parquet file",
    )
    parser.add_argument(
        "--restore-nulls",
        action="store_true",
        help="Turn NaN back into null where parquet2bcsv --null-policy nan filled nulls; "
        "fails if a column holds other NaNs too",
    )

    args = parser.parse_args()
    output = args.output or f"{args.input}.parquet"
    do_unflatten = args.unflatten

    col_list: Optional[List[str]] = None
    if args.columns:
        col_list = [c.strip() for c in args.columns.split(",")]

    try:
        bcsv_to_parquet(
            input_path=args.input,
            output_path=output,
            columns=col_list,
            row_slice=args.slice,
            parquet_compression=args.parquet_compression,
            row_group_size=args.row_group_size,
            unflatten=do_unflatten,
            chunk_size=args.chunk_size,
            force=args.force,
            verbose=args.verbose,
            benchmark=args.benchmark,
            json_output=args.json,
            metadata={} if args.no_metadata else None,
            restore_nulls=args.restore_nulls,
        )
    except (ValueError, FileExistsError, FileNotFoundError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        sys.exit(1 if isinstance(exc, (ValueError, FileNotFoundError)) else 2)
