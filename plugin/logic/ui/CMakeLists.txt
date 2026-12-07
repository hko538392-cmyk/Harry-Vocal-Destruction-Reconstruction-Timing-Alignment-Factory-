# HVDA Editor for Logic: the Workspace backend over the capture engine. JUCE GUI only (no plug-in wrapper),
# so tests/plugin/workspace_test.cpp drives it headless; built whenever hvda_ui is.
add_library(hvda_logic_ui STATIC CaptureBackend.cpp)
set_target_properties(hvda_logic_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hvda_logic_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# hvda_ui carries the JUCE include paths / definitions (not the module sources: see plugin/editor/ui).
target_link_libraries(hvda_logic_ui PUBLIC hvda_ui)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_logic_ui PRIVATE -Wall -Wextra)
endif()
