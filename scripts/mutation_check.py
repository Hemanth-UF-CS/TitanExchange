#!/usr/bin/env python3
"""Break the code on purpose and check that the tests notice.

Each mutant is applied to a copy of the tree, built, and run against the listed tests. A mutant
that survives means a hole in the suite. Takes a few minutes; not part of CI.
"""
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
FLAT_H = "include/titan/orderbook/flat_book.hpp"
FLAT_C = "src/orderbook/flat_book.cpp"
LADDER_H = "include/titan/orderbook/price_ladder.hpp"
LADDER_C = "src/orderbook/price_ladder.cpp"
INDEX = "include/titan/orderbook/order_index.hpp"
BITMAP = "include/titan/orderbook/level_bitmap.hpp"
ENGINE = "include/titan/matching/engine.hpp"
RISK = "include/titan/risk/risk.hpp"

BOOK = ["test_structures", "test_book", "test_engine", "test_differential"]

MUTANTS = [
    (FLAT_C, "level.tail = slot;", "if (level.orders != 2) level.tail = slot;", BOOK),
    (FLAT_C, "level.tail = n.prev;", "", BOOK),
    (FLAT_C, "level.qty -= n.qty;", "", BOOK),
    (FLAT_C, "if (n.client == in.client) {", "if (false) {", BOOK),
    (FLAT_C, "if (in.stp != StpPolicy::CancelOldest) return false;", "return false;", BOOK),
    (FLAT_H, "level->qty -= traded;", "", BOOK),
    (FLAT_H, "st_->index.erase(n.id);", "", BOOK),
    (FLAT_H, "&& st_->pool[s].symbol == symbol_ ?", "?", BOOK),
    (FLAT_H, "if (in.stp != StpPolicy::CancelNewest) {", "{", BOOK),
    (LADDER_H, "if (i == best_) best_ = bits_.below(u);", "", BOOK),
    (LADDER_H, "return i * t == u ?", "return true ?", BOOK),
    (LADDER_H, "std::max(key, sparse_.back().key)", "key", BOOK),
    (LADDER_C, "touch_dense(i) = s.level;", "touch_dense(i);", BOOK),
    (LADDER_C, "return r < 0 ? v - r - step : v - r;", "return v - r + 1;", BOOK),
    (INDEX, "&& displacement(next) != 0) {", ") {", BOOK),
    (INDEX, "theirs < dist)", "false)", BOOK),
    (INDEX, "theirs < dist)", "theirs <= dist)", BOOK),
    (BITMAP, "if (l1_[i >> 12] != 0) return;", "", BOOK),
    (ENGINE, "c.price == found.price && c.qty <= found.qty", "c.price == found.price", BOOK),
    (ENGINE, "if (gone) --eng.open_orders_;", "", BOOK),
    (ENGINE, "ins.reference = f.price;", "", BOOK),
    (ENGINE, "if (found.client != c.client) return out.reject(Reason::NotOwner);", "", BOOK),
    (RISK, "if (gone) --state_[raw(c)].open_orders;", "", BOOK),
    (RISK, "e.open[raw(side)] -= qty;\n        e.net", "e.net", BOOK),
]


def run(cmd, cwd):
    return subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main() -> int:
    survivors = []
    with tempfile.TemporaryDirectory() as tmp:
        tree = pathlib.Path(tmp) / "tree"
        shutil.copytree(ROOT, tree, ignore=shutil.ignore_patterns("build*", ".git", "data"))
        run(["cmake", "-S", ".", "-B", "b", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Debug",
             "-DTITAN_WERROR=OFF", "-DTITAN_BUILD_BENCHMARKS=OFF", "-DTITAN_BUILD_TOOLS=OFF"], tree)
        for path, old, new, tests in MUTANTS:
            f = tree / path
            original = f.read_text()
            if old not in original:
                sys.exit(f"stale mutant, text not found in {path}: {old!r}")
            f.write_text(original.replace(old, new, 1))
            label = f"{path}: {old.strip().splitlines()[0][:60]}"
            build = run(["cmake", "--build", "b", "-j", "4", "--target", *tests], tree)
            if build.returncode != 0:
                verdict = "killed (does not compile)"
            else:
                killer = None
                for t in tests:
                    try:
                        r = subprocess.run([f"b/tests/{t}"], cwd=tree, timeout=120,
                                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                        if r.returncode != 0:
                            killer = t
                            break
                    except subprocess.TimeoutExpired:
                        killer = f"{t} (hang)"
                        break
                verdict = f"killed by {killer}" if killer else "SURVIVED"
                if not killer:
                    survivors.append(label)
            print(f"{verdict:32} {label}", flush=True)
            f.write_text(original)
    print(f"{len(MUTANTS) - len(survivors)}/{len(MUTANTS)} killed")
    return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())
