# Author: Ioannis Brant-Ioannidis

# Compiler and linker flags shared by all fbmp targets.

set(FBMP_SANITIZE "" CACHE STRING "Sanitizer build: '', 'address' or 'thread'")
set_property(CACHE FBMP_SANITIZE PROPERTY STRINGS "" address thread)

# Sanitizers must apply to every target (library, tests, GoogleTest).
if(FBMP_SANITIZE STREQUAL "address")
  if(MSVC)
    add_compile_options(/fsanitize=address)
  else()
    # The vptr check needs RTTI in every object, but the library is built
    # with -fno-rtti, so polymorphic types shared with the (RTTI) client,
    # such as std::function and shared_ptr control blocks, give false
    # reports. Every other UBSan check stays on.
    add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr
                        -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined -fno-sanitize=vptr)
  endif()
elseif(FBMP_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(NOT FBMP_SANITIZE STREQUAL "")
  message(FATAL_ERROR "Unknown FBMP_SANITIZE value: ${FBMP_SANITIZE}")
endif()

# Fuzzing: coverage instrumentation for everything; the fuzz targets add
# the libFuzzer runtime when they link (FBMP_FUZZER_LINK).
if(FBMP_BUILD_FUZZERS)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    # Apple clang ships no libFuzzer runtime. Instrument with its coverage
    # flags and link the runtime of Homebrew LLVM (brew install llvm),
    # together with the libc++ that runtime was built against.
    file(GLOB FBMP_FUZZER_RUNTIME
      /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a)
    if(NOT FBMP_FUZZER_RUNTIME)
      message(FATAL_ERROR "libFuzzer runtime not found: brew install llvm")
    endif()
    list(GET FBMP_FUZZER_RUNTIME 0 FBMP_FUZZER_RUNTIME)
    add_compile_options(
      -fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp)
    set(FBMP_FUZZER_LINK ${FBMP_FUZZER_RUNTIME}
      -L/opt/homebrew/opt/llvm/lib/c++
      -Wl,-rpath,/opt/homebrew/opt/llvm/lib/c++)
  else()
    add_compile_options(-fsanitize=fuzzer-no-link)
    set(FBMP_FUZZER_LINK -fsanitize=fuzzer)
  endif()
endif()

if(FBMP_LTO AND FBMP_SANITIZE STREQUAL "")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT FBMP_IPO_SUPPORTED OUTPUT FBMP_IPO_ERROR)
endif()

# Flags for code that is part of the library itself. The core follows the
# Google style rules that also help speed: no exceptions and no RTTI.
function(fbmp_set_library_flags target)
  set_target_properties(${target} PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4 /permissive- /Zc:__cplusplus /utf-8 /EHs-c- /GR-
      $<$<CONFIG:Release,RelWithDebInfo>:/O2 /Oi /Ob3>)
    target_compile_definitions(${target} PRIVATE
      _HAS_EXCEPTIONS=0 NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
      -fno-exceptions -fno-rtti
      $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
  endif()
  fbmp_set_ipo(${target})
endfunction()

if(NOT MSVC AND NOT APPLE)
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-fno-semantic-interposition" FBMP_HAS_NO_SEMANTIC_INTERPOSITION)
endif()

set(FBMP_OBFUSCATE_FLAGS "")
if(MSVC)
  list(APPEND FBMP_OBFUSCATE_FLAGS /Oi /Ob1)
else()
  list(APPEND FBMP_OBFUSCATE_FLAGS -O3 -fomit-frame-pointer -ffunction-sections -fdata-sections)
  if(FBMP_HAS_NO_SEMANTIC_INTERPOSITION)
    list(APPEND FBMP_OBFUSCATE_FLAGS -fno-semantic-interposition)
  endif()
endif()

function(fbmp_set_link_flags target)
  fbmp_set_ipo(${target})
  if(MSVC)
    target_link_options(${target} PRIVATE
      $<$<CONFIG:Release>:/DEBUG:NONE /OPT:REF /OPT:ICF>)
  elseif(APPLE)
    target_link_options(${target} PRIVATE
      $<$<CONFIG:Release>:-Wl,-x -Wl,-S -Wl,-dead_strip>)
  else()
    target_link_options(${target} PRIVATE
      $<$<CONFIG:Release>:-Wl,-s -Wl,--gc-sections>)
  endif()
endfunction()

function(fbmp_set_ipo target)
  if(FBMP_IPO_SUPPORTED)
    set_target_properties(${target} PROPERTIES
      INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
      INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
  endif()
endfunction()
