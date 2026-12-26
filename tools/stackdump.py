#!/usr/bin/env python3
"""Summarise the stack dumps in a Papyrus.0.log: what the suspended stacks wait for.

A script object runs one call at a time; other calls to it wait. A dump with hundreds of
stacks waiting for the same object names the script behind the jam.

Usage: python3 tools/stackdump.py Papyrus.0.log [more.log ...]
"""
import collections
import re
import sys

FRAME = re.compile(r"\s+\[(.*?)\]\.([\w:]+)\.([\w:]+)\(\) - (.*)")


def stacks(lines):
    cur = None
    for line in lines:
        body = re.sub(r"^\[[^\]]*M\] ", "", line)
        if body.startswith("Dumping stack "):
            if cur:
                yield cur
            cur = {"state": "", "frames": [], "requested": None}
        elif cur is not None:
            if m := re.search(r"State: (.*?) \(", body):
                cur["state"] = m[1]
            elif m := FRAME.match(body):
                frame = (m[1].strip(), f"{m[2]}.{m[3]}")
                if "requested call" in m[4]:
                    cur["requested"] = frame
                else:
                    cur["frames"].append(frame)
    if cur:
        yield cur


def summarise(path):
    with open(path, "rb") as f:
        lines = f.read().decode("latin-1").splitlines()
    starts = [i for i, l in enumerate(lines) if "dumping stacks" in l]
    print(f"{path}: {len(starts)} stack dump(s)")
    for n, i in enumerate(starts):
        found = list(stacks(lines[i : starts[n + 1] if n + 1 < len(starts) else len(lines)]))
        states = collections.Counter(s["state"] for s in found)
        busy, unknown = collections.Counter(), collections.Counter()
        for s in found:
            frames = s["frames"]
            if s["state"].endswith("stack for call"):
                if s["requested"]:
                    busy[s["requested"]] += 1
                elif frames:  # the game doesn't log the target of a call made by a running script
                    unknown[frames[0][1]] += 1
            elif s["state"].endswith("stack for return") and len(frames) > 1:
                busy[frames[1]] += 1
        print(f"\n{lines[i][1:24]}: {len(found)} stacks; " + ", ".join(f"{c} {s.lower()}" for s, c in states.most_common()))
        for (obj, fn), c in busy.most_common(8):
            print(f"  {c:5} wait for {obj}: {fn}")
        for fn, c in unknown.most_common(5):
            print(f"  {c:5} wait to make a call from {fn} (target not logged)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for p in sys.argv[1:]:
        summarise(p)
