// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
namespace Bcsv;

// Type of a metadata value: the type code in the file.
internal enum BcsvMetaType
{
    Null   = 0,
    Bool   = 1,
    Int64  = 2,
    UInt64 = 3,
    Double = 4,
    String = 5,
    Json   = 6,
    Bytes  = 7,
}
