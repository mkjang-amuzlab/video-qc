cmake_minimum_required(VERSION 3.20)
project(vqa VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra)
add_compile_definitions(__STDC_CONSTANT_MACROS)  # required by FFmpeg headers in C++

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavfilter libavutil libswresample)
find_program(FFMPEG_EXE ffmpeg REQUIRED)

add_library(vqa_core STATIC src/tmpl.cpp src/rules.cpp)
target_include_directories(vqa_core PUBLIC src)
target_link_libraries(vqa_core PUBLIC PkgConfig::FFMPEG)

add_executable(vqa src/main.cpp)
target_link_libraries(vqa PRIVATE vqa_core)
target_compile_definitions(vqa PRIVATE VQA_VERSION="${PROJECT_VERSION}")

enable_testing()
add_executable(test_rules tests/test_rules.cpp)
target_link_libraries(test_rules PRIVATE vqa_core)
add_test(NAME rules COMMAND test_rules)
