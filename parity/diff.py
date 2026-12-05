#!/usr/bin/env python3
"""diff.py results/A.json results/B.json : every observable difference, grouped by key."""
import json
import sys


def flat(o, p="", out=None):
    out = {} if out is None else out
    if isinstance(o, dict):
        for k, v in o.items():
            flat(v, f"{p}.{k}" if p else k, out)
    else:
        out[p] = o
    return out


def show(v, n=300):
    s = json.dumps(v, ensure_ascii=False)
    return s if len(s) <= n else s[:n] + "…"


def main():
    a, b = (json.load(open(f)) for f in sys.argv[1:3])
    na, nb = sys.argv[1].split("/")[-1][:-5], sys.argv[2].split("/")[-1][:-5]
    A, B = flat(a), flat(b)
    diffs = [k for k in sorted(set(A) | set(B)) if A.get(k) != B.get(k)]
    for k in diffs:
        va, vb = A.get(k), B.get(k)
        if isinstance(va, list) and isinstance(vb, list):
            sa, sb = {json.dumps(x) for x in va}, {json.dumps(x) for x in vb}
            if sa == sb:
                print(f"\n## {k}  (same items, different order)")
                print(f"  {na}: {show(va)}\n  {nb}: {show(vb)}")
                continue
            print(f"\n## {k}")
            for x in sorted(sa - sb):
                print(f"  only {na}: {x[:200]}")
            for x in sorted(sb - sa):
                print(f"  only {nb}: {x[:200]}")
        else:
            print(f"\n## {k}\n  {na}: {show(va)}\n  {nb}: {show(vb)}")
    print(f"\n{len(diffs)} differing keys of {len(set(A) | set(B))}")


if __name__ == "__main__":
    main()
