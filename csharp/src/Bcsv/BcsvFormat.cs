// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
namespace Bcsv;

/// <summary>Which programs can read the output of <see cref="BcsvFile.Convert"/>.</summary>
public enum BcsvFormat
{
    /// <summary>bcsv 1.6 and later.</summary>
    V1_6 = 0,
    /// <summary>Every program of bcsv 1.5, too.</summary>
    V1_5 = 1,
}
