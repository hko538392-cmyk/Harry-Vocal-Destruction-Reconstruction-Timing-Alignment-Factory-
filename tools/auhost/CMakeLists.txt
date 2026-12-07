# hvda_auhost: a tiny AU host that loads HVDA Editor for Logic OUT OF PROCESS (as native Logic does) and
# checks pass-through, capture-file writing and references-only state (scripts/validate.sh runs it).
add_executable(hvda_auhost auhost.cpp)
target_compile_options(hvda_auhost PRIVATE -fblocks)
target_link_libraries(hvda_auhost PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
