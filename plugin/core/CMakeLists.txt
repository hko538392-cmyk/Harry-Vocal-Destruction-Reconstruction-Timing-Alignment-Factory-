# Framework-free core of the HVDA Editor plug-ins (no JUCE, no ARA SDK): the document-controller
# adapter over DocumentModel, background analysis, shared render pool and the playback-region math, plus
# the capture engine of HVDA Editor for Logic (non-ARA auto-capture, CaptureEngine / CaptureStore).
# Always built (also in the sanitizer configs) so tests/plugin can exercise it without a host.
add_library(hvda_plugin_core STATIC src/AraShellAdapter.cpp src/ControllerCore.cpp src/PlaybackCore.cpp src/SourceAnalysis.cpp
  src/CaptureStore.cpp src/CaptureEngine.cpp src/PeerRegistry.cpp src/CaptureReader.cpp src/VocalSync.cpp)
set_target_properties(hvda_plugin_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hvda_plugin_core PUBLIC include)
target_link_libraries(hvda_plugin_core PUBLIC hvda_dsp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_plugin_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
