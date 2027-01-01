"""Type stubs for pybcsv — re-exports from the C++ extension and Python utils."""

from typing import Any, Dict, Optional

from . import tools as tools
from .companion import import_companion as import_companion
from ._bcsv import (
    ColumnType as ColumnType,
    ColumnDefinition as ColumnDefinition,
    Layout as Layout,
    Writer as Writer,
    Reader as Reader,
    ReaderDirectAccess as ReaderDirectAccess,
    Sampler as Sampler,
    CsvWriter as CsvWriter,
    CsvReader as CsvReader,
    FileFlags as FileFlags,
    SamplerMode as SamplerMode,
    SamplerErrorPolicy as SamplerErrorPolicy,
    SamplerCompileResult as SamplerCompileResult,
    read_columns as read_columns,
    write_columns as write_columns,
    read_to_arrow as read_to_arrow,
    write_from_arrow as write_from_arrow,
    convert_file as convert_file,
    type_to_string as type_to_string,
    DEFAULT_COMPRESSION_LEVEL as DEFAULT_COMPRESSION_LEVEL,
    DEFAULT_PACKET_SIZE_KB as DEFAULT_PACKET_SIZE_KB,
    BOOL as BOOL,
    UINT8 as UINT8,
    UINT16 as UINT16,
    UINT32 as UINT32,
    UINT64 as UINT64,
    INT8 as INT8,
    INT16 as INT16,
    INT32 as INT32,
    INT64 as INT64,
    FLOAT as FLOAT,
    DOUBLE as DOUBLE,
    STRING as STRING,
    FLOAT16 as FLOAT16,
    FLOAT8_E4M3 as FLOAT8_E4M3,
    FLOAT8_E5M2 as FLOAT8_E5M2,
)

__version__: str
_BINDINGS_AVAILABLE: bool
_PANDAS_UTILS_AVAILABLE: bool
_POLARS_UTILS_AVAILABLE: bool

def write_dataframe(
    df: object,
    filename: str,
    compression_level: int = 6,
    row_codec: str = "delta",
    type_hints: Optional[Dict[str, ColumnType]] = None,
    strict: bool = False,
    nan_policy: str = "preserve",
    metadata: Optional[Dict[str, Any]] = None,
    creation_time: Optional[int] = None,
) -> None: ...
def read_dataframe(
    filename: str,
    columns: Optional[list] = None,
    optimize_dtypes: bool = True,
) -> object: ...
def to_csv(bcsv_filename: str, csv_filename: str, **csv_kwargs: object) -> None: ...
def from_csv(
    csv_filename: str,
    bcsv_filename: str,
    compression_level: int = 6,
    type_hints: Optional[Dict[str, ColumnType]] = None,
    creation_time: Optional[int] = None,
    **csv_kwargs: object,
) -> None: ...
def parquet_to_bcsv(
    input_path: str,
    output_path: str,
    row_codec: str = "delta",
    file_codec: str = "packet_lz4_batch",
    compression_level: int = 6,
    packet_size_kb: int = 8192,
    chunk_size: int = 512000,
    force: bool = False,
    verbose: bool = False,
    benchmark: bool = False,
    json_output: bool = False,
    null_policy: str = "reject",
    source_hash: bool = True,
    metadata: Optional[Dict[str, Any]] = None,
    creation_time: Optional[int] = None,
) -> Dict[str, Any]: ...
def bcsv_to_parquet(
    input_path: str,
    output_path: str,
    columns: Optional[list] = None,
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
) -> Dict[str, Any]: ...
def read_polars(
    filename: str,
    columns: object = None,
    chunk_size: int = 0,
) -> object: ...
def write_polars(
    df: object,
    filename: str,
    row_codec: str = "delta",
    compression_level: int = 6,
    metadata: Optional[Dict[str, Any]] = None,
    creation_time: Optional[int] = None,
) -> None: ...
def iter_arrow_batches(
    reader: ReaderDirectAccess,
    *,
    batch_size: int = 512000,
    columns: Optional[list] = None,
    start_row: int = 0,
) -> object: ...  # yields pa.RecordBatch
