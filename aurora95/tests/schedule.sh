#!/bin/sh
set -eu
gcc -DHOST -O2 -Isrc tests/schedule.c -o build/check-schedule
build/check-schedule
