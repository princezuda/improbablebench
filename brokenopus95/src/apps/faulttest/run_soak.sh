#!/bin/sh
# Accelerated long soak: STRESS plus fault injection, booted headless with a
# wall-clock timeout, resource counts logged once a minute by the kernel's
# soak monitor (SOAK.CFG). The trend of those lines is what matters.
#
#   apps/faulttest/run_soak.sh [seconds] [fault-rounds]
#
# Defaults: 7200 s (2 h) and 400 fault rounds. The log is build/soak.log;
# tools/soak_report.py summarises the per-minute counters.
cd "$(dirname "$0")/../.."
SECS=${1:-7200}
ROUNDS=${2:-400}
STRESS_SECS=$((SECS + 120))
mkdir -p build/testall
make -s image TESTCFG="STRESS.CFG=$STRESS_SECS FAULTTEST.CFG=$ROUNDS SOAK.CFG=1" >/dev/null 2>&1 \
    || { echo "build failed"; exit 1; }
echo "soak: running $SECS s (STRESS $STRESS_SECS s, $ROUNDS fault rounds); log build/soak.log"
SERIAL=file:build/soak.log MEM=${MEM:-256} timeout $((SECS + 60)) tools/run.sh -display none >/dev/null 2>&1
echo "soak: done"
grep -a "SOAK min\|STRESS DONE\|FAULTTEST DONE\|KERNEL PANIC\|stress: FAIL\|faulttest: FAIL" build/soak.log | tail -40
