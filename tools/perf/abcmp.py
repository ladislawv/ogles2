"""abcmp.py RESULTS_DIR [MIN_CHANGE]: the perf-1 package's results side by side, library A
against B, the best (lowest) of the rounds, in ns or us as the program prints them; the
spread is the rounds' (highest / lowest - 1, the larger of the two libraries'). With
MIN_CHANGE (per cent) only the lines that changed by as much. Lines a program printed that
are no results come first."""
import glob
import os
import re
import sys

d = sys.argv[1]
if os.path.isdir(os.path.join(d, "results")):
    d = os.path.join(d, "results")
floor = float(sys.argv[2]) if len(sys.argv) > 2 else 0.0
for prog in ("drawbench", "apibench", "texfirst", "meshfirst"):
    data, order, heads = {}, [], {}
    def add(name, lib, v):
        if name not in data:
            data[name] = {"a": [], "b": []}
            order.append(name)
        data[name][lib].append(v)
    for f in sorted(glob.glob(os.path.join(d, prog + "-[ab]-*.txt"))):
        lib = os.path.basename(f)[len(prog) + 1]
        for line in open(f, errors="replace"):
            line = line.rstrip()
            m = re.match(r"TEST \S+ (\S+)\s+(\d+) (ns|fps)", line)
            if m:
                add(m.group(1), lib, float(m.group(2)))
                continue
            m = re.match(r"API (\S+)\s+(\d+)(.*)", line)
            if m:
                add(m.group(1), lib, float(m.group(2)))
                if "GL error" in m.group(3):
                    print("%s: %s" % (os.path.basename(f), line))
                continue
            m = re.match(r"(TEX|MESH) (\S+)\s+((?:\S+\s+)?\d+) load\s+(.*)", line)
            if m:
                k = " ".join((m.group(2) + " " + m.group(3)).split())
                w = ("load " + m.group(4)).split()
                for i in range(0, len(w) - 1, 2):
                    add(k + " " + w[i], lib, float(w[i + 1]))
                continue
            if line.startswith(prog):
                heads.setdefault(lib, line)
            elif line and line != "DONE" and "gl_error" not in line and not line.startswith(("(the line", "free list")):
                print("%s: %s" % (os.path.basename(f), line))
            elif "gl_error" in line and not line.endswith("none"):
                print("%s: %s" % (os.path.basename(f), line))
    if not order:
        continue
    print("\n%s\n  A: %s\n  B: %s" % (prog, heads.get("a", "-"), heads.get("b", "-")))
    print("%-34s %10s %10s %8s %7s" % ("", "A", "B", "B/A", "spread"))
    for t in order:
        a, b = data[t]["a"], data[t]["b"]
        if not a or not b or not max(a + b):
            continue
        fps = t == "frame_mix"
        x, y = (max(a), max(b)) if fps else (min(a), min(b))
        r = y / x if x else 0.0
        if x and abs(r - 1) * 100 < floor:
            continue
        sp = max(max(v) / min(v) - 1 if min(v) else 0 for v in (a, b))
        print("%-34s %10.0f %10.0f %8.2f %6.0f%%" % (t, x, y, r, sp * 100))
