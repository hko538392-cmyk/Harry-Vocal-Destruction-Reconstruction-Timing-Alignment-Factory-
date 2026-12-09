add_library(hvda_test_support STATIC support/Signals.cpp)
target_include_directories(hvda_test_support PUBLIC support)
target_link_libraries(hvda_test_support PUBLIC hvda_dsp)

add_executable(hvda_tests smoke_test.cpp align/sync_test.cpp align/lead_test.cpp io/wav_test.cpp analysis/pitch_track_test.cpp analysis/segments_test.cpp analysis/pitch_marks_test.cpp engine/grain_engine_test.cpp engine/formant_test.cpp engine/humanize_test.cpp corpus/real_voice_test.cpp align/dtw_spike_test.cpp analysis/crude_notes_test.cpp model/edit_test.cpp model/document_model_test.cpp persist/state_codec_test.cpp persist/session_mirror_test.cpp render/render_cache_test.cpp)
target_link_libraries(hvda_tests PRIVATE hvda_test_support Catch2::Catch2WithMain)
# spike_cli_outputs drives the library behind hvda_spike; only present when HVDA_BUILD_SPIKE=ON (scripts/build.sh).
if(TARGET hvda_spike_lib)
  target_sources(hvda_tests PRIVATE spike/spike_cli_test.cpp)
  target_link_libraries(hvda_tests PRIVATE hvda_spike_lib)
endif()
# Corpus tests read tests/corpus.local.json (git-ignored) and SKIP when it is absent.
target_compile_definitions(hvda_tests PRIVATE HVDA_TESTS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_tests PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(hvda_test_support PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Plugin controller-adapter tests (fake ARA host layer; the ARA TestHost needs full Xcode). A separate
# executable: hvda_tests replaces global operator new for its allocation-counting render tests.
add_executable(hvda_plugin_tests plugin/doc_controller_test.cpp plugin/playback_renderer_test.cpp
               plugin/shell_lifecycle_test.cpp plugin/restore_recovery_test.cpp
               plugin/offline_bounce_test.cpp plugin/editor_queries_test.cpp)
target_link_libraries(hvda_plugin_tests PRIVATE hvda_plugin_core hvda_test_support Catch2::Catch2WithMain)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_plugin_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

# HVDA Editor for Logic capture engine (non-ARA auto-capture). Its own executable: it replaces global
# operator new for the audio-thread allocation test.
add_executable(hvda_capture_tests plugin/capture_test.cpp plugin/peer_test.cpp plugin/vocal_sync_test.cpp)
target_link_libraries(hvda_capture_tests PRIVATE hvda_plugin_core hvda_test_support Catch2::Catch2WithMain)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_capture_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Editor workspace tests (headless JUCE components with a fake backend) and the local perf harness
# (not a ctest: frame times are only meaningful on the developer's machine, Release build).
if(TARGET hvda_ui_juce)
  add_executable(hvda_ui_tests plugin/workspace_test.cpp)
  target_link_libraries(hvda_ui_tests PRIVATE hvda_ui_juce hvda_logic_ui hvda_test_support Catch2::Catch2WithMain)
  add_executable(hvda_ui_perf plugin/workspace_perf.cpp)
  target_link_libraries(hvda_ui_perf PRIVATE hvda_ui_juce hvda_test_support)
  add_executable(hvda_ui_render plugin/workspace_render.cpp) # editor screenshots for design review
  target_link_libraries(hvda_ui_render PRIVATE hvda_ui_juce hvda_test_support)
  target_compile_definitions(hvda_ui_render PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
  # the tests / harnesses pump the message loop themselves
  target_compile_definitions(hvda_ui_tests PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
  target_compile_definitions(hvda_ui_perf PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hvda_ui_tests PRIVATE -Wall -Wextra)
    target_compile_options(hvda_ui_perf PRIVATE -Wall -Wextra)
    target_compile_options(hvda_ui_render PRIVATE -Wall -Wextra)
  endif()
endif()

list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
include(Catch)
catch_discover_tests(hvda_tests)
catch_discover_tests(hvda_plugin_tests)
catch_discover_tests(hvda_capture_tests)
if(TARGET hvda_ui_tests)
  catch_discover_tests(hvda_ui_tests)
endif()
