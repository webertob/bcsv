# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
# 
# This file is part of the BCSV library.
# 
# Licensed under the MIT License. See LICENSE file in the project root 
# for full license information.

"""Pandas integration utilities for pybcsv."""

import os
import numpy as np
from typing import Optional, Union, Dict, Any
import warnings

try:
    import pandas as pd
    PANDAS_AVAILABLE = True
except ImportError:
    PANDAS_AVAILABLE = False
    pd = None

from . import Layout, ColumnType, Writer, Reader, FileFlags
from . import DEFAULT_COMPRESSION_LEVEL

# Import columnar I/O if available (requires numpy headers in bindings)
try:
    from ._bcsv import read_columns as _read_columns, write_columns as _write_columns
    _COLUMNAR_AVAILABLE = True
except ImportError:
    try:
        from _bcsv import read_columns as _read_columns, write_columns as _write_columns
        _COLUMNAR_AVAILABLE = True
    except ImportError:
        _COLUMNAR_AVAILABLE = False

# Import Arrow interop if available
try:
    from ._bcsv import read_to_arrow as _read_to_arrow
    import pyarrow  # noqa: F401
    _ARROW_AVAILABLE = True
except ImportError:
    try:
        from _bcsv import read_to_arrow as _read_to_arrow
        import pyarrow  # noqa: F401
        _ARROW_AVAILABLE = True
    except ImportError:
        _ARROW_AVAILABLE = False


def _get_bcsv_type_from_pandas_dtype(dtype) -> ColumnType:
    """Convert pandas dtype to BCSV ColumnType."""
    if pd.api.types.is_bool_dtype(dtype):
        return ColumnType.BOOL
    elif pd.api.types.is_integer_dtype(dtype):
        if dtype == np.int8:
            return ColumnType.INT8
        elif dtype == np.int16:
            return ColumnType.INT16
        elif dtype == np.int32:
            return ColumnType.INT32
        elif dtype == np.int64:
            return ColumnType.INT64
        elif dtype == np.uint8:
            return ColumnType.UINT8
        elif dtype == np.uint16:
            return ColumnType.UINT16
        elif dtype == np.uint32:
            return ColumnType.UINT32
        elif dtype == np.uint64:
            return ColumnType.UINT64
        else:
            # Default to INT64 for other integer types
            return ColumnType.INT64
    elif pd.api.types.is_float_dtype(dtype):
        if getattr(dtype, "numpy_dtype", dtype) == np.float16:   # also Arrow-backed
            return ColumnType.FLOAT16
        elif dtype == np.float32:
            return ColumnType.FLOAT
        else:
            return ColumnType.DOUBLE
    elif pd.api.types.is_string_dtype(dtype) or pd.api.types.is_object_dtype(dtype):
        return ColumnType.STRING
    else:
        # Default to STRING for unknown types
        warnings.warn(f"Unknown dtype {dtype}, defaulting to STRING", UserWarning)
        return ColumnType.STRING


def _get_pandas_dtype_from_bcsv_type(col_type: ColumnType) -> Union[str, np.dtype]:
    """Convert BCSV ColumnType to pandas dtype."""
    type_mapping = {
        ColumnType.BOOL: bool,
        ColumnType.INT8: np.int8,
        ColumnType.INT16: np.int16,
        ColumnType.INT32: np.int32,
        ColumnType.INT64: np.int64,
        ColumnType.UINT8: np.uint8,
        ColumnType.UINT16: np.uint16,
        ColumnType.UINT32: np.uint32,
        ColumnType.UINT64: np.uint64,
        ColumnType.FLOAT: np.float32,
        ColumnType.DOUBLE: np.float64,
        ColumnType.STRING: str,
        ColumnType.FLOAT16: np.float16,
        ColumnType.FLOAT8_E4M3: np.float32,
        ColumnType.FLOAT8_E5M2: np.float32,
    }
    return type_mapping.get(col_type, str)


