# Author: Ioannis Brant-Ioannidis

# Vendored libdeflate (MIT), decompression and CRC-32 only. It keeps its own
# C style and is excluded from formatting and lint. See
# third_party/libdeflate/VENDORED.txt.
#
# Every libdeflate symbol is renamed to fbmp_libdeflate_* (see
# cmake/libdeflate_prefix.h), so fbmp links next to another copy of
# libdeflate, such as the one inside fbme, without duplicate symbols.

set(FBMP_LIBDEFLATE_DIR ${PROJECT_SOURCE_DIR}/third_party/libdeflate)
set(FBMP_LIBDEFLATE_PREFIX ${PROJECT_SOURCE_DIR}/cmake/libdeflate_prefix.h)

add_library(fbmp_libdeflate OBJECT
  ${FBMP_LIBDEFLATE_DIR}/lib/utils.c
  ${FBMP_LIBDEFLATE_DIR}/lib/arm/cpu_features.c
  ${FBMP_LIBDEFLATE_DIR}/lib/x86/cpu_features.c
  ${FBMP_LIBDEFLATE_DIR}/lib/deflate_decompress.c
  ${FBMP_LIBDEFLATE_DIR}/lib/crc32.c)

# The compressor is only used by tests and benchmarks to make input data.
add_library(fbmp_libdeflate_compress STATIC
  ${FBMP_LIBDEFLATE_DIR}/lib/deflate_compress.c)

foreach(target fbmp_libdeflate fbmp_libdeflate_compress)
  target_include_directories(${target} PUBLIC ${FBMP_LIBDEFLATE_DIR})
  set_target_properties(${target} PROPERTIES
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W0
      /FI${FBMP_LIBDEFLATE_PREFIX}
      $<$<CONFIG:Release,RelWithDebInfo>:/O2>)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -w
      -include ${FBMP_LIBDEFLATE_PREFIX}
      $<$<CONFIG:Release,RelWithDebInfo>:-O2>)
  endif()
  fbmp_set_ipo(${target})
endforeach()

# Hide libdeflate in the shared library too.
function(fbmp_hide_libdeflate_symbols target)
  if(APPLE)
    target_link_options(${target} PRIVATE
      "LINKER:-unexported_symbol,_fbmp_libdeflate_*")
  elseif(NOT WIN32)
    set(script ${PROJECT_BINARY_DIR}/fbmp_exports.map)
    file(WRITE ${script} "{ global: fbmp*; _ZN4fbmp*; local: *; };\n")
    target_link_options(${target} PRIVATE "LINKER:--version-script=${script}")
  endif()
endfunction()
