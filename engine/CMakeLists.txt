# Max Match engine: our pitch tracker (pYIN + note model), note split and shifter, as one command-line job.
# Standard C++20, no other dependencies. Third-party (header only): pocketfft (BSD-3), nlohmann/json (MIT) in third_party/.
cmake_minimum_required(VERSION 3.22)
project(MaxMatchEngine LANGUAGES CXX)
add_library(maxvocal STATIC src/vocal/Units.cpp src/vocal/WavIO.cpp src/vocal/Synth.cpp src/vocal/PYin.cpp src/vocal/Notes.cpp
            src/vocal/HarmonicNet.cpp src/vocal/MaxF0Weights.cpp src/vocal/PitchShifter.cpp src/vocal/WorldShifter.cpp src/vocal/HarmonicShifter.cpp
            src/vocal/VocalMatch.cpp src/vocal/Rebuild.cpp src/vocal/MatchCheck.cpp src/vocal/VocalRider.cpp src/vocal/VocalDouble.cpp)
target_compile_features(maxvocal PUBLIC cxx_std_20)
target_include_directories(maxvocal PUBLIC include third_party/nlohmann PRIVATE third_party/pocketfft src/vocal)
set_target_properties(maxvocal PROPERTIES POSITION_INDEPENDENT_CODE ON)
if (NOT MSVC)
    target_compile_options(maxvocal PRIVATE -Wall -Wextra)
endif()
add_executable(maxmatch_job tools/maxmatch_job/maxmatch_job.cpp)
target_link_libraries(maxmatch_job PRIVATE maxvocal)
# the hand editor's long-lived worker (one analysis, region re-renders per edit command on stdin)
add_executable(maxmatch_edit tools/maxmatch_edit/maxmatch_edit.cpp)
target_link_libraries(maxmatch_edit PRIVATE maxvocal)

# "Dinamika": the note-by-note level ride (not a compressor)
add_executable(maxmatch_dyn tools/maxmatch_dyn/maxmatch_dyn.cpp)
target_link_libraries(maxmatch_dyn PRIVATE maxvocal)

# "Double": copies of the one vocal that differ like a second take would
add_executable(maxmatch_double tools/maxmatch_double/maxmatch_double.cpp)
target_link_libraries(maxmatch_double PRIVATE maxvocal)
