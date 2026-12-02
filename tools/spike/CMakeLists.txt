# Spike / listening tools. hvda_spike_lib (and its test) build in every configuration; the executables
# build only when HVDA_BUILD_SPIKE=ON (scripts/build.sh turns it on). Not part of ctest.

# M0 gate CLI (task 9). The logic lives in hvda_spike_lib so tests/spike can drive it without a subprocess.
add_library(hvda_spike_lib STATIC SpikeCli.cpp SpikeMetrics.cpp)
target_include_directories(hvda_spike_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(hvda_spike_lib PUBLIC hvda_dsp PRIVATE hvda_signalsmith)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_spike_lib PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(NOT HVDA_BUILD_SPIKE)
  return()
endif()

add_executable(hvda_spike main.cpp)
target_link_libraries(hvda_spike PRIVATE hvda_spike_lib)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_spike PRIVATE -Wall -Wextra -Wpedantic)
endif()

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

# Humanize diagnostics (task 6.9): micro-pitch, shimmer, aperiodicity, flux, correct-mode transitions.
add_executable(hvda_humanize humanize_diag.cpp)
target_link_libraries(hvda_humanize PRIVATE hvda_spike_lib hvda_signalsmith)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_humanize PRIVATE -Wall -Wextra)
endif()
