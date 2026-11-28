# Author: Ioannis Brant-Ioannidis

# Profile-guided optimisation: build with FBMP_PGO=generate, run
# the benchmark harness as the training workload, then build again with
# FBMP_PGO=use. The presets do this in three commands:
#   cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
#   cmake --preset pgo-use && cmake --build --preset pgo-use
# The profile covers the library and the vendored libdeflate alike.

set(FBMP_PGO "" CACHE STRING "Profile-guided optimisation: '', 'generate' or 'use'")
set_property(CACHE FBMP_PGO PROPERTY STRINGS "" generate use)
set(FBMP_PGO_PROFILE "${PROJECT_BINARY_DIR}/fbmp.profdata" CACHE FILEPATH
  "Merged profile: written by the pgo-train target, read with FBMP_PGO=use")

# The training run: the whole benchmark harness, then the merge.
function(fbmp_add_pgo_train)
  if(NOT FBMP_PGO STREQUAL "generate")
    return()
  endif()
  if(NOT TARGET fbmp_bench)
    message(FATAL_ERROR "FBMP_PGO=generate needs FBMP_BUILD_BENCH=ON")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
    # The merger must come from the same LLVM as the compiler.
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(FBMP_LLVM_PROFDATA NAMES llvm-profdata
      HINTS ${compiler_dir} NO_DEFAULT_PATH)
    if(NOT FBMP_LLVM_PROFDATA AND APPLE)
      execute_process(COMMAND xcrun -f llvm-profdata
        OUTPUT_VARIABLE FBMP_LLVM_PROFDATA OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    endif()
    if(NOT FBMP_LLVM_PROFDATA)
      find_program(FBMP_LLVM_PROFDATA NAMES llvm-profdata REQUIRED)
    endif()
    set(raw_dir ${PROJECT_BINARY_DIR}/pgo-raw)
    add_custom_target(pgo-train
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${raw_dir}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${raw_dir}
      COMMAND ${CMAKE_COMMAND} -E env LLVM_PROFILE_FILE=${raw_dir}/%p.profraw
              $<TARGET_FILE:fbmp_bench> 64
      COMMAND ${FBMP_LLVM_PROFDATA} merge -o ${FBMP_PGO_PROFILE} ${raw_dir}
      DEPENDS fbmp_bench
      USES_TERMINAL
      COMMENT "Training run for PGO: the benchmark harness")
  else()
    # GCC writes .gcda files and MSVC .pgc files as the program exits; the
    # use build reads them directly.
    add_custom_target(pgo-train
      COMMAND $<TARGET_FILE:fbmp_bench> 64
      DEPENDS fbmp_bench
      USES_TERMINAL
      COMMENT "Training run for PGO: the benchmark harness")
  endif()
endfunction()

if(FBMP_PGO STREQUAL "")
  return()
endif()
if(NOT FBMP_PGO MATCHES "^(generate|use)$")
  message(FATAL_ERROR "Unknown FBMP_PGO value: ${FBMP_PGO}")
endif()
if(NOT FBMP_SANITIZE STREQUAL "" OR FBMP_BUILD_FUZZERS)
  message(FATAL_ERROR "FBMP_PGO does not mix with sanitizers or fuzzers")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
  # Clang's own (front-end) instrumentation: its profiles survive small
  # source changes better than GCC-style ones.
  if(FBMP_PGO STREQUAL "generate")
    add_compile_options(-fprofile-instr-generate)
    add_link_options(-fprofile-instr-generate)
  else()
    if(NOT EXISTS "${FBMP_PGO_PROFILE}")
      message(FATAL_ERROR "No profile at ${FBMP_PGO_PROFILE}: build the "
                          "pgo-train target of the pgo-gen preset first")
    endif()
    # Code the training run never reaches (Windows paths, error cases) has
    # no profile; that is expected, so those warnings stay off.
    add_compile_options(-fprofile-instr-use=${FBMP_PGO_PROFILE}
                        -Wno-profile-instr-unprofiled
                        -Wno-profile-instr-out-of-date)
    add_link_options(-fprofile-instr-use=${FBMP_PGO_PROFILE})
  endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  get_filename_component(FBMP_PGO_DIR "${FBMP_PGO_PROFILE}" DIRECTORY)
  if(FBMP_PGO STREQUAL "generate")
    add_compile_options(-fprofile-generate=${FBMP_PGO_DIR}/gcda)
    add_link_options(-fprofile-generate=${FBMP_PGO_DIR}/gcda)
  else()
    add_compile_options(-fprofile-use=${FBMP_PGO_DIR}/gcda
                        -fprofile-partial-training -Wno-missing-profile)
  endif()
elseif(MSVC)
  # MSVC profiles need whole-program optimisation; /GL is added for the
  # library by FBMP_LTO, the linker flags here.
  if(FBMP_PGO STREQUAL "generate")
    add_link_options(/LTCG /GENPROFILE:PGD=${FBMP_PGO_PROFILE})
  else()
    add_link_options(/LTCG /USEPROFILE:PGD=${FBMP_PGO_PROFILE})
  endif()
else()
  message(FATAL_ERROR "FBMP_PGO is not supported with ${CMAKE_CXX_COMPILER_ID}")
endif()
