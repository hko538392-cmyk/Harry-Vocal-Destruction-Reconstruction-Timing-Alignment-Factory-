# The editor workspace (Task 15): Stack lanes + Pitch piano roll. JUCE GUI only, no ARA: the plug-in's
# EditorView feeds it through WorkspaceBackend, and tests/plugin/workspace_test.cpp drives it headless
# with a fake backend. Built whenever JUCE is (HVDA_BUILD_PLUGIN or HVDA_BUILD_UI), so the sanitizer
# configs exercise it too.
# The Blender-rendered bitmaps (assets/render_assets.py), embedded in every binary that shows the UI.
juce_add_binary_data(hvda_ui_assets
  HEADER_NAME HvdaUiAssets.h
  NAMESPACE HvdaUiAssets
  SOURCES
    assets/faceplate.jpg
    assets/bezel.png
    assets/button_up.png
    assets/button_over.png
    assets/button_down.png
    assets/well.png
    assets/knob.png
    assets/led_on.png
    assets/led_off.png
    assets/screw.png)
set_target_properties(hvda_ui_assets PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(hvda_ui STATIC
  Theme.cpp
  Skin.cpp
  StatusBar.cpp
  TrackModel.cpp
  NoteBlob.cpp
  Timeline.cpp
  TopBar.cpp
  TrackHeaders.cpp
  LaneView.cpp
  PianoRoll.cpp
  Inspector.cpp
  Workspace.cpp)
set_target_properties(hvda_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hvda_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
# Same JUCE module configuration as the plug-ins (one definition of every module across the tree).
target_compile_definitions(hvda_ui PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
# JUCE module targets are INTERFACE libraries that compile the module sources into whatever links them;
# linking them here would compile JUCE a second time inside this archive. So hvda_ui takes only their
# include paths and definitions, and every executable / plug-in that uses hvda_ui links the modules itself.
foreach(m juce_core juce_events juce_graphics juce_gui_basics)
  target_include_directories(hvda_ui SYSTEM PUBLIC "$<TARGET_PROPERTY:juce::${m},INTERFACE_INCLUDE_DIRECTORIES>")
  target_compile_definitions(hvda_ui PUBLIC "$<TARGET_PROPERTY:juce::${m},INTERFACE_COMPILE_DEFINITIONS>")
endforeach()
target_link_libraries(hvda_ui PUBLIC hvda_plugin_core)
target_link_libraries(hvda_ui PRIVATE hvda_ui_assets)
# What a consumer must link next to hvda_ui.
add_library(hvda_ui_juce INTERFACE)
target_link_libraries(hvda_ui_juce INTERFACE hvda_ui juce::juce_gui_basics juce::juce_graphics juce::juce_events juce::juce_core
  juce::juce_recommended_config_flags)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_ui PRIVATE -Wall -Wextra)
endif()
