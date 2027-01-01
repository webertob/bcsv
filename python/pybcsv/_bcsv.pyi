"""Python bindings for the BCSV (Binary CSV) library"""

from collections.abc import Sequence
import enum
import os
from typing import Any, overload

DEFAULT_COMPRESSION_LEVEL: int
"""Default compression level used by every writer entry point."""

DEFAULT_PACKET_SIZE_KB: int
"""Default packet/block size in KiB."""

class ColumnType(enum.Enum):
    BOOL = 0

    UINT8 = 1

    UINT16 = 2

    UINT32 = 3

    UINT64 = 4

    INT8 = 5

    INT16 = 6

    INT32 = 7

    INT64 = 8

    FLOAT = 9

    DOUBLE = 10

    STRING = 11

    FLOAT16 = 12

    FLOAT8_E4M3 = 13

    FLOAT8_E5M2 = 14

BOOL: ColumnType = ColumnType.BOOL

UINT8: ColumnType = ColumnType.UINT8

UINT16: ColumnType = ColumnType.UINT16

UINT32: ColumnType = ColumnType.UINT32

UINT64: ColumnType = ColumnType.UINT64

INT8: ColumnType = ColumnType.INT8

INT16: ColumnType = ColumnType.INT16

INT32: ColumnType = ColumnType.INT32

INT64: ColumnType = ColumnType.INT64

FLOAT: ColumnType = ColumnType.FLOAT

DOUBLE: ColumnType = ColumnType.DOUBLE

STRING: ColumnType = ColumnType.STRING

FLOAT16: ColumnType = ColumnType.FLOAT16

FLOAT8_E4M3: ColumnType = ColumnType.FLOAT8_E4M3

FLOAT8_E5M2: ColumnType = ColumnType.FLOAT8_E5M2

class ColumnDefinition:
    def __init__(self, name: str, type: ColumnType) -> None: ...
    @property
    def name(self) -> str: ...
    @name.setter
    def name(self, arg: str, /) -> None: ...
    @property
    def type(self) -> ColumnType: ...
    @type.setter
    def type(self, arg: ColumnType, /) -> None: ...
    def __repr__(self) -> str: ...

class Layout:
    @overload
    def __init__(self) -> None: ...
    @overload
    def __init__(self, arg: Sequence[ColumnDefinition], /) -> None: ...
    @overload
    def add_column(self, column: ColumnDefinition) -> None: ...
    @overload
    def add_column(self, name: str, type: ColumnType) -> None: ...
    def column_count(self) -> int: ...
    def column_name(self, index: int) -> str: ...
    def column_type(self, index: int) -> ColumnType: ...
    def has_column(self, name: str) -> bool: ...
    def column_index(self, name: str) -> int: ...
    def get_column_names(self) -> list[str]: ...
    def get_column_types(self) -> list[ColumnType]: ...
    def get_column(self, index: int) -> ColumnDefinition: ...
    def __len__(self) -> int: ...
    def __getitem__(self, arg: int, /) -> ColumnDefinition: ...
    def __repr__(self) -> str: ...

class FileFlags(enum.IntFlag):
    NONE = 0

    ZERO_ORDER_HOLD = 1

    NO_FILE_INDEX = 2

    STREAM_MODE = 4

    BATCH_COMPRESS = 8

    DELTA_ENCODING = 16

    SCHEMA_SECTION = 32

    DELTA_SPARSE = 64

    ZSTD_COMPRESS = 128

    HEADER_METADATA = 256

NONE: FileFlags = FileFlags.NONE

ZERO_ORDER_HOLD: FileFlags = FileFlags.ZERO_ORDER_HOLD

NO_FILE_INDEX: FileFlags = FileFlags.NO_FILE_INDEX

STREAM_MODE: FileFlags = FileFlags.STREAM_MODE

BATCH_COMPRESS: FileFlags = FileFlags.BATCH_COMPRESS

DELTA_ENCODING: FileFlags = FileFlags.DELTA_ENCODING

SCHEMA_SECTION: FileFlags = FileFlags.SCHEMA_SECTION

DELTA_SPARSE: FileFlags = FileFlags.DELTA_SPARSE

ZSTD_COMPRESS: FileFlags = FileFlags.ZSTD_COMPRESS

HEADER_METADATA: FileFlags = FileFlags.HEADER_METADATA

