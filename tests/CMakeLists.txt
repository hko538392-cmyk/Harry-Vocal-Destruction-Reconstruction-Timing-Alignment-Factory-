add_executable(hvda_tests smoke_test.cpp)
target_link_libraries(hvda_tests PRIVATE hvda_dsp Catch2::Catch2WithMain)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hvda_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
include(Catch)
catch_discover_tests(hvda_tests)
