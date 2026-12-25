add_executable(maybi-scene-live main.cpp)
target_include_directories(maybi-scene-live PRIVATE "${CMAKE_SOURCE_DIR}/src/Core")
target_link_libraries(maybi-scene-live PRIVATE owe-core owe-scene rstd.cppstd rstd.log wpe-cli11 shell32 user32)
target_link_directories(maybi-scene-live PRIVATE "${WPE_FFMPEG_ROOT}/lib")
