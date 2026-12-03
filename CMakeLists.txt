cmake_minimum_required(VERSION 3.15)
# version comes from core/ffx.h
file(STRINGS core/ffx.h FFX_VERSION_LINES REGEX "^#define FFX_VERSION_(MAJOR|MINOR|PATCH) ")
foreach(part MAJOR MINOR PATCH)
  string(REGEX MATCH "FFX_VERSION_${part} ([0-9]+)" _m "${FFX_VERSION_LINES}")
  set(FFX_VERSION_${part} ${CMAKE_MATCH_1})
endforeach()
project(FloatFlux VERSION ${FFX_VERSION_MAJOR}.${FFX_VERSION_MINOR}.${FFX_VERSION_PATCH} LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
# static C runtime on Windows: ffx.exe and floatflux.dll run without the VC++ redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(FFX_SOURCES
  core/ffx_codec.c
  core/ffx_codec_avx2.c
  core/ffx_format.c
  core/ffx_md5.c
  core/ffx_tags.c
  core/ffx_file.c)

if(MSVC AND (CMAKE_GENERATOR_PLATFORM MATCHES "^(x64|Win32)$" OR (NOT CMAKE_GENERATOR_PLATFORM AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86")))
  set_source_files_properties(core/ffx_codec_avx2.c PROPERTIES COMPILE_OPTIONS /arch:AVX2)
endif()

function(ffx_lib_options target)
  target_include_directories(${target} PUBLIC core)
  if(MSVC)
    target_compile_options(${target} PRIVATE /O2 /W3)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -O3 -Wall -Wextra)
  endif()
endfunction()

# static library (used by ffx)
add_library(floatflux_static STATIC ${FFX_SOURCES})
ffx_lib_options(floatflux_static)

# shared library: floatflux.dll + floatflux.lib / libfloatflux.so / libfloatflux.dylib
add_library(floatflux SHARED ${FFX_SOURCES})
ffx_lib_options(floatflux)
target_compile_definitions(floatflux PRIVATE FFX_BUILDING PUBLIC FFX_SHARED)
set_target_properties(floatflux PROPERTIES C_VISIBILITY_PRESET hidden
  VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})

add_executable(ffx cli/ffx_cli.c)
target_link_libraries(ffx PRIVATE floatflux_static)
if(MSVC)
  target_compile_definitions(ffx PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(ffx PRIVATE Threads::Threads m)
  target_compile_options(ffx PRIVATE -O2 -Wall -Wextra)
endif()

# test programs
add_executable(seek_test tests/seek_test.c)
target_link_libraries(seek_test PRIVATE floatflux_static)
add_executable(api_test tests/api_test.c)
target_link_libraries(api_test PRIVATE floatflux_static)
if(MSVC)
  target_compile_definitions(seek_test PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_compile_definitions(api_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(NOT MSVC)
  target_link_libraries(api_test PRIVATE m)
endif()

install(TARGETS ffx floatflux RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(FILES core/ffx.h DESTINATION include)

enable_testing()
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME roundtrip COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.py $<TARGET_FILE:ffx> ${CMAKE_CURRENT_BINARY_DIR}/test_work $<TARGET_FILE:seek_test> $<TARGET_FILE:api_test>)
endif()
