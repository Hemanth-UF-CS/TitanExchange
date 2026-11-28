# Contributing

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
cmake --preset asan  && cmake --build --preset asan  && ctest --preset asan
cmake --preset tsan  && cmake --build --preset tsan  && ctest --preset tsan
```

Before opening a pull request:

- Format with clang-format 20 (`.clang-format`).
- A change to matching semantics must be made in both books, and the pinned digests in
  `tests/test_differential.cpp` will need updating. Say why in the commit message.
- A performance change needs `scripts/ab_bench.py` output for before and after, including the benchmarks
  that got worse.
- New binary formats get a fuzz target and truncation tests. Changing an existing format bumps its
  version constant.
- Seeds go in the test. `TITAN_SEED=n TITAN_OPS=m build/debug/tests/test_differential` reruns one case.
- No market data in the repository.

`scripts/mutation_check.py` takes a few minutes and is worth running after touching the book, the index
or the engine.
