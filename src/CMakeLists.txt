add_library(titan STATIC
  orderbook/reference_book.cpp
  orderbook/price_ladder.cpp
  orderbook/flat_book.cpp
  risk/risk.cpp
  sim/workload.cpp
)
target_link_libraries(titan PUBLIC titan_options Threads::Threads)
