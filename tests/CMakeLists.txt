add_library(doctest_main STATIC main.cpp)
target_include_directories(doctest_main SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/third_party)
target_link_libraries(doctest_main PUBLIC titan_options)

function(titan_test name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE titan doctest_main)
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES TIMEOUT 300)
endfunction()

titan_test(test_book test_book.cpp)