def write_dataframe(df,
                    filename: str,
                    compression_level: int = DEFAULT_COMPRESSION_LEVEL,
                    row_codec: str = "delta",
                    type_hints: Optional[Dict[str, ColumnType]] = None,
                    strict: bool = False,
                    nan_policy: str = "preserve",
                    metadata: Optional[Dict[str, Any]] = None,
                    creation_time: Optional[int] = None) -> None:
    """
    Write a pandas DataFrame to a BCSV file via the C++ columnar path.

    All data is converted to numpy arrays/string lists in Python, then passed
    to C++ write_columns which runs the entire write loop under GIL release.

    Args:
        df: The pandas DataFrame to write
        filename: Output BCSV filename (str or pathlib.Path)
        compression_level: Compression level (0=no compression, 1-9 of the file codec; 6+ selects
            LZ4HC on the default batch codec, default: 6)
        row_codec: Row codec to use ('delta', 'delta_sparse', 'zoh', or 'flat', default: 'delta')
        type_hints: Optional dictionary mapping column names to specific BCSV types
        strict: If True, raise ValueError when any column contains NaN/None
                values (equivalent to nan_policy="raise"; kept for backward
                compatibility and takes precedence over nan_policy).
        nan_policy: How to handle NaN/None values (default "preserve"):
            - "preserve": float/double columns write NaN through bit-exactly
              (NaN is a legitimate IEEE-754 value; the BCSV binary format
              round-trips it). Non-float columns cannot represent NaN/None
              and are still coerced to zero/False/empty-string with a warning.
            - "coerce": legacy behavior — NaN/None in every column type is
              replaced with zero/False/empty-string (float NaN becomes 0.0),
              with a warning.
            - "raise": raise ValueError when any column contains NaN/None.
        metadata: Pairs for the file header, as for Writer.open().
        creation_time: Seconds since 1970, 0 = unknown, as for Writer.open(); None: now.

    Note: pandas cannot distinguish float NaN from missing (None becomes NaN
    in float columns), so with "preserve" both are written as NaN. Reading
    the file back yields NaN in those cells. When converting to parquet via
    pybcsv.parquet_utils note that parquet *nulls* are a distinct concept —
    NaN values pass through, nulls are rejected (see to_parquet docs).
    """
    if not PANDAS_AVAILABLE:
        raise ImportError("pandas is not available. Please install pandas to use this function.")
    if not _COLUMNAR_AVAILABLE:
        raise ImportError("Columnar I/O is not available in this build. "
                          "Rebuild pybcsv with numpy headers available.")

    if nan_policy not in ("preserve", "coerce", "raise"):
        raise ValueError(f"Invalid nan_policy: {nan_policy!r} "
                         f"(expected 'preserve', 'coerce' or 'raise')")

    filename = os.fspath(filename)

    if strict:
        nan_policy = "raise"

    if nan_policy == "raise":
        null_cols = [str(c) for c in df.columns if df[c].isna().any()]
        if null_cols:
            raise ValueError(
                f"NaN/None values found in columns: {null_cols}. "
                f"Use nan_policy='preserve' to keep float NaN, "
                f"nan_policy='coerce' to replace with zero/False/empty-string, "
                f"or handle missing values before calling write_dataframe().")

    col_order = [str(c) for c in df.columns]
    col_types = []
    columns: Dict[str, Any] = {}

    for col_name in col_order:
        if type_hints and col_name in type_hints:
            ct = type_hints[col_name]
        else:
            ct = _get_bcsv_type_from_pandas_dtype(df[col_name].dtype)
        col_types.append(ct)

        col = df[col_name]
        is_float_col = ct in (ColumnType.FLOAT, ColumnType.DOUBLE, ColumnType.FLOAT16,
                              ColumnType.FLOAT8_E4M3, ColumnType.FLOAT8_E5M2)

        if col.isna().any():
            if is_float_col and nan_policy == "preserve":
                # NaN is a valid IEEE-754 value; the binary format
                # round-trips it bit-exactly.  Nullable extension dtypes
                # (e.g. pandas Float64) and object columns need an explicit
                # conversion so pd.NA/None become np.nan in a plain numpy
                # array (np.ascontiguousarray cannot convert NAType).
                if (isinstance(col.dtype, pd.api.extensions.ExtensionDtype)
                        or col.dtype == object):
                    # float64 for FLOAT too: write_columns narrows it and
                    # refuses a value beyond the float32 range.
                    col = pd.Series(col.to_numpy(dtype=np.float64, na_value=np.nan),
                                    index=col.index)
            else:
                nan_cols = col.isna().sum()
                warnings.warn(
                    f"Column '{col_name}' contains {nan_cols} NaN/None values. "
                    f"These will be replaced with zero/False/empty-string since BCSV has no null type."
                    + (" Use nan_policy='preserve' to keep float NaN." if is_float_col else ""),
                    UserWarning, stacklevel=2)
                if ct == ColumnType.STRING:
                    col = col.fillna("")
                elif is_float_col:
                    col = col.fillna(0.0)
                elif ct == ColumnType.BOOL:
                    col = col.fillna(False)
                else:
                    col = col.fillna(0)

        if ct == ColumnType.STRING:
            columns[col_name] = col.astype(str).tolist()
        else:
            columns[col_name] = np.ascontiguousarray(col.values)

    _write_columns(filename, columns, col_order, col_types,
                   row_codec, compression_level, metadata=metadata, creation_time=creation_time)


