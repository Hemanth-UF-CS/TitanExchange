add_library(titan STATIC
  orderbook/reference_book.cpp
  orderbook/price_ladder.cpp
  orderbook/flat_book.cpp
  risk/risk.cpp
  sim/workload.cpp
  marketdata/framing.cpp
  marketdata/book_builder.cpp
  marketdata/reference_builder.cpp
  marketdata/generator.cpp
)
target_link_libraries(titan PUBLIC titan_options Threads::Threads)

target_sources(titan PRIVATE
  networking/socket.cpp
  networking/protocol.cpp
  networking/md_protocol.cpp
  networking/md_feed.cpp
  networking/server.cpp
  networking/client.cpp
  $<IF:$<BOOL:${APPLE}>,networking/poller_kqueue.cpp,networking/poller_epoll.cpp>
)
target_sources(titan PRIVATE
  core/crc32c.cpp
  persistence/file.cpp
  persistence/journal.cpp
  persistence/recovery.cpp
)
