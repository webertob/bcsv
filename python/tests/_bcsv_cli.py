"""Locate compiled BCSV CLI tools for Python tests.

Search order:
  1. ``$BCSV_BUILD_DIR/bin`` (and ``$BCSV_BUILD_DIR`` itself)
  2. ``pybcsv.tools.path()`` (tools bundled/installed with the package)
  3. ``PATH`` (handles .exe on Windows)
  4. common CMake preset build directories under the repository root
"""

from __future__ import annotations

import os
import shutil
from pathlib import Path
from typing import Optional


def _repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def _is_executable(path: Path) -> bool:
    if not path.is_file():
        return False
    if os.name == "nt":
        return True
    return os.access(path, os.X_OK)


def _exe_names(name: str):
    if os.name == "nt":
        return (name + ".exe", name)
    return (name,)


def search_description(name: str) -> str:
    exe = name + (".exe" if os.name == "nt" else "")
    return (
        f"{name} ({exe}) not found; set BCSV_BUILD_DIR to a build directory "
        f"containing bin/{exe}, install pybcsv with bundled tools, or add "
        "the build bin directory to PATH"
    )


def find_tool(name: str) -> Optional[str]:
    """Return an absolute path to *name*, or None when it is unavailable."""
    seen = set()

    def check_dir(directory) -> Optional[str]:
        if directory is None:
            return None
        base = Path(directory).expanduser()
        for exe_name in _exe_names(name):
            candidate = base / exe_name
            key = str(candidate)
            if key in seen:
                continue
            seen.add(key)
            if _is_executable(candidate):
                return str(candidate)
        return None

    env_build = os.environ.get("BCSV_BUILD_DIR")
    if env_build:
        env_path = Path(env_build).expanduser()
        found = check_dir(env_path / "bin") or check_dir(env_path)
        if found:
            return found

    try:
        import pybcsv
        bundled = Path(pybcsv.tools.path(name))
        if _is_executable(bundled):
            return str(bundled)
    except (ImportError, AttributeError, FileNotFoundError, ValueError):
        pass

    for exe_name in _exe_names(name):
        found = shutil.which(exe_name)
        if found and _is_executable(Path(found)):
            return found

    root = _repo_root()
    candidates = [
        "build/ninja-msvc-debug/bin",
        "build/ninja-msvc-release/bin",
        "build/ninja-debug/bin",
        "build/ninja-release/bin",
        "build/clang-debug/bin",
        "build/clang-release/bin",
        "build/gcc-debug/bin",
        "build/gcc-release/bin",
        "build/bin",
        "build/msvc-debug/bin/Debug",
        "build/msvc-release/bin/Release",
        "build/bin/Debug",
        "build/bin/Release",
        "build/ninja-debug",
        "build/ninja-release",
        "build/clang-debug",
        "build/clang-release",
        "build/gcc-debug",
        "build/gcc-release",
        "build",
    ]
    for rel in candidates:
        found = check_dir(root / rel)
        if found:
            return found

    return check_dir(Path.cwd() / "bin") or check_dir(Path.cwd())
