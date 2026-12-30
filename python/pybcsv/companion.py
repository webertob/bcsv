# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Import of the ``<file>.meta.json`` that pybcsv 1.5 wrote next to converted Parquet files.

Since 1.6 this metadata is in the BCSV file. This is the only code that still knows the old format.
"""

import argparse
import hashlib
import json
import os
import shutil
import sys
import tempfile

import pybcsv

SUFFIX = ".meta.json"


def import_companion(bcsv_path) -> dict:
    """Move the metadata of ``<bcsv_path>.meta.json`` into the BCSV file, which becomes a file of 1.6.

    The file is replaced only after the new one was verified; the ``.meta.json`` stays. The rows, the codecs
    and the creation time do not change. Raises ValueError if the ``.meta.json`` does not describe this file.
    Returns the report of convert_file().
    """
    path = os.fspath(bcsv_path)
    companion = path + SUFFIX
    with open(companion, encoding="utf-8") as fh:
        doc = json.load(fh)
    pairs = doc.get("key_value_metadata") if isinstance(doc, dict) else None
    if not isinstance(pairs, dict) or doc.get("metadata_json_version") != 1:
        raise ValueError(f"'{companion}' was not written by parquet_to_bcsv() of pybcsv 1.5")
    if any(key.startswith("bcsv.") for key in pairs):
        raise ValueError(f"'{companion}' uses keys with the reserved prefix 'bcsv.'")

    def check(key, actual):
        if doc.get(key) != actual:
            raise ValueError(f"'{companion}' does not describe '{path}': {key} is {doc.get(key)!r} there, "
                             f"but {actual!r} for the file. Nothing was imported.")

    check("bcsv_bytes", os.path.getsize(path))
    if doc.get("bcsv_sha256") is not None:  # None after parquet_to_bcsv(bcsv_hash=False)
        with open(path, "rb") as fh:
            check("bcsv_sha256", hashlib.file_digest(fh, "sha256").hexdigest())

    provenance = {f"bcsv.provenance.{key}": doc[key] for key in ("source_path", "source_sha256")
                  if doc.get(key) is not None}
    with pybcsv.Reader() as reader:
        reader.open(path)
        metadata = {**reader.header_metadata(), **pairs, **provenance}

    target = os.path.realpath(path)
    with tempfile.TemporaryDirectory(prefix=".bcsv-import-", dir=os.path.dirname(target)) as folder:
        new = os.path.join(folder, "new.bcsv")
        report = pybcsv.convert_file(target, new, metadata=metadata)
        check("bcsv_rows", report["rows"])
        shutil.copymode(target, new)
        os.replace(new, target)
    return report


def main() -> None:
    """The console script bcsv-import-companion."""
    parser = argparse.ArgumentParser(
        prog="bcsv-import-companion",
        description="Move the metadata of FILE.meta.json, written by pybcsv 1.5, into the BCSV file. "
                    "The file becomes a file of version 1.6, which programs of 1.5 cannot read.")
    parser.add_argument("--version", action="version", version=f"%(prog)s {pybcsv.__version__}")
    parser.add_argument("files", nargs="+", metavar="FILE", help="BCSV file, or its .meta.json")
    failed = False
    for name in parser.parse_args().files:
        path = name.removesuffix(SUFFIX)
        try:
            print(f"{path}: imported, {import_companion(path)['rows']} rows")
        except (OSError, RuntimeError, TypeError, ValueError) as exc:
            failed = True
            print(f"Error: {path}: {exc}", file=sys.stderr)
    sys.exit(failed)
