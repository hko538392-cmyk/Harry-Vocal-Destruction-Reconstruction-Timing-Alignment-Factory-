# Third-party dependencies. Everything is built from source; no prebuilt binaries.
#   JUCE                    git submodule  ./JUCE                      (8.0.17-security)
#   ARA SDK                 git submodule  third_party/ARA_SDK         (releases/2.2.0, recursive)
#   pluginval               git submodule  third_party/pluginval       (v1.0.4, source only)
#   dr_wav                  vendored       third_party/dr_libs
#   signalsmith-stretch     vendored       third_party/signalsmith-stretch (+ signalsmith-linear)
#   Catch2 v3               FetchContent
include(FetchContent)

set(HVDA_THIRD_PARTY "${CMAKE_CURRENT_LIST_DIR}/../third_party")

# Header-only: dr_wav (test/tooling use only, never linked into the audio path).
add_library(hvda_dr_wav INTERFACE)
target_include_directories(hvda_dr_wav SYSTEM INTERFACE "${HVDA_THIRD_PARTY}/dr_libs")

# Header-only: signalsmith-stretch and the signalsmith-linear FFT it needs.
add_library(hvda_signalsmith INTERFACE)
target_include_directories(hvda_signalsmith SYSTEM INTERFACE
  "${HVDA_THIRD_PARTY}/signalsmith-stretch/include"
  "${HVDA_THIRD_PARTY}/signalsmith-linear/include")

# Catch2 v3 (tests only).
set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.7.1
  GIT_SHALLOW ON)
FetchContent_MakeAvailable(Catch2)