class Writer:
    def __init__(self, layout: Layout, row_codec: str = "delta") -> None: ...
    def open(
        self,
        filename: str,
        overwrite: bool = False,
        compression_level: int = 6,
        block_size_kb: int = 8192,
        flags: FileFlags = FileFlags.BATCH_COMPRESS,
        *,
        metadata: dict[str, Any] | None = None,
        column_metadata: dict[str | int, dict[str, Any]] | None = None,
        metadata_from: Reader | ReaderDirectAccess | None = None,
        metadata_columns: list[str | int | None] | None = None,
        creation_time: int | None = None,
    ) -> bool: ...
    def set_footer_metadata(self, metadata: dict[str, Any]) -> None: ...
    def write_row(self, arg: list, /) -> None: ...
    def write_rows(self, arg: list, /) -> None:
        """Write multiple rows efficiently with batching"""

    def close(self) -> None: ...
    def flush(self, wait: bool = True) -> None:
        """wait=False (1.5.23): hand the packet to the background thread and return."""
        ...
    def is_open(self) -> bool: ...
    def row_count(self) -> int: ...
    def row_codec(self) -> str: ...
    def compression_level(self) -> int: ...
    def file_flags(self) -> FileFlags: ...
    def layout(self) -> Layout: ...
    def write_batch(self, batch: object) -> None: ...  # batch: pa.RecordBatch
    def __enter__(self) -> Writer: ...
    def __exit__(self, *args) -> None: ...
    def __repr__(self) -> str: ...

class Reader:
    def __init__(self) -> None: ...
    def open(self, filename: str) -> bool: ...
    def layout(self) -> Layout: ...
    def read_next(self) -> bool: ...
    def close(self) -> None: ...
    def is_open(self) -> bool: ...
    def file_flags(self) -> FileFlags: ...
    def compression_level(self) -> int: ...
    def row_pos(self) -> int: ...
    def version_string(self) -> str: ...
    def creation_time(self) -> int: ...
    def has_footer(self) -> bool: ...
    def metadata(self) -> dict[str, Any]:
        """The user's pairs of header and footer"""

    def header_metadata(self) -> dict[str, Any]:
        """All pairs of the header, the reserved "bcsv." keys included"""

    def footer_metadata(self) -> dict[str, Any]:
        """All pairs of the footer, the reserved "bcsv." keys included"""

    def column_metadata(self) -> dict[str, dict[str, Any]]:
        """Column attributes as {column name: {attribute: value}}"""

    def count_rows(self) -> int:
        """Count the total number of rows in the file"""

    def row_value(self, column: int) -> object:
        """Get a typed value from the current row by column index"""

    def row_dict(self) -> dict:
        """Get the current row as a dict {column_name: value}"""

    def read_batch(self, batch_size: int = 10000) -> object:
        """
        Read up to batch_size rows into a dict of numpy arrays/lists. Returns None at EOF.
        """

    def read_row(self) -> object: ...
    def read_all(self) -> list: ...
    def __enter__(self) -> Reader: ...
    def __exit__(self, *args) -> None: ...
    def __iter__(self) -> Reader: ...
    def __next__(self) -> object: ...
    def __repr__(self) -> str: ...

def type_to_string(arg: ColumnType, /) -> str:
    """Convert ColumnType to string"""

class CsvWriter:
    def __init__(
        self, layout: Layout, delimiter: str = ",", decimal_sep: str = "."
    ) -> None: ...
    def open(
        self, filename: str, overwrite: bool = False, include_header: bool = True
    ) -> bool: ...
    def close(self) -> None: ...
    def is_open(self) -> bool: ...
    def row_count(self) -> int: ...
    def layout(self) -> Layout: ...
    def delimiter(self) -> str: ...
    def decimal_separator(self) -> str: ...
    def __enter__(self) -> CsvWriter: ...
    def __exit__(self, *args) -> None: ...
    def write_row(self, arg: list, /) -> None: ...
    def write_rows(self, arg: list, /) -> None:
        """Write multiple rows efficiently"""

class CsvReader:
    def __init__(
        self, layout: Layout, delimiter: str = ",", decimal_sep: str = "."
    ) -> None: ...
    def open(self, filename: str, has_header: bool = True) -> bool: ...
    def read_next(self) -> bool: ...
    def close(self) -> None: ...
    def is_open(self) -> bool: ...
    def row_pos(self) -> int: ...
    def file_line(self) -> int: ...
    def layout(self) -> Layout: ...
    def delimiter(self) -> str: ...
    def decimal_separator(self) -> str: ...
    def error_msg(self) -> str: ...
    def parse_error_count(self) -> int: ...
    def read_row(self) -> object: ...
    def read_all(self) -> list: ...
    def __enter__(self) -> CsvReader: ...
    def __exit__(self, *args) -> None: ...
    def __iter__(self) -> CsvReader: ...
    def __next__(self) -> object: ...

class ReaderDirectAccess:
    def __init__(self) -> None: ...
    def open(self, filename: str, rebuild_footer: bool = False) -> bool: ...
    def read(self, index: int) -> list: ...
    def row_count(self) -> int: ...
    def layout(self) -> Layout: ...
    def close(self) -> None: ...
    def is_open(self) -> bool: ...
    def file_flags(self) -> FileFlags: ...
    def compression_level(self) -> int: ...
    def version_string(self) -> str: ...
    def creation_time(self) -> int: ...
    def has_footer(self) -> bool: ...
    def metadata(self) -> dict[str, Any]:
        """The user's pairs of header and footer"""

    def header_metadata(self) -> dict[str, Any]:
        """All pairs of the header, the reserved "bcsv." keys included"""

    def footer_metadata(self) -> dict[str, Any]:
        """All pairs of the footer, the reserved "bcsv." keys included"""

    def column_metadata(self) -> dict[str, dict[str, Any]]:
        """Column attributes as {column name: {attribute: value}}"""

    def __enter__(self) -> ReaderDirectAccess: ...
    def __exit__(self, *args) -> None: ...
    def __len__(self) -> int: ...
    def __getitem__(self, arg: int, /) -> list: ...
    def __repr__(self) -> str: ...
    def read_arrow_batch(
        self,
        start_row: int = 0,
        batch_size: int = 512000,
        columns: list[str] | None = None,
    ) -> object: ...  # returns pa.RecordBatch or None at EOF

