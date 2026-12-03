# Author: Ioannis Brant-Ioannidis

# fbme bridge: a demo program and an end-to-end test. Built only when the
# fbme sources are found (FBMP_FBME_DIR); fbmp itself never needs fbme.

add_executable(fbme_bridge_demo fbme_bridge_demo.cc)
target_link_libraries(fbme_bridge_demo PRIVATE fbmp fbme::fbme)

if(FBMP_BUILD_TESTS)
  add_executable(fbme_bridge_test fbme_bridge_test.cc)
  # fbme's test archive builders, and fbme's own libdeflate for them.
  target_include_directories(fbme_bridge_test BEFORE PRIVATE
    ${FBMP_FBME_DIR} ${FBMP_FBME_DIR}/third_party/libdeflate)
  target_link_libraries(fbme_bridge_test PRIVATE fbmp fbme::fbme
    fbme_libdeflate_compress GTest::gtest_main)
  file(READ "${PROJECT_SOURCE_DIR}/testdata/license/vectors.json" FBMP_VECTORS_JSON)
  string(JSON FBMP_CASES_LEN LENGTH "${FBMP_VECTORS_JSON}" "cases")
  math(EXPR FBMP_CASES_LAST "${FBMP_CASES_LEN} - 1")
  set(FBMP_BRIDGE_P_LIC "")
  foreach(idx RANGE 0 ${FBMP_CASES_LAST})
    string(JSON case_name GET "${FBMP_VECTORS_JSON}" "cases" ${idx} "name")
    if(case_name STREQUAL "valid_perpetual")
      string(JSON FBMP_BRIDGE_P_LIC GET "${FBMP_VECTORS_JSON}" "cases" ${idx} "token")
      break()
    endif()
  endforeach()

  file(READ "${FBMP_FBME_DIR}/testdata/license/vectors.json" FBME_VECTORS_JSON)
  string(JSON FBME_CASES_LEN LENGTH "${FBME_VECTORS_JSON}" "cases")
  math(EXPR FBME_CASES_LAST "${FBME_CASES_LEN} - 1")
  set(FBMP_BRIDGE_E_LIC "")
  foreach(idx RANGE 0 ${FBME_CASES_LAST})
    string(JSON case_name GET "${FBME_VECTORS_JSON}" "cases" ${idx} "name")
    if(case_name STREQUAL "valid_perpetual")
      string(JSON FBMP_BRIDGE_E_LIC GET "${FBME_VECTORS_JSON}" "cases" ${idx} "token")
      break()
    endif()
  endforeach()

  include(GoogleTest)
  gtest_discover_tests(fbme_bridge_test
    DISCOVERY_MODE PRE_TEST
    PROPERTIES ENVIRONMENT
      "FBMP_LICENSE=${FBMP_BRIDGE_P_LIC};FBME_LICENSE=${FBMP_BRIDGE_E_LIC}")
endif()