def _widen_to_inferred_types(table):
    """Cast an Arrow table to the types pandas infers from plain Python values."""
    import pyarrow.compute as pc

    int64_max = np.iinfo(np.int64).max
    fields = []
    for field, column in zip(table.schema, table.columns):
        wide = field.type
        if pyarrow.types.is_uint64(wide):
            if pc.max(column).as_py() <= int64_max:
                wide = pyarrow.int64()
        elif pyarrow.types.is_integer(wide):
            wide = pyarrow.int64()
        elif pyarrow.types.is_floating(wide):
            wide = pyarrow.float64()
        fields.append(field.with_type(wide))
    return table.cast(pyarrow.schema(fields))


def read_dataframe(filename: str, 
                  columns: Optional[list] = None,
                  optimize_dtypes: bool = True):
    """
    Read a BCSV file into a pandas DataFrame with optimized memory usage.
    
    Args:
        filename: BCSV file to read (str or pathlib.Path)
        columns: Optional list of column names to read (default: all columns).
            The DataFrame has them in this order.
        optimize_dtypes: True (default) keeps the width of the BCSV column types
            (int32, float32, ...). False gives the dtypes pandas infers from plain
            Python values: int64, float64, and uint64 only for a column with a
            value above the int64 range.
        
    Returns:
        pandas DataFrame containing the data

    Raises:
        RuntimeError: the file cannot be read, or it lacks one of ``columns``.
            Without pyarrow a missing column is left out with a UserWarning
            instead.
        TypeError: ``columns`` is a single string.
    """
    if not PANDAS_AVAILABLE:
        raise ImportError("pandas is not available. Please install pandas to use this function.")

    filename = os.fspath(filename)

    # A string is a sequence of names too, one per letter.
    if isinstance(columns, (str, bytes)):
        raise TypeError("columns must be a list of column names, not a single string")

    # Fastest path: Arrow C Data Interface → zero-copy to_pandas
    if _ARROW_AVAILABLE:
        table = _read_to_arrow(filename, columns=columns)
        if not optimize_dtypes:
            if table.num_rows == 0:
                return pd.DataFrame(columns=table.column_names)
            table = _widen_to_inferred_types(table)
        return table.to_pandas()

    reader = Reader()
    try:
        if not reader.open(filename):
            raise RuntimeError(f"Failed to open file for reading: {filename}")
            
        layout = reader.layout()
        
        # Get column information
        all_column_names = layout.get_column_names()
        all_column_types = layout.get_column_types()
        
        # Filter columns if specified
        if columns is not None:
            # In the requested order, as on the Arrow path
            columns = list(columns)
            index_of = {name: idx for idx, name in enumerate(all_column_names)}
            filtered_names = [name for name in columns if name in index_of]
            column_indices = [index_of[name] for name in filtered_names]
            filtered_types = [all_column_types[idx] for idx in column_indices]
            
            missing_cols = set(columns) - set(filtered_names)
            if missing_cols:
                warnings.warn(f"Columns not found in BCSV file: {missing_cols}", UserWarning)
            
            column_names = filtered_names
            column_types = filtered_types
        else:
            column_indices = None
            column_names = all_column_names
            column_types = all_column_types
        
        # Read all data using optimized reader
        data = reader.read_all()
        
        if not data:
            # Empty DataFrame with correct column structure and optimized dtypes
            dtype_dict = {}
            if optimize_dtypes:
                for col_name, col_type in zip(column_names, column_types):
                    dtype_dict[col_name] = _get_pandas_dtype_from_bcsv_type(col_type)
            return pd.DataFrame(columns=column_names).astype(dtype_dict)
        
        # Filter columns efficiently using numpy-style indexing if needed
        if column_indices is not None:
            # Pre-allocate filtered data list
            filtered_data = [None] * len(data)
            for i, row in enumerate(data):
                filtered_data[i] = [row[idx] for idx in column_indices]
            data = filtered_data
        
        # Create DataFrame with pre-computed dtypes for optimal memory usage
        if optimize_dtypes:
            # Create DataFrame with object dtype first (fastest creation)
            df = pd.DataFrame(data, columns=column_names)
            
            # Convert columns to optimal dtypes in batch
            dtype_conversions = {}
            for col_name, col_type in zip(column_names, column_types):
                target_dtype = _get_pandas_dtype_from_bcsv_type(col_type)
                dtype_conversions[col_name] = target_dtype
            
            # Use astype with dictionary for vectorized conversion
            try:
                df = df.astype(dtype_conversions)
            except (ValueError, TypeError) as e:
                warnings.warn(f"Could not convert dtypes in batch: {e}. Falling back to individual column conversion.", UserWarning)
                # Fallback to individual column conversion
                for col_name, target_dtype in dtype_conversions.items():
                    try:
                        df[col_name] = df[col_name].astype(target_dtype)
                    except (ValueError, TypeError) as e:
                        warnings.warn(f"Could not convert column '{col_name}' to {target_dtype}: {e}", UserWarning)
        else:
            df = pd.DataFrame(data, columns=column_names)
        
        return df
    finally:
        reader.close()


