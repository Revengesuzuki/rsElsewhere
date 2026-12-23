cmake_minimum_required(VERSION 3.20)
project(rselsewhere VERSION 1.1.0 LANGUAGES CXX)
set(PRERELEASE "-rc.1")  # empty for a release

if(WIN32)
  message(FATAL_ERROR "rsElsewhere runs on Linux and macOS. Windows support is on the roadmap.")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rse STATIC src/check.cpp src/copies.cpp src/countries.cpp src/json.cpp src/process.cpp src/results.cpp src/settings.cpp src/summary.cpp)
target_include_directories(rse PUBLIC src)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(rse PUBLIC Threads::Threads)
target_compile_options(rse PRIVATE -Wall -Wextra -Wpedantic)

add_executable(rselsewhere src/main.cpp)
target_link_libraries(rselsewhere PRIVATE rse)
target_compile_options(rselsewhere PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(rselsewhere PRIVATE RSE_VERSION="${PROJECT_VERSION}${PRERELEASE}")
install(TARGETS rselsewhere RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
