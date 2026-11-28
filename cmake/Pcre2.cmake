# Author: Ioannis Brant-Ioannidis

# Optional PCRE2 (BSD) for Filter::Regex, found on the system:
#   macOS: brew install pcre2     Linux: apt install libpcre2-dev
#   Windows: vcpkg install pcre2
# FBMP_WITH_PCRE2=AUTO uses it when found; ON requires it; OFF skips it
# (Filter::Regex then fails with kUnsupported).
#
# FBMP_PCRE2_STATIC=ON means FBMP_PCRE2_LIBRARY is a static library: it is
# built into the shared library, its symbols are kept private there, and it
# is installed to lib/ next to the static library, which needs it to link.
# The release packages use this, so they need no PCRE2 installed.

set(FBMP_WITH_PCRE2 AUTO CACHE STRING "Regex filters with PCRE2: AUTO, ON or OFF")
set_property(CACHE FBMP_WITH_PCRE2 PROPERTY STRINGS AUTO ON OFF)
option(FBMP_PCRE2_STATIC "FBMP_PCRE2_LIBRARY is a static library" OFF)

set(FBMP_PCRE2_FOUND OFF)
if(NOT FBMP_WITH_PCRE2 STREQUAL "OFF")
  find_path(FBMP_PCRE2_INCLUDE pcre2.h
    HINTS /opt/homebrew/opt/pcre2/include /usr/local/opt/pcre2/include)
  find_library(FBMP_PCRE2_LIBRARY NAMES pcre2-8 libpcre2-8
    HINTS /opt/homebrew/opt/pcre2/lib /usr/local/opt/pcre2/lib)
  if(FBMP_PCRE2_INCLUDE AND FBMP_PCRE2_LIBRARY)
    set(FBMP_PCRE2_FOUND ON)
    message(STATUS "fbmp: regex filters with PCRE2 (${FBMP_PCRE2_LIBRARY})")
  elseif(FBMP_WITH_PCRE2 STREQUAL "ON")
    message(FATAL_ERROR "FBMP_WITH_PCRE2=ON but PCRE2 was not found")
  else()
    message(STATUS "fbmp: PCRE2 not found, Filter::Regex is unsupported")
  endif()
endif()

function(fbmp_use_pcre2 target scope)
  if(FBMP_PCRE2_FOUND)
    target_compile_definitions(${target} ${scope} FBMP_WITH_PCRE2)
    target_include_directories(${target} ${scope} ${FBMP_PCRE2_INCLUDE})
    if(FBMP_PCRE2_STATIC)
      # Without it, pcre2.h declares the functions as DLL imports on Windows.
      target_compile_definitions(${target} ${scope} PCRE2_STATIC)
    endif()
  endif()
endfunction()

# A static PCRE2 linked into the shared library must not be exported from
# it, or it would clash with another PCRE2 in the same process. Elsewhere
# than macOS, the libdeflate version script and dllexport already do this.
function(fbmp_hide_pcre2_symbols target)
  if(FBMP_PCRE2_FOUND AND FBMP_PCRE2_STATIC AND APPLE)
    target_link_options(${target} PRIVATE "LINKER:-unexported_symbol,_pcre2_*")
  endif()
endfunction()

if(FBMP_PCRE2_FOUND AND FBMP_PCRE2_STATIC)
  include(GNUInstallDirs)
  install(FILES ${FBMP_PCRE2_LIBRARY} DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
