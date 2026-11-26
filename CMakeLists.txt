cmake_minimum_required(VERSION 3.20)
project(vqa VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra)
add_compile_definitions(__STDC_CONSTANT_MACROS)  # required by FFmpeg headers in C++

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavfilter libavutil libswresample)
find_program(FFMPEG_EXE ffmpeg REQUIRED)

add_executable(vqa src/main.cpp)
target_link_libraries(vqa PRIVATE PkgConfig::FFMPEG)
target_compile_definitions(vqa PRIVATE VQA_VERSION="${PROJECT_VERSION}")

enable_testing()
