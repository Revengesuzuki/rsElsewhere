# include(path/to/rselsewhere.cmake)
# rselsewhere_test(my_tests)            C library functions only
# rselsewhere_test(my_tests STREAMS)    std::cout, std::stringstream and friends too
set(_RSELSEWHERE_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(rselsewhere_test target)
  cmake_parse_arguments(ARG "STREAMS" "" "" ${ARGN})
  set(source "${CMAKE_CURRENT_BINARY_DIR}/rselsewhere_${target}.cpp")
  file(WRITE "${source}.in" "#include \"${_RSELSEWHERE_DIR}/rselsewhere.hpp\"\n")
  configure_file("${source}.in" "${source}" COPYONLY)
  target_sources(${target} PRIVATE "${source}")
  target_compile_features(${target} PRIVATE cxx_std_17)
  if(ARG_STREAMS)
    set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_DEFINITIONS RSELSEWHERE_STREAMS)
  endif()
endfunction()
