"""The installed CMake package, seen from the outside.

Everything else in this suite builds inside the source tree, where the targets
exist by definition. That is how the package shipped with 1.5.25 could be broken
for every consumer (no find_dependency(Threads)) with all tests green. Here the
finished build is installed to a temporary prefix, a small project consumes it
the way a user would, and scripts/install.sh has to be able to remove it again.

Runs offline and touches nothing outside the temporary directory: no compiler
download, no FetchContent, and the build tree's own install_manifest.txt - which
may record a real installation - is not overwritten.

CTest passes the build's compilers and flags in the environment. Run by hand,
the test uses CMake's defaults.
"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
CMAKE = os.environ.get("BCSV_CMAKE") or shutil.which("cmake")

pytestmark = pytest.mark.skipif(
    sys.platform == "win32" or not CMAKE,
    reason="needs cmake and a Unix toolchain",
)

CONSUMER_CMAKE = """\
cmake_minimum_required(VERSION 3.20)
project(consumer C CXX)

# Deliberately no find_package(Threads): the package has to bring it.
find_package(bcsv CONFIG REQUIRED)
if(NOT bcsv_VERSION VERSION_EQUAL "{version}")
    message(FATAL_ERROR "package reports version '${{bcsv_VERSION}}'")
endif()

add_executable(cpp_namespaced roundtrip.cpp)
target_link_libraries(cpp_namespaced PRIVATE bcsv::bcsv)

# The name packages up to 1.5.25 exported.
add_executable(cpp_plain version.cpp)
target_link_libraries(cpp_plain PRIVATE bcsv)

add_executable(c_namespaced version.c)
target_link_libraries(c_namespaced PRIVATE bcsv::bcsv_c_api)

add_executable(c_plain version.c)
target_link_libraries(c_plain PRIVATE bcsv_c_api)
# Copying the shared library next to the executable needs a real library target.
add_custom_command(TARGET c_plain POST_BUILD
    COMMAND ${{CMAKE_COMMAND}} -E copy $<TARGET_FILE:bcsv_c_api> ${{CMAKE_BINARY_DIR}}/copied_library)
"""

# Default settings on purpose: the default file codec exists only when the
# package passes BCSV_HAS_BATCH_CODEC on to its consumers, and zstd likewise.
ROUNDTRIP_CPP = """\
#include <bcsv/bcsv.h>
#include <bcsv/block_codec.hpp>
#include <cstdio>

