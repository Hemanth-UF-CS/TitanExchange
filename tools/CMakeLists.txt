foreach(tool itch_gen itch_replay)
  add_executable(${tool} ${tool}.cpp)
  target_link_libraries(${tool} PRIVATE titan)
endforeach()
