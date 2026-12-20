cmake_minimum_required(VERSION 3.24)
project(echo_win32 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/permissive-> $<$<COMPILE_LANGUAGE:CXX>:/EHsc> $<$<COMPILE_LANGUAGE:CXX>:/GR-> $<$<COMPILE_LANGUAGE:CXX>:/W3>)
add_compile_options($<$<CONFIG:Release>:/O2> $<$<CONFIG:Debug>:/Od>)

set(THIRD_PARTY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_library(third_party STATIC
  ${THIRD_PARTY_DIR}/yyjson/yyjson.c
  ${THIRD_PARTY_DIR}/utf8proc/utf8proc.c)
target_include_directories(third_party PUBLIC ${THIRD_PARTY_DIR}/yyjson ${THIRD_PARTY_DIR}/utf8proc)
target_compile_definitions(third_party PUBLIC UTF8PROC_STATIC)
if(MSVC)
  target_compile_options(third_party PRIVATE /W0)
endif()

add_library(echo_core STATIC
  src/core/util.cpp
  src/core/config.cpp
  src/core/prompt.cpp
  src/core/protocol.cpp
  src/core/storage.cpp
  src/core/session.cpp
  src/core/meter.cpp)
target_include_directories(echo_core PUBLIC src)
target_link_libraries(echo_core PUBLIC third_party bcrypt)

add_library(echo_platform STATIC
  src/platform/platform.cpp)
target_include_directories(echo_platform PUBLIC src)
target_link_libraries(echo_platform PUBLIC echo_core winhttp ole32 oleaut32 uuid shell32 shlwapi advapi32 user32 gdi32 winmm)

add_library(echo_ui STATIC
  src/ui/ui.cpp)
target_include_directories(echo_ui PUBLIC src)
target_link_libraries(echo_ui PUBLIC echo_platform d2d1 dwrite windowscodecs dwmapi uxtheme comctl32 gdiplus)

add_executable(echo-win32 WIN32 src/app/main.cpp)
target_link_libraries(echo-win32 PRIVATE echo_ui echo_platform echo_core)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/echo.rc)
  target_sources(echo-win32 PRIVATE packaging/echo.rc)
endif()
target_sources(echo-win32 PRIVATE packaging/echo.manifest)

add_executable(echo-win32-cli src/cli/main.cpp)
target_link_libraries(echo-win32-cli PRIVATE echo_platform echo_core)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/echo.rc)
  target_sources(echo-win32-cli PRIVATE packaging/echo.rc)
endif()
target_sources(echo-win32-cli PRIVATE packaging/echo.manifest)

enable_testing()
add_executable(echo_win32_tests tests/test_main.cpp)
target_include_directories(echo_win32_tests PRIVATE ${THIRD_PARTY_DIR}/doctest tests)
target_link_libraries(echo_win32_tests PRIVATE echo_core echo_platform)
add_test(NAME echo_win32_tests COMMAND echo_win32_tests)