# Framework-free DSP core. No JUCE, no ARA: pure C++17, unit-testable.
add_library(hvda_dsp STATIC src/Version.cpp src/io/Wav.cpp src/analysis/PitchTrack.cpp src/analysis/Segments.cpp src/analysis/PitchMarks.cpp src/analysis/CrudeNotes.cpp src/engine/GrainEngine.cpp src/engine/Formant.cpp src/engine/Humanize.cpp src/align/DtwSpike.cpp src/align/Sync.cpp src/align/Lead.cpp src/model/Edit.cpp src/model/DocumentModel.cpp src/persist/StateCodec.cpp src/persist/FileSystem.cpp src/persist/SessionMirror.cpp src/render/RenderCache.cpp src/render/RenderScheduler.cpp src/render/RenderUnits.cpp)
set_target_properties(hvda_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hvda_dsp PUBLIC include PRIVATE src)
target_compile_features(hvda_dsp PUBLIC cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(hvda_dsp PUBLIC Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  # -ffp-contract=off: no FMA fusion, so renders are bit-identical across arm64 and x86_64.
  target_compile_options(hvda_dsp PRIVATE -Wall -Wextra -Wpedantic -ffp-contract=off)
endif()
target_link_libraries(hvda_dsp PRIVATE hvda_dr_wav)
