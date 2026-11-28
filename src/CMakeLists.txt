add_library(titan STATIC
  orderbook/reference_book.cpp
)
target_link_libraries(titan PUBLIC titan_options Threads::Threads)
