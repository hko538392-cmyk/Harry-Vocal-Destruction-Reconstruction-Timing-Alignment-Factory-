# Spike / listening tools. Built when HVDA_BUILD_SPIKE=ON (scripts/build.sh turns it on). Not part of ctest.
add_executable(hvda_render_preview render_preview.cpp)
target_link_libraries(hvda_render_preview PRIVATE hvda_dsp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_render_preview PRIVATE -Wall -Wextra -Wpedantic)
endif()
