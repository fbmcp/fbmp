# Author: Ioannis Brant-Ioannidis

cmake_minimum_required(VERSION 3.24)

project(fbmp
  VERSION 2.0.0
  DESCRIPTION "Fast bare metal parser for log files"
  LANGUAGES C CXX)

option(FBMP_BUILD_TESTS "Build the GoogleTest unit tests" ${PROJECT_IS_TOP_LEVEL})
option(FBMP_BUILD_BENCH "Build the benchmark harness" ${PROJECT_IS_TOP_LEVEL})
option(FBMP_BUILD_SHARED "Also build the shared library" ON)
option(FBMP_LTO "Enable link-time optimisation in release builds" ON)
option(FBMP_BUILD_FUZZERS "Build the libFuzzer targets (clang only)" OFF)
option(FBMP_BUILD_FBME_BRIDGE
  "Build the fbme bridge examples and test when fbme is found" ON)
option(FBMP_ENABLE_TEST_LICENSE_KEY
  "Include test-only license public key (tests only; never enable in release)"
  ${FBMP_BUILD_TESTS})
string(TIMESTAMP FBMP_BUILD_EPOCH_DEFAULT "%s" UTC)
set(FBMP_BUILD_EPOCH "${FBMP_BUILD_EPOCH_DEFAULT}" CACHE STRING
  "UTC build epoch seconds for license clock-skew floor")
set(FBMP_FBME_DIR "${PROJECT_SOURCE_DIR}/../fbme" CACHE PATH
  "fbme source tree for the bridge examples (optional)")
set(FBMP_EXTRA_PARSERS "" CACHE STRING
  "Folders of parsers to compile into the library (each has a parser.cmake)")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(cmake/FbmpFlags.cmake)
include(cmake/Pgo.cmake)
include(cmake/Libdeflate.cmake)
include(cmake/Simdjson.cmake)
include(cmake/Pcre2.cmake)

# ---------------------------------------------------------------------------
# Library sources.
# ---------------------------------------------------------------------------
set(FBMP_SOURCES
  src/capi/fbmp_c.cc
  src/core/encoding.cc
  src/core/names.cc
  src/core/text_util.cc
  src/engine/filter.cc
  src/engine/filter_compile.cc
  src/engine/regex.cc
  src/engine/session.cc
  src/engine/sink.cc
  src/engine/stream.cc
  src/input/glob.cc
  src/input/loader.cc
  src/license/ed25519_verify.cc
  src/license/license.cc
  src/parsers/csv.cc
  src/parsers/jsonl.cc
  src/parsers/builtin_list.cc
  src/parsers/keymap.cc
  src/parsers/lines.cc
  src/parsers/logfmt.cc
  src/parsers/pattern.cc
  src/parsers/registry.cc
  src/parsers/syslog.cc
  src/platform/cpu.cc
  src/platform/cpu_governor.cc
  src/platform/thread_pool.cc
  src/plugin/c_parser.cc
  src/plugin/plugin_loader.cc
  src/simd/simd_avx2.cc
  src/simd/simd_dispatch.cc
  src/simd/simd_neon.cc
)
if(WIN32)
  list(APPEND FBMP_SOURCES
    src/platform/dynamic_library_win.cc
    src/platform/file_win.cc
    src/platform/virtual_memory_win.cc)
else()
  list(APPEND FBMP_SOURCES
    src/platform/dynamic_library_posix.cc
    src/platform/file_posix.cc
    src/platform/virtual_memory_posix.cc)
endif()

# Parsers compiled in from other folders (FBMP_EXTRA_PARSERS). Writes the
# two lists src/parsers/builtin_list.cc includes.
include(cmake/ExtraParsers.cmake)
fbmp_collect_extra_parsers()

# Compiled once, reused by the static and the shared library.
add_library(fbmp_objects OBJECT ${FBMP_SOURCES})
target_include_directories(fbmp_objects PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_SOURCE_DIR}
  ${FBMP_GENERATED_DIR}
  ${FBMP_LIBDEFLATE_DIR}
  ${FBMP_SIMDJSON_DIR})
target_compile_definitions(fbmp_objects PRIVATE
  FBMP_BUILDING_LIBRARY SIMDJSON_EXCEPTIONS=0
  FBMP_BUILD_EPOCH=${FBMP_BUILD_EPOCH}
  $<$<BOOL:${FBMP_ENABLE_TEST_LICENSE_KEY}>:FBMP_ENABLE_TEST_LICENSE_KEY>)
fbmp_set_library_flags(fbmp_objects)
fbmp_use_pcre2(fbmp_objects PRIVATE)

find_package(Threads REQUIRED)

