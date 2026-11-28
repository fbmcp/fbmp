# Author: Ioannis Brant-Ioannidis

# Style targets for fbmp's own files (vendored code is excluded):
#   fbmp-format, fbmp-format-check, fbmp-lint
# and the shared names format, format-check and lint, which run them. When
# another project in the build (fbme) already defines a shared name, fbmp's
# target is added to it, so one command checks both projects.

find_program(FBMP_CLANG_FORMAT NAMES clang-format
  HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)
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

if(FBMP_CLANG_FORMAT)
  add_custom_target(fbmp-format
    COMMAND ${FBMP_CLANG_FORMAT} -i --style=file ${FBMP_STYLE_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-format (Google style, fbmp)")
  add_custom_target(fbmp-format-check
    COMMAND ${FBMP_CLANG_FORMAT} --dry-run --Werror --style=file
            ${FBMP_STYLE_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Checking Google style formatting (fbmp)")
endif()

if(FBMP_CLANG_TIDY)
  set(FBMP_TIDY_FILES ${FBMP_STYLE_FILES})
  list(FILTER FBMP_TIDY_FILES INCLUDE REGEX "\\.cc$")
  if(WIN32)
    list(FILTER FBMP_TIDY_FILES EXCLUDE REGEX "_posix\\.cc$")
  else()
    list(FILTER FBMP_TIDY_FILES EXCLUDE REGEX "_win\\.cc$")
  endif()
  # A non-Apple clang-tidy needs the SDK path to find system headers.
  set(FBMP_TIDY_EXTRA_ARGS "")
  if(APPLE)
    execute_process(COMMAND xcrun --show-sdk-path
      OUTPUT_VARIABLE FBMP_SDK_PATH OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
    if(FBMP_SDK_PATH)
      set(FBMP_TIDY_EXTRA_ARGS --extra-arg=-isysroot${FBMP_SDK_PATH})
    endif()
  endif()
  add_custom_target(fbmp-lint
    COMMAND ${FBMP_CLANG_TIDY} -p ${PROJECT_BINARY_DIR} --quiet
            ${FBMP_TIDY_EXTRA_ARGS} ${FBMP_TIDY_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-tidy (google-* checks, fbmp)")
endif()

foreach(name format format-check lint)
  if(TARGET fbmp-${name})
    if(NOT TARGET ${name})
      add_custom_target(${name})
    endif()
    add_dependencies(${name} fbmp-${name})
  endif()
endforeach()
