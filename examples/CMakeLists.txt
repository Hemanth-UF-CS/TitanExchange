foreach(example embedded_engine tcp_client)
  add_executable(${example} ${example}.cpp)
  target_link_libraries(${example} PRIVATE titan)
endforeach()
