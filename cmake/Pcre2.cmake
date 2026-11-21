# Optional PCRE2 (BSD) for Filter::Regex, found on the system:
#   macOS: brew install pcre2     Linux: apt install libpcre2-dev
#   Windows: vcpkg install pcre2
# FBMP_WITH_PCRE2=AUTO uses it when found; ON requires it; OFF skips it
# (Filter::Regex then fails with kUnsupported).

set(FBMP_WITH_PCRE2 AUTO CACHE STRING "Regex filters with PCRE2: AUTO, ON or OFF")
set_property(CACHE FBMP_WITH_PCRE2 PROPERTY STRINGS AUTO ON OFF)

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
  endif()
endfunction()
