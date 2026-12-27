# Author: Ioannis Brant-Ioannidis

# Target fbmp-lint (clang-tidy) for fbmp's own files (vendored code is excluded), and the shared name lint, which
# runs it. When another project in the build already defines lint, fbmp's target is added to it, so one command
# checks both projects. scripts/lint.sh checks the format.

find_program(FBMP_CLANG_TIDY NAMES clang-tidy
  HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)

file(GLOB_RECURSE FBMP_STYLE_FILES CONFIGURE_DEPENDS
  ${PROJECT_SOURCE_DIR}/include/*.h
  ${PROJECT_SOURCE_DIR}/src/*.h
  ${PROJECT_SOURCE_DIR}/src/*.cc
  ${PROJECT_SOURCE_DIR}/tests/*.h
  ${PROJECT_SOURCE_DIR}/tests/*.cc
  ${PROJECT_SOURCE_DIR}/bench/*.h
  ${PROJECT_SOURCE_DIR}/bench/*.cc
  ${PROJECT_SOURCE_DIR}/fuzz/*.cc
  ${PROJECT_SOURCE_DIR}/parsers/*.h
  ${PROJECT_SOURCE_DIR}/parsers/*.cc
  ${PROJECT_SOURCE_DIR}/examples/plugin_colon/*.cc
  ${PROJECT_SOURCE_DIR}/tests/plugins/*.c)

if(FBMP_CLANG_TIDY)
  set(FBMP_TIDY_FILES ${FBMP_STYLE_FILES})
  list(FILTER FBMP_TIDY_FILES INCLUDE REGEX "\\.cc$")
  # A non-Apple clang-tidy needs the SDK path to find system headers.
  # The fuzzers and examples are not in the build's compile commands, so they get the include folders here.
  set(FBMP_TIDY_EXTRA_ARGS
    --extra-arg=-I${PROJECT_SOURCE_DIR} --extra-arg=-I${PROJECT_SOURCE_DIR}/include
    --extra-arg=-I${PROJECT_SOURCE_DIR}/third_party/libdeflate)
  if(APPLE)
    execute_process(COMMAND xcrun --show-sdk-path
      OUTPUT_VARIABLE FBMP_SDK_PATH OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
    if(FBMP_SDK_PATH)
      list(APPEND FBMP_TIDY_EXTRA_ARGS --extra-arg=-isysroot${FBMP_SDK_PATH})
    endif()
  endif()
  add_custom_target(fbmp-lint
    COMMAND ${FBMP_CLANG_TIDY} -p ${PROJECT_BINARY_DIR} --quiet
            ${FBMP_TIDY_EXTRA_ARGS} ${FBMP_TIDY_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-tidy (google-* checks, fbmp)")
endif()

if(TARGET fbmp-lint)
  if(NOT TARGET lint)
    add_custom_target(lint)
  endif()
  add_dependencies(lint fbmp-lint)
endif()
