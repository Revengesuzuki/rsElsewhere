# Copyright (C) 2026 Revengesuzuki
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms: see NOTICE

cmake_minimum_required(VERSION 3.20)
project(rselsewhere VERSION 3.0.2 LANGUAGES C CXX)
set(PRERELEASE "")  # empty for a release

if(WIN32)
  message(FATAL_ERROR "rsElsewhere runs on Linux and macOS. ROADMAP.md says why there is no Windows version.")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rse STATIC src/check.cpp src/copies.cpp src/countries.cpp src/dates.cpp src/explain.cpp src/find_command.cpp src/go_clock.cpp src/js_packages.cpp src/js_script.cpp src/js_syntax.cpp src/js_zone.cpp src/json.cpp src/justfile.cpp src/known.cpp src/launchers.cpp src/logs.cpp src/mise.cpp src/nox_sessions.cpp src/pinned.cpp src/process.cpp src/python_packages.cpp src/python_script.cpp src/python_syntax.cpp src/results.cpp src/ruby_script.cpp src/ruby_syntax.cpp src/settings.cpp src/simple_tasks.cpp src/summary.cpp src/task_tools.cpp src/taskfile.cpp src/tasks.cpp src/templates.cpp)
target_include_directories(rse PUBLIC src)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(rse PUBLIC Threads::Threads)
target_compile_options(rse PRIVATE -Wall -Wextra -Wpedantic)

# The library that shows another date to the tests travels inside the program.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  add_library(rseclock MODULE src/clock.c)
  # The last three keep it free of what only glibc has, so that programs built for musl can load it.
  target_compile_options(rseclock PRIVATE -O2 -Wall -Wextra -fvisibility=hidden -ftls-model=initial-exec -fno-stack-protector
    -U_FORTIFY_SOURCE)
  target_link_libraries(rseclock PRIVATE ${CMAKE_DL_LIBS} -s)
  include(CheckCSourceCompiles)
  check_c_source_compiles("#include <stdlib.h>
    #if !defined(__GLIBC__) || !defined(__x86_64__)
    #error
    #endif
    int main(void) { return 0; }" RSE_OLD_WAIT_NAMES)
  if(RSE_OLD_WAIT_NAMES)
    target_link_options(rseclock PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/clock.map")
  endif()
  set(clock_bytes "${CMAKE_CURRENT_BINARY_DIR}/clock_bytes.inc")
  add_custom_command(OUTPUT "${clock_bytes}" DEPENDS rseclock cmake/embed.cmake
    COMMAND ${CMAKE_COMMAND} "-DIN=$<TARGET_FILE:rseclock>" "-DOUT=${clock_bytes}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake")
  target_sources(rse PRIVATE "${clock_bytes}")
  set_source_files_properties(src/dates.cpp PROPERTIES OBJECT_DEPENDS "${clock_bytes}" COMPILE_DEFINITIONS RSE_CLOCK)
  target_include_directories(rse PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif()

add_executable(rselsewhere src/main.cpp)
target_link_libraries(rselsewhere PRIVATE rse)
target_compile_options(rselsewhere PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(rselsewhere PRIVATE RSE_VERSION="${PROJECT_VERSION}${PRERELEASE}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # musl gives a thread 128 KB otherwise, and std::regex needs more than that for a long line.
  target_link_options(rselsewhere PRIVATE -Wl,-z,stack-size=8388608)
endif()
install(TARGETS rselsewhere RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
