add_executable(titan_bench
  main.cpp harness.cpp bench_engine.cpp bench_index.cpp bench_itch.cpp bench_queue.cpp
  bench_journal.cpp bench_gateway.cpp ${PROJECT_SOURCE_DIR}/tests/alloc_hook.cpp)
target_include_directories(titan_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(titan_bench PRIVATE titan)
string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type)
set(native "")
if(TITAN_NATIVE)
  set(native " native-tuned")
endif()
target_compile_definitions(titan_bench PRIVATE
  TITAN_CXX_FLAGS="${CMAKE_CXX_FLAGS_${build_type}} -std=c++20${native}")
