"""Canonical constants for the BCSV benchmark suite.

Every script imports these from here.
"""

from __future__ import annotations

from collections import OrderedDict

# ---------------------------------------------------------------------------
# Macro sizing
# ---------------------------------------------------------------------------
TYPE_ROWS: dict[str, int] = {
    "MACRO-SMALL": 10_000,
    "MACRO-LARGE": 500_000,
}

MACRO_FILE_STEMS: dict[str, str] = {
    "MACRO-SMALL": "macro_small",
    "MACRO-LARGE": "macro_large",
}

LANGUAGE_SIZE_BY_TYPE: dict[str, str] = {
    "MACRO-SMALL": "S",
    "MACRO-LARGE": "L",
}

# ---------------------------------------------------------------------------
# Macro mode aliases (canonical display name → raw JSON mode strings)
#
# Used by report generation, operator summary, and interleaved comparison.
# ---------------------------------------------------------------------------
MODE_ALIASES: OrderedDict[str, list[str]] = OrderedDict([
    ("CSV", ["CSV"]),
    # Library default writer (Delta row codec, batch LZ4, 8 MB packets, default level).
    ("BCSV Default", ["BCSV Default"]),
    # Flat row codec since harness revision 3. Up to 1.5.25 the raw name "BCSV Flexible"
    # was the default (Delta) writer; lib.compare refuses that comparison by identity.
    ("BCSV Flexible Dense",
     ["BCSV Flexible", "BCSV Flat", "BCSV Standard", "BCSV Flexible Flat",
      "BCSV Flexible Dense"]),
    ("BCSV Flexible ZoH",
     ["BCSV Flexible ZoH", "BCSV ZoH", "BCSV Flexible-ZoH"]),
    ("BCSV Flexible Delta",
     ["BCSV Flexible Delta"]),
    ("BCSV Static Dense",
     ["BCSV Static", "BCSV Static Flat", "BCSV Static Standard", "BCSV Static Dense"]),
    ("BCSV Static ZoH",
     ["BCSV Static ZoH", "BCSV Static-ZoH"]),
    ("BCSV Static Delta",
     ["BCSV Static Delta"]),
    ("Parquet Snappy",
     ["Parquet Snappy"]),
    ("Parquet ZSTD",
     ["Parquet ZSTD"]),
    ("Parquet Uncompressed",
     ["Parquet Uncompressed"]),
])

# Raw-mode -> canonical display-mode lookup.
_RAW_TO_CANONICAL_MODE: dict[str, str] = {
    raw: display
    for display, aliases in MODE_ALIASES.items()
    for raw in aliases
}


def canonical_mode(raw_mode: str) -> str:
    """Return the canonical display mode for *raw_mode*, or *raw_mode* if unknown."""
    return _RAW_TO_CANONICAL_MODE.get(str(raw_mode), str(raw_mode))


# ---------------------------------------------------------------------------
# Micro benchmark group classification
# ---------------------------------------------------------------------------
MICRO_GROUPS: dict[str, str] = {
    # prefix → group label (ordered: more specific prefixes first)
    "BM_Get_":          "Get",
    "BM_Set_":          "Set",
    "BM_VisitConst":    "Visit",
    "BM_RowViewVisit":  "Visit",
    "BM_Visit":         "Visit",
    "BM_Serialize":     "Serialize",
    "BM_Deserialize":   "Deserialize",
    "BM_CsvWriteRow":   "CsvWriteRow",
    "BM_CsvWrite":      "CsvWriteRow",
    "BM_RowConstruct":  "RowConstruct",
    "BM_RowClear":      "RowClear",
}

MICRO_GROUP_ORDER: list[str] = [
    "Get",
    "Set",
    "Visit",
    "Serialize",
    "Deserialize",
    "CsvWriteRow",
    "RowConstruct",
    "RowClear",
    "Other",
]


def classify_micro(name: str) -> str:
    """Return the group label for a micro benchmark by name prefix."""
    for prefix, group in MICRO_GROUPS.items():
        if name.startswith(prefix):
            return group
    return "Other"
