# Author: Ioannis Brant-Ioannidis

# Vendored simdjson (Apache-2.0), the single-header amalgamation, for the
# JSONL parser. Built without exceptions, like the rest of fbmp.

set(FBMP_SIMDJSON_DIR ${PROJECT_SOURCE_DIR}/third_party/simdjson)

add_library(fbmp_simdjson OBJECT ${FBMP_SIMDJSON_DIR}/simdjson.cpp)
target_include_directories(fbmp_simdjson PUBLIC ${FBMP_SIMDJSON_DIR})
target_compile_definitions(fbmp_simdjson PUBLIC SIMDJSON_EXCEPTIONS=0)
set_target_properties(fbmp_simdjson PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
  POSITION_INDEPENDENT_CODE ON)
if(MSVC)
  target_compile_options(fbmp_simdjson PRIVATE /W0 /EHs-c- /GR-
    $<$<CONFIG:Release,RelWithDebInfo>:/O2>)
  target_compile_definitions(fbmp_simdjson PRIVATE _HAS_EXCEPTIONS=0)
else()
  target_compile_options(fbmp_simdjson PRIVATE -w -fno-exceptions -fno-rtti
    $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
endif()
fbmp_set_ipo(fbmp_simdjson)
