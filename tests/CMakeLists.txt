# Copyright (C) 2026 Revengesuzuki
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms: see NOTICE

add_executable(unit unit.cpp)
target_link_libraries(unit PRIVATE rse)
add_test(NAME unit COMMAND unit)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
foreach(case usage stable check jobs threads python javascript java cpp csharp kotlin go rust php ruby
             swift dart scala r elixir lua perl
             dates dates-python dates-javascript dates-java dates-cpp dates-csharp dates-kotlin dates-go
             dates-rust dates-php dates-ruby dates-swift dates-dart dates-scala dates-r dates-elixir
             dates-lua dates-perl places places-python places-javascript)
  add_test(NAME ${case}
           COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/end_to_end.py $<TARGET_FILE:rselsewhere> ${case})
  set_tests_properties(${case} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endforeach()

# The network is only used here, so a slow package server cannot stop the tests.
add_test(NAME fetch-scala
         COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/end_to_end.py $<TARGET_FILE:rselsewhere> fetch-scala)
set_tests_properties(fetch-scala PROPERTIES FIXTURES_SETUP scala-packages TIMEOUT 1200)
set_tests_properties(scala dates-scala PROPERTIES FIXTURES_REQUIRED scala-packages)
