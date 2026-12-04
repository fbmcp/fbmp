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
  # Real licenses: FBMP_LICENSE / FBME_LICENSE at configure time (CI: GitHub secrets), else fbmcp-l's
  # issued CI licenses next to this checkout. No build trusts fbmcp-l's test keys.
  function(fbmp_bridge_license var env_name file)
    set(lic "$ENV{${env_name}}")
    if(NOT lic AND EXISTS "${file}")
      file(READ "${file}" lic)
      string(STRIP "${lic}" lic)
    endif()
    if(NOT lic)
      message(WARNING "No real license in ${env_name}: fbme_bridge_test will fail.")
    endif()
    set(${var} "${lic}" PARENT_SCOPE)
  endfunction()
  fbmp_bridge_license(FBMP_BRIDGE_P_LIC FBMP_LICENSE "${PROJECT_SOURCE_DIR}/../fbmcp-l/fbmp/issued/fbmcp-ci.lic")
  fbmp_bridge_license(FBMP_BRIDGE_E_LIC FBME_LICENSE "${PROJECT_SOURCE_DIR}/../fbmcp-l/fbme/issued/fbmcp-ci.lic")

  include(GoogleTest)
  gtest_discover_tests(fbme_bridge_test
    DISCOVERY_MODE PRE_TEST
    PROPERTIES ENVIRONMENT
      "FBMP_LICENSE=${FBMP_BRIDGE_P_LIC};FBME_LICENSE=${FBMP_BRIDGE_E_LIC}")
endif()
