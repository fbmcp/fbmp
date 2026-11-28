# Author: Ioannis Brant-Ioannidis

# A parser plugin built on its own, against an installed fbmp:
#
#   cmake -S examples/plugin_colon -B build/plugin -DCMAKE_PREFIX_PATH=<fbmp install>
#   cmake --build build/plugin
#
# It needs only fbmp's headers (the fbmp::plugin_sdk target) and links to
# nothing from fbmp, so it loads into any fbmp of the same plugin ABI
# version, whatever compiler or C runtime built it.
cmake_minimum_required(VERSION 3.24)
project(fbmp_colon_plugin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(NOT TARGET fbmp::plugin_sdk)
  find_package(fbmp REQUIRED)
endif()

add_library(fbmp_colon MODULE colon_plugin.cc)
target_link_libraries(fbmp_colon PRIVATE fbmp::plugin_sdk)
# File name "fbmp_colon.<ext>", so Registry::LoadPluginDir() finds it.
set_target_properties(fbmp_colon PROPERTIES PREFIX "")