# Tests and benchmarks also include internal headers from src/.
function(fbmp_add_library name kind)
  add_library(${name} ${kind}
    $<TARGET_OBJECTS:fbmp_objects>
    $<TARGET_OBJECTS:fbmp_libdeflate>
    $<TARGET_OBJECTS:fbmp_simdjson>)
  target_include_directories(${name} PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>)
  target_link_libraries(${name} PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  if(FBMP_PCRE2_FOUND)
    target_link_libraries(${name} PUBLIC ${FBMP_PCRE2_LIBRARY})
  endif()
  fbmp_set_link_flags(${name})
endfunction()

fbmp_add_library(fbmp STATIC)
add_library(fbmp::fbmp ALIAS fbmp)
if(WIN32)
  set_target_properties(fbmp PROPERTIES OUTPUT_NAME fbmp_static)
endif()

if(FBMP_BUILD_SHARED)
  fbmp_add_library(fbmp_shared SHARED)
  fbmp_hide_libdeflate_symbols(fbmp_shared)
  fbmp_hide_pcre2_symbols(fbmp_shared)
  target_compile_definitions(fbmp_shared INTERFACE FBMP_SHARED)
  set_target_properties(fbmp_shared PROPERTIES
    OUTPUT_NAME fbmp
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})
  add_library(fbmp::fbmp_shared ALIAS fbmp_shared)
endif()

# The plugin SDK: headers only (fbmp/plugin.h, fbmp/plugin_sdk.h and what
# they include). A parser plugin uses this and links to nothing from fbmp.
add_library(fbmp_plugin_sdk INTERFACE)
target_include_directories(fbmp_plugin_sdk INTERFACE
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(fbmp_plugin_sdk INTERFACE cxx_std_20)
set_target_properties(fbmp_plugin_sdk PROPERTIES EXPORT_NAME plugin_sdk)
add_library(fbmp::plugin_sdk ALIAS fbmp_plugin_sdk)

# ---------------------------------------------------------------------------
# Install layout: include/fbmp/*.h, lib/, bin/, and the CMake package
# (find_package(fbmp) gives fbmp::plugin_sdk).
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(DIRECTORY include/fbmp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS fbmp_plugin_sdk EXPORT fbmpTargets)
install(EXPORT fbmpTargets NAMESPACE fbmp::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fbmp)
file(WRITE "${PROJECT_BINARY_DIR}/fbmpConfig.cmake"
  "include(\"\${CMAKE_CURRENT_LIST_DIR}/fbmpTargets.cmake\")\n")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/fbmpConfigVersion.cmake"
  COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
install(FILES
  "${PROJECT_BINARY_DIR}/fbmpConfig.cmake"
  "${PROJECT_BINARY_DIR}/fbmpConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fbmp)
install(DIRECTORY examples/plugin_colon
  DESTINATION ${CMAKE_INSTALL_DATADIR}/fbmp/examples)
install(DIRECTORY examples/csharp
  DESTINATION ${CMAKE_INSTALL_DATADIR}/fbmp/examples
  PATTERN "bin" EXCLUDE PATTERN "obj" EXCLUDE)
install(TARGETS fbmp ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(FBMP_BUILD_SHARED)
  install(TARGETS fbmp_shared
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(FILES LICENSE DESTINATION .)
install(FILES third_party/libdeflate/COPYING
  DESTINATION . RENAME LICENSE.libdeflate)
install(FILES third_party/simdjson/LICENSE
  DESTINATION . RENAME LICENSE.simdjson)

# ---------------------------------------------------------------------------
# Tests and benchmarks.
# ---------------------------------------------------------------------------
if(FBMP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(FBMP_BUILD_BENCH)
  add_subdirectory(bench)
endif()
fbmp_add_pgo_train()
if(FBMP_BUILD_FUZZERS)
  add_subdirectory(fuzz)
endif()

# ---------------------------------------------------------------------------
# fbme bridge (optional): examples that feed fbme's outputs into fbmp.
# ---------------------------------------------------------------------------
set(FBMP_HAVE_FBME OFF)
if(FBMP_BUILD_FBME_BRIDGE AND EXISTS "${FBMP_FBME_DIR}/CMakeLists.txt"
   AND NOT FBMP_BUILD_FUZZERS AND FBMP_PGO STREQUAL "")
  set(FBME_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(FBME_BUILD_BENCH OFF CACHE BOOL "" FORCE)
  set(FBME_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  set(FBME_ENABLE_TEST_LICENSE_KEY ${FBMP_ENABLE_TEST_LICENSE_KEY} CACHE BOOL "" FORCE)
  add_subdirectory(${FBMP_FBME_DIR} ${PROJECT_BINARY_DIR}/fbme EXCLUDE_FROM_ALL)
  set(FBMP_HAVE_FBME ON)
  message(STATUS "fbmp: building the fbme bridge with ${FBMP_FBME_DIR}")
  add_subdirectory(examples)
endif()

# Formatting and lint (Google style). The shared targets format,
# format-check and lint also run fbme's checks when fbme is in the build.
include(cmake/StyleTargets.cmake)
