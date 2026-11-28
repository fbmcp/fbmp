# Author: Ioannis Brant-Ioannidis

# libFuzzer targets. On macOS they need Homebrew LLVM for the runtime (see
# cmake/FbmpFlags.cmake):
#   cmake --preset fuzz && cmake --build --preset fuzz
#   ./build/fuzz/fuzz/fbmp_parsers_fuzzer -max_total_time=60
#   ./build/fuzz/fuzz/fbmp_search_fuzzer -max_total_time=60
foreach(name parsers_fuzzer search_fuzzer)
  add_executable(fbmp_${name} ${name}.cc)
  target_link_libraries(fbmp_${name} PRIVATE fbmp ${FBMP_FUZZER_LINK})
  target_include_directories(fbmp_${name} PRIVATE ${PROJECT_SOURCE_DIR})
endforeach()
