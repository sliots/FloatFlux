cmake_minimum_required(VERSION 3.15)
project(FloatFlux VERSION 1.0.0 LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(floatflux STATIC
  core/ffx_codec.c
  core/ffx_format.c
  core/ffx_md5.c)
target_include_directories(floatflux PUBLIC core)

if(MSVC)
  target_compile_options(floatflux PRIVATE /O2 /W3)
  target_compile_definitions(floatflux PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(floatflux PRIVATE -O3 -Wall -Wextra)
endif()

add_executable(ffx cli/ffx_cli.c)
target_link_libraries(ffx PRIVATE floatflux)
if(MSVC)
  target_compile_definitions(ffx PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(ffx PRIVATE Threads::Threads)
  target_compile_options(ffx PRIVATE -O2 -Wall -Wextra)
endif()

install(TARGETS ffx RUNTIME DESTINATION bin)

enable_testing()
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME roundtrip COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.py $<TARGET_FILE:ffx> ${CMAKE_CURRENT_BINARY_DIR}/test_work)
endif()
