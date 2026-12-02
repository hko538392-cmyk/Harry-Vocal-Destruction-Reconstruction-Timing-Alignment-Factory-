# Spike / listening tools. Built when HVDA_BUILD_SPIKE=ON (scripts/build.sh turns it on). Not part of ctest.
add_executable(hvda_render_preview render_preview.cpp)
target_link_libraries(hvda_render_preview PRIVATE hvda_dsp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_render_preview PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Real-voice artifact diagnostics (metrics + isolation renders + Signalsmith reference).
add_executable(hvda_diagnose diagnose.cpp)
target_link_libraries(hvda_diagnose PRIVATE hvda_dsp hvda_signalsmith)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_diagnose PRIVATE -Wall -Wextra)
endif()

# Fast-delivery passage diagnostics + isolation renders (task 6.7).
add_executable(hvda_fastpass fastpass.cpp)
target_link_libraries(hvda_fastpass PRIVATE hvda_dsp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_fastpass PRIVATE -Wall -Wextra)
endif()