def to_csv(bcsv_filename: str, csv_filename: str, **csv_kwargs) -> None:
    """
    Convert a BCSV file to CSV format.
    
    Args:
        bcsv_filename: Input BCSV file (str or pathlib.Path)
        csv_filename: Output CSV file (str or pathlib.Path)
        **csv_kwargs: Additional arguments passed to pandas.DataFrame.to_csv()
    """
    if not PANDAS_AVAILABLE:
        raise ImportError("pandas is not available. Please install pandas to use this function.")
    
    bcsv_filename = os.fspath(bcsv_filename)
    csv_filename = os.fspath(csv_filename)
    df = read_dataframe(bcsv_filename)
    
    # Set default CSV parameters
    csv_params = {
        'index': False,
        'encoding': 'utf-8'
    }
    csv_params.update(csv_kwargs)
    
    df.to_csv(csv_filename, **csv_params)


# read_csv() options that only say how the file is cut into cells. With any other
# option the caller has customised the parsing, and from_csv() leaves it to pandas.
_CELL_OPTIONS = frozenset(('sep', 'delimiter', 'quotechar', 'encoding', 'encoding_errors', 'compression'))


def _restore_texts(df, csv_filename, csv_params, type_hints) -> None:
    """Give the STRING columns of df the text of the file.

    read_csv() has made "NA" a missing value and "007" a number (in a column hinted
    as STRING, or in a block of rows of a large file). Which columns are STRING is
    known only after that read, so their text is read separately; every other
    column stays as read_csv() returned it.
    """
    def is_string(c):
        if c in type_hints:
            return type_hints[c] == ColumnType.STRING
        return _get_bcsv_type_from_pandas_dtype(df[c].dtype) == ColumnType.STRING

    def is_changed(c):
        return (c in type_hints or df[c].isna().any() or
                (df[c].dtype == object and pd.api.types.infer_dtype(df[c]) != 'string'))

    def is_rounded(c):      # a missing value made it float64
        return (type_hints.get(c) in (ColumnType.INT64, ColumnType.UINT64) and
                df[c].dtype == np.float64 and df[c].abs().max() >= 2**53)

    strings = [c for c in df.columns if is_string(c) and is_changed(c)]
    wanted = strings + [c for c in df.columns if is_rounded(c)]
    if not wanted:
        return
    with warnings.catch_warnings():
        warnings.simplefilter('ignore')     # the first read has given them
        texts = pd.read_csv(csv_filename, **csv_params, dtype=dict.fromkeys(wanted, str),
                            keep_default_na=False, na_values=[''])
    if len(texts) != len(df) or not texts.columns.equals(df.columns):
        return
    for c in wanted:
        if c in strings:
            df[c] = texts[c].array
            continue
        try:
            df[c] = pd.array([pd.NA if missing else int(t) for t, missing in zip(texts[c], df[c].isna())],
                             dtype='Int64' if type_hints[c] == ColumnType.INT64 else 'UInt64')
        except (ValueError, TypeError, OverflowError):
            pass        # not all plain integers: write_dataframe() decides


