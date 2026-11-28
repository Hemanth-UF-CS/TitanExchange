# Changelog

## 0.1.0

- Matching engine with price-time priority, IOC/FOK/market, replace, self-trade prevention, pre-trade
  risk, multiple instruments.
- Reference (`std::map`) and flat (pooled, indexed) order books with differential tests.
- NASDAQ ITCH 5.0 decoder, book reconstruction, synthetic generator, independent Python cross-check.
- SPSC ring buffer, TCP order entry, UDP market data with retransmit and snapshot recovery.
- Command journal, snapshots, crash recovery with four durability levels.
- Benchmark harness with open-loop gateway load and interleaved A/B comparison.
