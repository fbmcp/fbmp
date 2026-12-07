# Author: Ioannis Brant-Ioannidis

include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE
  EXCLUDE_FROM_ALL)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_executable(fbmp_tests
  capi_smoke.c
  capi_test.cc
  context_test.cc
  encoding_test.cc
  engine_test.cc
  filter_test.cc
  inputs_test.cc
  license_test.cc
  parsers_test.cc
  plugin_test.cc
  registry_test.cc
  simd_test.cc
  stream_test.cc
  tags_test.cc
  explain_test.cc
  text_util_test.cc)
target_link_libraries(fbmp_tests PRIVATE fbmp fbmp_libdeflate_compress
  GTest::gtest_main)
target_include_directories(fbmp_tests PRIVATE ${FBMP_LIBDEFLATE_DIR})
target_compile_definitions(fbmp_tests PRIVATE
  FBMP_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/testdata")
if(FBMP_PCRE2_FOUND)
  target_compile_definitions(fbmp_tests PRIVATE FBMP_WITH_PCRE2)
endif()

# Test plugins, built the way users build theirs: headers only, no link to
# fbmp. "good" holds the example plugin; "bad" holds plugins that must be
# refused.
add_subdirectory(${PROJECT_SOURCE_DIR}/examples/plugin_colon
  ${CMAKE_CURRENT_BINARY_DIR}/plugin_colon)
set_target_properties(fbmp_colon PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/plugins_good)
# The same plugin as "colon_c", for the C API test (the global registry
# already has a C++ "colon" from registry_test.cc).
add_library(fbmp_colon_c MODULE
  ${PROJECT_SOURCE_DIR}/examples/plugin_colon/colon_plugin.cc)
target_link_libraries(fbmp_colon_c PRIVATE fbmp::plugin_sdk)
target_compile_definitions(fbmp_colon_c PRIVATE
  FBMP_COLON_PARSER_NAME="colon_c")
set_target_properties(fbmp_colon_c PROPERTIES PREFIX ""
  CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/plugins_c)
# With MSVC it uses the other C runtime than the tests (/MDd against /MD,
# or the reverse), to show that no C++ type crosses the plugin boundary.
if(MSVC)
  set_target_properties(fbmp_colon_c PROPERTIES MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<NOT:$<CONFIG:Debug>>:Debug>DLL")
endif()
add_dependencies(fbmp_tests fbmp_colon_c)
foreach(name clash future_abi)
  add_library(fbmp_${name} MODULE plugins/${name}_plugin.c)
  target_link_libraries(fbmp_${name} PRIVATE fbmp::plugin_sdk)
  set_target_properties(fbmp_${name} PROPERTIES PREFIX ""
    C_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/plugins_bad)
  add_dependencies(fbmp_tests fbmp_${name})
endforeach()
add_dependencies(fbmp_tests fbmp_colon)
target_compile_definitions(fbmp_tests PRIVATE
  FBMP_TEST_COLON_PLUGIN="$<TARGET_FILE:fbmp_colon>"
  FBMP_TEST_COLON_C_PLUGIN="$<TARGET_FILE:fbmp_colon_c>"
  FBMP_TEST_CLASH_PLUGIN="$<TARGET_FILE:fbmp_clash>"
  FBMP_TEST_FUTURE_ABI_PLUGIN="$<TARGET_FILE:fbmp_future_abi>"
  FBMP_TEST_GOOD_PLUGIN_DIR="$<TARGET_FILE_DIR:fbmp_colon>")

# A real license for the tests that need a usable one: FBMP_LICENSE at configure time (CI: a GitHub
# secret), else fbmcp-l's issued CI license next to this checkout. No build trusts fbmcp-l's test keys.
set(FBMP_TEST_LICENSE "$ENV{FBMP_LICENSE}")
set(FBMP_CI_LICENSE_FILE "${PROJECT_SOURCE_DIR}/../fbmcp-l/fbmp/issued/fbmcp-ci.lic")
if(NOT FBMP_TEST_LICENSE AND EXISTS "${FBMP_CI_LICENSE_FILE}")
  file(READ "${FBMP_CI_LICENSE_FILE}" FBMP_TEST_LICENSE)
  string(STRIP "${FBMP_TEST_LICENSE}" FBMP_TEST_LICENSE)
endif()
if(NOT FBMP_TEST_LICENSE)
  message(WARNING "No real fbmp license: set FBMP_LICENSE before configuring. Tests that need a usable license will fail.")
endif()

include(GoogleTest)
# The test that measures CPU use runs alone: tests running next to it (ctest -j)
# take the CPU it measures.
gtest_discover_tests(fbmp_tests
  DISCOVERY_MODE PRE_TEST
  TEST_FILTER "-*CapsMeasuredCpu"
  PROPERTIES ENVIRONMENT "FBMP_LICENSE=${FBMP_TEST_LICENSE}")
gtest_discover_tests(fbmp_tests
  DISCOVERY_MODE PRE_TEST
  TEST_FILTER "*CapsMeasuredCpu"
  PROPERTIES ENVIRONMENT "FBMP_LICENSE=${FBMP_TEST_LICENSE}" RUN_SERIAL TRUE)
