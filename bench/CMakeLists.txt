# Author: Ioannis Brant-Ioannidis

add_executable(fbmp_bench bench_main.cc)
target_link_libraries(fbmp_bench PRIVATE fbmp)
fbmp_set_ipo(fbmp_bench)
if(NOT MSVC)
  target_compile_options(fbmp_bench PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
endif()
