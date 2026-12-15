#!/usr/bin/env python3
"""Summarise a soak log (apps/faulttest/run_soak.sh).

Two series are read:
  SOAK min N         the kernel's per-minute counters (SOAK.CFG). A sample can
                     land in the middle of a FAULTTEST phase (the handle child
                     holding 16000 handles, the fork bomb's 35 processes), so
                     these are printed for the record and judged by their
                     median, not their extremes.
  round N done       FAULTTEST's own snapshot, taken at the same quiet point of
                     every round: this is the series a leak shows up in.
The first WARMUP rounds are skipped (the shared heap and the kernel's slab
caches reach their working size there). Usage: soak_report.py [build/soak.log]
"""
import re
import statistics
import sys

WARMUP = 3
path = sys.argv[1] if len(sys.argv) > 1 else "build/soak.log"
mins, rounds = [], []
pm = re.compile(r"SOAK min (\d+): free (\d+) KB, heap (\d+) KB, commit (\d+) KB \(peak (\d+)\), "
                r"procs (\d+), threads (\d+), handles (\d+), objects (\d+)")
pr = re.compile(r"round (\d+) done: free (\d+) KB, heap (\d+) KB, procs (\d+), threads (\d+), handles (\d+), "
                r"objects (\d+)")
fails = panics = 0
for line in open(path, errors="replace"):
    m = pm.search(line)
    if m:
        mins.append([int(x) for x in m.groups()])
    m = pr.search(line)
    if m:
        rounds.append([int(x) for x in m.groups()])
    if "stress: FAIL" in line or "faulttest: FAIL" in line:
        fails += 1
    if "KERNEL PANIC" in line or "DOUBLE FAULT" in line:
        panics += 1

print("per-minute samples: %d, fault rounds: %d, test failures: %d, kernel panics: %d"
      % (len(mins), len(rounds), fails, panics))
if mins:
    cols = ["free_KB", "heap_KB", "commit_KB", "procs", "threads", "handles", "objects"]
    idx = [1, 2, 3, 5, 6, 7, 8]
    print("per-minute medians (minute %d..%d): " % (mins[0][0], mins[-1][0]) +
          ", ".join("%s %d" % (c, statistics.median(r[i] for r in mins[1:] or mins)) for c, i in zip(cols, idx)))

flat = panics == 0 and fails == 0
steady = rounds[WARMUP:] if len(rounds) > WARMUP + 2 else rounds
if len(steady) >= 2:
    cols = ["free_KB", "heap_KB", "procs", "threads", "handles", "objects"]
    print("round snapshots %d..%d (after %d warm-up rounds):" % (steady[0][0], steady[-1][0], WARMUP))
    print("%-10s %9s %9s %9s %9s %9s" % ("counter", "first", "last", "delta", "min", "max"))
    half = len(steady) // 2
    for k, c in enumerate(cols, start=1):
        vals = [r[k] for r in steady]
        print("%-10s %9d %9d %+9d %9d %9d" % (c, vals[0], vals[-1], vals[-1] - vals[0], min(vals), max(vals)))
    # a leak makes the back half's typical value worse than the front half's
    def med(rows, k):
        return statistics.median(r[k] for r in rows)
    drift_free = med(steady[:half], 1) - med(steady[half:], 1)       # KB of free memory lost
    drift_heap = med(steady[half:], 2) - med(steady[:half], 2)       # KB of heap gained
    drift_obj = med(steady[half:], 6) - med(steady[:half], 6)
    drift_han = med(steady[half:], 5) - med(steady[:half], 5)
    print("drift front half -> back half (medians): free %+d KB, heap %+d KB, handles %+d, objects %+d"
          % (-drift_free, drift_heap, drift_han, drift_obj))
    if drift_free > 2048 or drift_heap > 512 or drift_obj > 8 or drift_han > 8:
        flat = False
else:
    print("not enough round snapshots to judge a trend")
    flat = False
print("TREND:", "FLAT (no leak, no failure)" if flat else "NOT FLAT - investigate")
sys.exit(0 if flat else 2)
