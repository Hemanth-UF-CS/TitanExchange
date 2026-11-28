foreach(tool itch_gen itch_replay titan_server journal_replay)
  add_executable(${tool} ${tool}.cpp)
  target_link_libraries(${tool} PRIVATE titan)
endforeach()
