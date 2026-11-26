cmake_minimum_required(VERSION 3.20)
project(vqa VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra)
add_compile_definitions(__STDC_CONSTANT_MACROS)  # required by FFmpeg headers in C++

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavfilter libavutil libswresample)
find_program(FFMPEG_EXE ffmpeg REQUIRED)

add_library(vqa_core STATIC src/tmpl.cpp src/rules.cpp src/analyze.cpp src/report.cpp)
target_include_directories(vqa_core PUBLIC src)
target_link_libraries(vqa_core PUBLIC PkgConfig::FFMPEG)

add_executable(vqa src/main.cpp)
target_link_libraries(vqa PRIVATE vqa_core)
target_compile_definitions(vqa PRIVATE VQA_VERSION="${PROJECT_VERSION}")

enable_testing()
add_executable(test_rules tests/test_rules.cpp)
target_link_libraries(test_rules PRIVATE vqa_core)
add_test(NAME rules COMMAND test_rules)

set(SAMPLES_DIR ${CMAKE_SOURCE_DIR}/tests/samples)
add_test(NAME make_samples COMMAND ${CMAKE_COMMAND} -DFFMPEG_EXE=${FFMPEG_EXE} -DOUT=${SAMPLES_DIR}
         -P ${CMAKE_SOURCE_DIR}/tests/make_samples.cmake)
set_tests_properties(make_samples PROPERTIES FIXTURES_SETUP samples)

add_executable(test_analyze tests/test_analyze.cpp)
target_link_libraries(test_analyze PRIVATE vqa_core)
target_compile_definitions(test_analyze PRIVATE SAMPLES_DIR="${SAMPLES_DIR}")
add_test(NAME analyze COMMAND test_analyze)
set_tests_properties(analyze PROPERTIES FIXTURES_REQUIRED samples)

add_test(NAME e2e COMMAND ${CMAKE_COMMAND} -DVQA=$<TARGET_FILE:vqa> -DS=${SAMPLES_DIR} -DTMP=${CMAKE_BINARY_DIR}
         -P ${CMAKE_SOURCE_DIR}/tests/e2e.cmake)
set_tests_properties(e2e PROPERTIES FIXTURES_REQUIRED samples)

# Track B: 102 Quick Scan / 102-D diagnosis, 300 TS container checks.
target_sources(vqa_core PRIVATE src/probe.cpp src/ts_check.cpp)
add_executable(test_container tests/test_container.cpp)
target_link_libraries(test_container PRIVATE vqa_core)
target_compile_definitions(test_container PRIVATE SAMPLES_DIR="${SAMPLES_DIR}" TMP_DIR="${CMAKE_BINARY_DIR}")
add_test(NAME container COMMAND test_container)
set_tests_properties(container PROPERTIES FIXTURES_REQUIRED samples)

# 4024 PVQ: ONNX Runtime (Dockerfile installs it under /opt/onnxruntime)
find_path(ORT_INCLUDE onnxruntime_cxx_api.h PATHS /opt/onnxruntime/include REQUIRED)
find_library(ORT_LIB onnxruntime PATHS /opt/onnxruntime/lib REQUIRED)
target_sources(vqa_core PRIVATE src/pvq.cpp)
target_include_directories(vqa_core PUBLIC ${ORT_INCLUDE})
target_link_libraries(vqa_core PUBLIC ${ORT_LIB})

add_executable(test_pvq tests/test_pvq.cpp)
target_link_libraries(test_pvq PRIVATE vqa_core)
target_compile_definitions(test_pvq PRIVATE MODEL_DIR="${CMAKE_SOURCE_DIR}/models" FFMPEG_EXE="${FFMPEG_EXE}"
                           TMP_DIR="${CMAKE_BINARY_DIR}")
add_test(NAME pvq COMMAND test_pvq)
