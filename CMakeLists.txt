cmake_minimum_required(VERSION 3.22)

# Universal binary (Apple Silicon + Intel). Must be set before project().
# Sanitizer/native configs override via -DCMAKE_OSX_ARCHITECTURES=arm64 (or x86_64).
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")

project(HVDA VERSION 0.1.0 LANGUAGES C CXX OBJC OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export only plugin entry points (avoids JUCE symbol clashes inside hosts).
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_OBJC_VISIBILITY_PRESET hidden)
set(CMAKE_OBJCXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(HVDA_BUILD_PLUGIN "Build the JUCE/ARA plugins (Task 14+)" ON)
option(HVDA_BUILD_UI "Build the JUCE editor-UI library and its headless tests (JUCE is built when this or HVDA_BUILD_PLUGIN is ON)" ON)
option(HVDA_BUILD_SPIKE "Build the tools/spike executables" OFF)
set(HVDA_SANITIZE "none" CACHE STRING "Sanitizer config: none, asan (ASan+UBSan) or tsan")
set_property(CACHE HVDA_SANITIZE PROPERTY STRINGS none asan tsan)
if(NOT HVDA_SANITIZE MATCHES "^(none|asan|tsan)$")
  message(FATAL_ERROR "HVDA_SANITIZE must be none, asan or tsan (got '${HVDA_SANITIZE}')")
endif()
if(NOT HVDA_SANITIZE STREQUAL "none" AND CMAKE_OSX_ARCHITECTURES MATCHES ";")
  message(FATAL_ERROR "HVDA_SANITIZE=${HVDA_SANITIZE} requires a single-arch build: pass -DCMAKE_OSX_ARCHITECTURES=<native arch>")
endif()

# Sanitizer flags apply to every target in the tree.
if(HVDA_SANITIZE STREQUAL "asan")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
elseif(HVDA_SANITIZE STREQUAL "tsan")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

# JUCE is a git submodule: a configure without it (not checked out) still works, minus the UI and the plugins.
if((HVDA_BUILD_UI OR HVDA_BUILD_PLUGIN) AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JUCE/CMakeLists.txt")
  message(STATUS "JUCE/CMakeLists.txt not found (git submodule update --init JUCE): building without the editor UI and plugins")
  set(HVDA_BUILD_UI OFF)
  set(HVDA_BUILD_PLUGIN OFF)
endif()

include(cmake/Dependencies.cmake)

enable_testing()
add_subdirectory(dsp)
# Before tests/: hvda_spike_lib is always built (its test runs in every config); the CLI executables stay behind HVDA_BUILD_SPIKE.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/spike/CMakeLists.txt")
  add_subdirectory(tools/spike)
endif()
# Framework-free plugin core (no JUCE): always built, so tests/plugin runs in every config incl. sanitizers.
add_subdirectory(plugin/core)
# JUCE once, before tests/ (the UI tests link hvda_ui). Sanitizer configs build the UI library too.
if((HVDA_BUILD_PLUGIN OR HVDA_BUILD_UI) AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/plugin/editor/ui/CMakeLists.txt")
  add_subdirectory(JUCE)
  add_subdirectory(plugin/editor/ui)
  add_subdirectory(plugin/logic/ui) # HVDA Editor for Logic's workspace backend (capture engine)
endif()
add_subdirectory(tests)

if(HVDA_BUILD_PLUGIN AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/plugin/CMakeLists.txt")
  add_subdirectory(plugin)
  add_subdirectory(tools/auhost) # out-of-process AU check for HVDA Editor for Logic (scripts/validate.sh)
endif()

