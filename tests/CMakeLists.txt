add_executable(unit unit.cpp)
target_link_libraries(unit PRIVATE rse)
add_test(NAME unit COMMAND unit)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
foreach(case usage jobs python javascript java cpp csharp kotlin go rust php ruby)
  add_test(NAME ${case}
           COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/end_to_end.py $<TARGET_FILE:rselsewhere> ${case})
  set_tests_properties(${case} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endforeach()