class SamplerMode(enum.Enum):
    TRUNCATE = 0

    EXPAND = 1

TRUNCATE: SamplerMode = SamplerMode.TRUNCATE

EXPAND: SamplerMode = SamplerMode.EXPAND

class SamplerErrorPolicy(enum.Enum):
    THROW = 0

    SKIP_ROW = 1

    SATURATE = 2

THROW: SamplerErrorPolicy = SamplerErrorPolicy.THROW

SKIP_ROW: SamplerErrorPolicy = SamplerErrorPolicy.SKIP_ROW

SATURATE: SamplerErrorPolicy = SamplerErrorPolicy.SATURATE

class SamplerCompileResult:
    @property
    def success(self) -> bool: ...
    @property
    def error_msg(self) -> str: ...
    @property
    def error_position(self) -> int: ...
    def __bool__(self) -> bool: ...
    def __repr__(self) -> str: ...

class Sampler:
    def __init__(self, reader: Reader) -> None: ...
    def set_conditional(self, expr: str) -> SamplerCompileResult: ...
    def get_conditional(self) -> str: ...
    def set_selection(self, expr: str) -> SamplerCompileResult: ...
    def get_selection(self) -> str: ...
    def set_mode(self, mode: SamplerMode) -> None: ...
    def get_mode(self) -> SamplerMode: ...
    def set_error_policy(self, policy: SamplerErrorPolicy) -> None: ...
    def get_error_policy(self) -> SamplerErrorPolicy: ...
    def output_layout(self) -> Layout: ...
    def next(self) -> bool: ...
    def row(self) -> list: ...
    def source_row_pos(self) -> int: ...
    def bulk(self) -> list: ...
    def is_conditional_passthrough(self) -> bool: ...
    def is_selection_passthrough(self) -> bool: ...
    def window_capacity(self) -> int: ...
    def disassemble(self) -> str: ...
    def __iter__(self) -> Sampler: ...
    def __next__(self) -> object: ...

def read_columns(filename: str) -> dict:
    """
    Read a BCSV file into a dict of numpy arrays (numeric) and lists (strings)
    """

def write_columns(
    filename: str,
    columns: dict,
    col_order: list,
    col_types: list,
    row_codec: str = "delta",
    compression_level: int = 6,
    flags: FileFlags = FileFlags.BATCH_COMPRESS,
    *,
    metadata: dict[str, Any] | None = None,
    creation_time: int | None = None,
) -> None:
    """Write a dict of numpy arrays/lists to a BCSV file"""

def read_to_arrow(
    filename: str,
    columns: list | None = None,
    chunk_size: int = 0,
    *,
    dictionary: bool = False,
) -> object:
    """
    Read a BCSV file into a pyarrow.Table via Arrow C Data Interface (zero-copy).
    Set chunk_size > 0 for chunked reading (returns Table from multiple batches).
    dictionary=True returns string columns dictionary-encoded.
    """

def write_from_arrow(
    table: object,
    filename: str,
    row_codec: str = "delta",
    compression_level: int = 6,
    flags: FileFlags = FileFlags.BATCH_COMPRESS,
    null_policy: str | None = None,
    *,
    metadata: dict[str, Any] | None = None,
    creation_time: int | None = None,
) -> None:
    """
    Write a pyarrow Table/RecordBatch to a BCSV file.
    null_policy: 'reject', 'nan' or 'zero' as in parquet_to_bcsv(). None: nulls are refused in
    integer and bool columns, and written as NaN and "" in float and string columns.
    """

def convert_file(
    src: str | os.PathLike,
    dst: str | os.PathLike,
    *,
    to: str = "1.6",
    row_codec: str | None = None,
    file_codec: str | None = None,
    compression_level: int | None = None,
    block_size_kb: int | None = None,
    metadata: dict[str, Any] | None = None,
    footer_metadata: dict[str, Any] | None = None,
    drop_metadata: bool = False,
    widen_small_floats: bool = False,
    salvage: bool = False,
    overwrite: bool = False,
    creation_time: int | None = None,
) -> dict[str, Any]:
    """
    Write a BCSV file of any readable version again, as a file of 1.6 or, with to="1.5", as one that
    every program of bcsv 1.5 can read. metadata and footer_metadata are merged into those of the input;
    drop_metadata leaves those of the input out. Returns {'rows', 'packets_copied', 'changes'}.
    """
