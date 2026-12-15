#!/bin/sh
set -eu
python3 - <<'PY'
from tools.serial import check
def artificial():
    yield 'SOAK started'
    for t in range(0,25920001,6000):
        yield f'SOAK ticks={t} moves={t//10} switches={t*2} monitor={t//5} gap=1 faults=0'
    yield 'SOAK elapsed.'
rows=list(artificial())
assert not check(rows)[2]
assert check(rows[:-1])[2] and check(rows[1:])[2]
del rows[800]
assert check(rows)[2]
print("Serial analyzer accepted generated counters and rejected gaps and missing markers")
PY
