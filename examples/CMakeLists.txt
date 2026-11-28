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
  include(GoogleTest)
  gtest_discover_tests(fbme_bridge_test DISCOVERY_MODE PRE_TEST)
endif()
