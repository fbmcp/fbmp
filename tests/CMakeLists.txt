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
  parsers_test.cc
  registry_test.cc
  simd_test.cc
  stream_test.cc
  text_util_test.cc)
target_link_libraries(fbmp_tests PRIVATE fbmp fbmp_libdeflate_compress
  GTest::gtest_main)
target_include_directories(fbmp_tests PRIVATE ${FBMP_LIBDEFLATE_DIR})
target_compile_definitions(fbmp_tests PRIVATE
  FBMP_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/testdata")
if(FBMP_PCRE2_FOUND)
  target_compile_definitions(fbmp_tests PRIVATE FBMP_WITH_PCRE2)
endif()

include(GoogleTest)
gtest_discover_tests(fbmp_tests DISCOVERY_MODE PRE_TEST)