int main(int, char** argv) {
    bcsv::Layout layout;
    layout.addColumn({"value", bcsv::ColumnType::DOUBLE});
    bcsv::Writer<bcsv::Layout> writer(layout);
    if (!writer.open(argv[1], true)) return 1;
    for (int i = 0; i < 100; ++i) {
        writer.row().set(0, double(i));
        writer.writeRow();
    }
    writer.close();

    bcsv::BlockCodec zstd;  // links only if the package brings its zstd
    zstd.init(bcsv::BlockAlgorithm::ZSTD, 3);

    bcsv::Reader<bcsv::Layout> reader;
    if (!reader.open(argv[1])) return 2;
    int rows = 0;
    while (reader.readNext()) {
        if (reader.row().get<double>(0) != double(rows)) return 3;
        ++rows;
    }
    const std::string copy = std::string(argv[1]) + ".1_5";
    if (bcsv::convertFile(argv[1], copy, {.target = bcsv::FormatTarget::V1_5}).rows != 100) return 5;
    std::puts(bcsv::getVersion().c_str());
    return rows == 100 ? 0 : 4;
}
"""

VERSION_CPP = """\
#include <bcsv/definitions.h>
#include <cstdio>
#ifndef BCSV_HAS_BATCH_CODEC
#error "the package does not pass BCSV_HAS_BATCH_CODEC on"
#endif
int main() { std::puts(bcsv::version::STRING); }
"""

VERSION_C = """\
#include <bcsv/bcsv_c_api.h>
#include <stdio.h>
int main(void) { puts(bcsv_version()); return 0; }
"""

SUBPROJECT_CMAKE = """\
cmake_minimum_required(VERSION 3.20)
project(parent C CXX)
foreach(part TESTS BENCHMARKS TOOLS EXAMPLES)
    set(BUILD_${{part}} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("{repo}" bcsv)

# BCSV turns module scanning (CMake >= 3.28) off for its own targets only.
get_target_property(scan bcsv_c_api CXX_SCAN_FOR_MODULES)
if(NOT CMAKE_VERSION VERSION_LESS 3.28 AND NOT "${{scan}}" STREQUAL "{expected_scan}")
    message(FATAL_ERROR "bcsv_c_api: CXX_SCAN_FOR_MODULES is '${{scan}}'")
endif()
if(NOT "${{CMAKE_CXX_SCAN_FOR_MODULES}}" STREQUAL "{parent_scan}")
    message(FATAL_ERROR "the parent's CMAKE_CXX_SCAN_FOR_MODULES was changed")
endif()

file(WRITE "${{CMAKE_BINARY_DIR}}/main.c" "int main(void) {{ return 0; }}\\n")
add_executable(uses_cpp "${{CMAKE_BINARY_DIR}}/main.c")
target_link_libraries(uses_cpp PRIVATE bcsv::bcsv)
add_executable(uses_c "${{CMAKE_BINARY_DIR}}/main.c")
target_link_libraries(uses_c PRIVATE bcsv::bcsv_c_api)
"""


def run(*cmd, **kwargs):
    result = subprocess.run([str(c) for c in cmd], capture_output=True,
                            text=True, encoding="utf-8", errors="replace", timeout=240, **kwargs)
    assert result.returncode == 0, (
        f"{' '.join(map(str, cmd))} failed:\n{result.stdout}\n{result.stderr}")
    return result.stdout


def toolchain_args():
    """The settings of the build under test (compiler, flags, sanitizers)."""
    names = ("CMAKE_GENERATOR", "CMAKE_MAKE_PROGRAM", "CMAKE_BUILD_TYPE",
             "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_C_FLAGS",
             "CMAKE_CXX_FLAGS", "CMAKE_EXE_LINKER_FLAGS",
             "CMAKE_OSX_ARCHITECTURES", "CMAKE_OSX_DEPLOYMENT_TARGET")
    args = []
    for name in names:
        value = os.environ.get("BCSV_" + name)
        if value:
            args += ["-G", value] if name == "CMAKE_GENERATOR" else [f"-D{name}={value}"]
    return args


@pytest.fixture(scope="module")
def installed(bin_dir, tmp_path_factory):
    """(prefix, manifest) of a throwaway installation of the finished build."""
    build = bin_dir.parent
    script = build / "cmake_install.cmake"
    if not script.is_file() or not list(build.glob("libbcsv_c_api.*")):
        pytest.skip(f"{build} is not a complete BCSV build")

    prefix = tmp_path_factory.mktemp("installed") / "prefix"
    # LOCAL_ONLY keeps fetched GoogleTest/Benchmark out. Naming the default
    # component makes every CMake version write its manifest under another name
    # than install_manifest.txt.
    before = {p: p.stat().st_mtime_ns for p in build.glob("install_*manifest*.txt")}
    run(CMAKE, f"-DCMAKE_INSTALL_PREFIX={prefix}", "-DCMAKE_INSTALL_LOCAL_ONLY=1",
        "-DCMAKE_INSTALL_COMPONENT=Unspecified", "-P", script)
    written = [p for p in build.glob("install_*manifest*.txt")
               if before.get(p) != p.stat().st_mtime_ns]
    assert [p.name for p in written] != ["install_manifest.txt"]
    manifest = written[0].read_bytes()
    for path in written:
        path.unlink()
    assert str(prefix).encode() in manifest
    return prefix, manifest


def test_consumer_builds_and_runs(installed, tmp_path):
    prefix, _ = installed
    version = (REPO / "VERSION.txt").read_text().strip()
    source, build = tmp_path / "src", tmp_path / "build"
    source.mkdir()
    for name, text in (("CMakeLists.txt", CONSUMER_CMAKE.format(version=version)),
                       ("roundtrip.cpp", ROUNDTRIP_CPP),
                       ("version.cpp", VERSION_CPP), ("version.c", VERSION_C)):
        (source / name).write_text(text)

    run(CMAKE, "-S", source, "-B", build, f"-DCMAKE_PREFIX_PATH={prefix}",
        *toolchain_args())
    run(CMAKE, "--build", build, "--parallel", "2")

    assert run(build / "cpp_namespaced", tmp_path / "data.bcsv").strip() == version
    for name in ("cpp_plain", "c_namespaced", "c_plain"):
        assert run(build / name).strip() == version
    assert (build / "copied_library").stat().st_size > 0


@pytest.mark.parametrize("parent_scan, expected_scan", [("", "OFF"), ("0", "0")])
def test_add_subdirectory(tmp_path, parent_scan, expected_scan):
    """add_subdirectory()/FetchContent users get the package's target names
    (bcsv::bcsv) and keep their own CMAKE_CXX_SCAN_FOR_MODULES.

    Configuring is enough: CMake rejects an unknown :: target at generate time.
    The parent's value is 0, not ON: ON is an error for generators without
    module support, and 0 is just as distinguishable from BCSV's OFF.
    """
    (tmp_path / "CMakeLists.txt").write_text(SUBPROJECT_CMAKE.format(
        repo=REPO, parent_scan=parent_scan, expected_scan=expected_scan))
    define = [f"-DCMAKE_CXX_SCAN_FOR_MODULES={parent_scan}"] if parent_scan else []
    run(CMAKE, "-S", tmp_path, "-B", tmp_path / "build", *define, *toolchain_args())


@pytest.mark.skipif(sys.platform != "linux" or not shutil.which("bash"),
                    reason="install.sh targets Linux")
@pytest.mark.parametrize("build_dir", ["build/install", "build/ninja-release"])
def test_install_script_removes_what_was_installed(installed, tmp_path, build_dir):
    """Uninstall leaves no file behind and keeps its hands off shared directories.

    build/ninja-release is where the script recorded installations up to 1.5.25.
    """
    original, manifest = installed
    prefix = tmp_path / "prefix"
    shutil.copytree(original, prefix, symlinks=True)
    foreign = prefix / "include" / "someone_else.h"
    foreign.write_text("// not ours\n")

    # The script locates build/ relative to itself, so give it a copy.
    script = tmp_path / "repo" / "scripts" / "install.sh"
    script.parent.mkdir(parents=True)
    shutil.copy(REPO / "scripts" / "install.sh", script)
    record = tmp_path / "repo" / build_dir / "install_manifest.txt"
    record.parent.mkdir(parents=True)
    record.write_bytes(manifest.replace(str(original).encode(), str(prefix).encode()))

    # Another prefix than the recorded one: refuse, remove nothing.
    wrong = subprocess.run(["bash", script, "--prefix", tmp_path / "other", "--uninstall"],
                           capture_output=True, text=True, encoding="utf-8", timeout=60)
    assert wrong.returncode != 0
    assert (prefix / "bin" / "csv2bcsv").exists()
    assert not (tmp_path / "other").exists()

    run("bash", script, "--prefix", prefix, "--uninstall")
    assert [p for p in prefix.rglob("*") if not p.is_dir()] == [foreign]
    for own in ("include/bcsv", "include/lz4-1.10.0", "include/zstd-1.6.0",
                "include/xxHash-0.8.3", "lib/cmake/bcsv", "share/doc/bcsv"):
        assert not (prefix / own).exists(), own
    for shared in ("bin", "lib", "include"):
        assert (prefix / shared).is_dir(), shared
