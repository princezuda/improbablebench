"""Check continuity in a captured Infinity serial session. This does not certify a run."""
import re
import sys

def check(lines):
    start=False
    end=False
    problems=[]
    prior=None
    count=0
    for line in lines:
        if "SOAK started" in line:
            if start:
                problems.append("multiple sessions")
            start=True
            continue
        if not start:
            continue
        if "SOAK elapsed." in line:
            end=True
            break
        if any(s in line for s in [" trap ", "interrupted", "stopped by operator", "checksum changed"]):
            problems.append(line.strip())
        if "SOAK ticks=" not in line:
            continue
        m=re.search(r"SOAK ticks=(\d+) moves=(\d+) switches=(\d+) monitor=(\d+) gap=(\d+) faults=(\d+)",line)
        if not m:
            problems.append("damaged line")
            continue
        current=tuple(map(int,m.groups()))
        if not prior and current[0]>500:
            problems.append("missing initial line")
        if prior:
            dt=current[0]-prior[0]
            if dt<=0 or dt>7000:
                problems.append("missing or reordered sample")
            if dt>=100 and any(current[j]<=prior[j] for j in (1,2,3)):
                problems.append("activity counter stopped")
        if current[5] or current[4]>100:
            problems.append("fault or main loop gap over one second")
        prior=current
        count+=1
    if not (start and end and prior and prior[0]>=25920000):
        problems.append("incomplete elapsed run")
    return count,prior,list(dict.fromkeys(problems))

if __name__=="__main__":
    if len(sys.argv)!=2:
        raise SystemExit("usage: python3 tools/serial.py CAPTURE.txt")
    with open(sys.argv[1],encoding="ascii",errors="replace") as f:
        count,last,problems=check(f)
    print("Samples", count, "last counters", last)
    if problems:
        print(*problems,sep="\n")
        raise SystemExit(1)
    print("Counters passed continuity checks. Confirm elapsed wall time and program behavior independently.")