def from_csv(csv_filename: str, 
            bcsv_filename: str,
            compression_level: int = DEFAULT_COMPRESSION_LEVEL,
            type_hints: Optional[Dict[str, ColumnType]] = None,
            creation_time: Optional[int] = None,
            **csv_kwargs) -> None:
    """
    Convert a CSV file to BCSV format.
    
    Args:
        csv_filename: Input CSV file (str or pathlib.Path)
        bcsv_filename: Output BCSV file (str or pathlib.Path)
        compression_level: Compression level (0=no compression, 1-9 of the file codec; 6+ selects
            LZ4HC on the default batch codec, default: 6)
        type_hints: Optional dictionary mapping column names to specific BCSV types
        creation_time: Seconds since 1970, 0 = unknown, as for Writer.open(); None: now.
        **csv_kwargs: Additional arguments passed to pandas.read_csv()

    A STRING column (hinted, or found to be text) holds the text of the file:
    "NA", "null" or "007" stay as they are, and an empty cell is an empty string.
    In numeric columns pandas decides what is a missing value ("NA", "null", ...).

    This applies to a regular file and as long as csv_kwargs has only ``sep``,
    ``delimiter``, ``quotechar``, ``encoding``, ``encoding_errors`` and
    ``compression``. With any other option (``dtype``, ``na_values``, ``engine``,
    ``parse_dates``, ...) the columns are written as pandas returns them, where
    "NA" in a text column is missing and becomes an empty string.
    """
    if not PANDAS_AVAILABLE:
        raise ImportError("pandas is not available. Please install pandas to use this function.")
    
    csv_filename = os.fspath(csv_filename)
    bcsv_filename = os.fspath(bcsv_filename)

    # Set default CSV reading parameters
    csv_params = {
        'encoding': 'utf-8'
    }
    csv_params.update(csv_kwargs)
    
    df = pd.read_csv(csv_filename, **csv_params)
    if _CELL_OPTIONS.issuperset(csv_params) and os.path.isfile(os.path.expanduser(csv_filename)):
        _restore_texts(df, csv_filename, csv_params, type_hints or {})
    write_dataframe(df, bcsv_filename, compression_level=compression_level, type_hints=type_hints,
                    creation_time=creation_time)