#!/usr/bin/env python3
"""Replay a coworkos fused_stream log through the C pipeline (host_pipeline).

For every paired frame in the Rust firmware's RTT log, feed the grids and the
logged logits to build/host_pipeline and check, frame by frame:

  encode     C input vector vs coworkos tools/encode.py (the training-time
             encoding, which coworkos's parity check ties to the Rust one)
  softmax    C probabilities vs the probabilities Rust logged
  class      C argmax vs the class Rust logged
  reports    C state changes and heartbeats vs Rust's "state frame" lines

    python3 tests/replay_rust_log.py path/to/fused_stream.log[.gz]

tests/fixtures/fused_stream_2026-12-31_boot.log.gz is a 16-minute log from
boot (4,783 frames, 6 state changes), recorded from coworkos's fused_stream
on 2026-12-31; it needs numpy (coworkos ml/.venv has it).

The model is the one piece not exercised: ST's runtime only runs on the M33,
so the logged logits stand in for it. Exit status 0 only if everything matches.
"""
import gzip
import os
import re
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOL = os.path.join(REPO, "build", "host_pipeline")
COWORKOS_TOOLS = os.path.join(REPO, "..", "coworkos", "tools")
sys.path.insert(0, COWORKOS_TOOLS)
from encode import encode  # noqa: E402  (coworkos tools/encode.py)

CLASSES = ["empty", "seated", "present"]
GRID_START = re.compile(r"--- frame (\d+) --- (tof t (\d+) ms|status|thermal)")
ROW = re.compile(r"^\[INFO \]\s+((?:-?\d+\s+){7}-?\d+)\s+\|")
INFER = re.compile(
    r"infer frame (\d+): (\w+) \S+ \| p (\S+) (\S+) (\S+) \| logits (\S+) (\S+) (\S+)"
)
STATE = re.compile(r"state frame (\d+): (\w+)( \(changed\))?")


def parse(path):
    frames = {}
    state = {}
    cur = None
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", errors="replace") as f:
        for line in f:
            m = GRID_START.search(line)
            if m:
                n = int(m.group(1))
                kind = m.group(2).split()[0]
                fr = frames.setdefault(n, {})
                if kind == "tof":
                    fr["t_ms"] = int(m.group(3))
                fr[kind] = []
                cur = fr[kind]
                continue
            m = ROW.match(line)
            if m and cur is not None and len(cur) < 64:
                cur.extend(int(v) for v in m.group(1).split())
                continue
            m = INFER.search(line)
            if m:
                fr = frames.setdefault(int(m.group(1)), {})
                fr["cls"] = CLASSES.index(m.group(2))
                fr["p"] = [float(m.group(i)) for i in (3, 4, 5)]
                fr["logits"] = [m.group(i) for i in (6, 7, 8)]
                cur = None
                continue
            m = STATE.search(line)
            if m:
                state[int(m.group(1))] = m.group(2) + ("*" if m.group(3) else "")
    complete = [
        (n, fr)
        for n, fr in sorted(frames.items())
        if all(len(fr.get(k, [])) == 64 for k in ("tof", "status", "thermal"))
        and "logits" in fr
    ]
    return complete, state


def main(path):
    if not os.path.exists(TOOL):
        sys.exit(f"build the host tool first (see tests/host_pipeline.c): {TOOL}")
    frames, rust_state = parse(path)
    if not frames:
        sys.exit("no complete frames in the log")

    # The C side numbers frames as it receives them; the log may start
    # mid-stream, so check only that it is contiguous.
    nums = [n for n, _ in frames]
    gaps = sum(1 for a, b in zip(nums, nums[1:]) if b != a + 1)

    lines = []
    for n, fr in frames:
        vals = [n, fr["t_ms"]] + fr["tof"] + fr["status"] + fr["thermal"]
        lines.append(" ".join(map(str, vals)) + " " + " ".join(fr["logits"]))
    out = subprocess.run(
        [TOOL], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True
    ).stdout.splitlines()
    assert len(out) == len(frames), (len(out), len(frames))

    d = np.array([fr["tof"] for _, fr in frames])
    s = np.array([fr["status"] for _, fr in frames])
    h = np.array([fr["thermal"] for _, fr in frames])
    x_py = encode(d, s, h).reshape(len(frames), -1)

    # A log attached to a running board starts mid-stream: the Rust debouncer
    # has history the C one never saw, and the heartbeat phase is unknown.
    # Both reset at a real state change, so compare reports from the first
    # one on. A log from boot (frame 1) is compared from the start.
    sync = frames[0][0]
    if sync != 1:
        later = [n for n, v in sorted(rust_state.items()) if v.endswith("*")]
        sync = later[0] if later else None

    enc_err = p_err = 0.0
    cls_bad = rep_bad = 0
    c_reports = 0
    first_bad = []
    for i, ((n, fr), row) in enumerate(zip(frames, out)):
        f = row.split()
        assert int(f[0]) == n
        x_c = np.array(f[1:193], dtype=np.float32)
        p_c = np.array(f[193:196], dtype=np.float64)
        cls_c = int(f[196])
        report = f[198]
        enc_err = max(enc_err, float(np.abs(x_c - x_py[i]).max()))
        p_err = max(p_err, float(np.abs(p_c - np.array(fr["p"])).max()))
        if cls_c != fr["cls"]:
            cls_bad += 1
        if sync is None or n < sync:
            continue
        want = rust_state.get(n, "-")
        if report != "-":
            c_reports += 1
        if n == sync and frames[0][0] != 1 and report.rstrip("*") == want.rstrip("*"):
            continue  # the C side's first report is "changed" from nothing
        if report != want:
            rep_bad += 1
            if len(first_bad) < 5:
                first_bad.append(f"frame {n}: C {report}, Rust {want}")

    changes = sum(1 for v in rust_state.values() if v.endswith("*"))
    print(f"{len(frames)} frames ({frames[0][0]}..{frames[-1][0]}, {gaps} gaps), "
          f"{c_reports} reports, {changes} state changes in the Rust log")
    print(f"  encode   max |C - tools/encode.py| = {enc_err:.3g}")
    print(f"  softmax  max |C - Rust logged p|   = {p_err:.3g}")
    print(f"  class    mismatches {cls_bad}")
    if sync is None:
        print("  reports  not checked: mid-stream log with no state change")
    else:
        print(f"  reports  mismatches {rep_bad} (compared from frame {sync})")
    for b in first_bad:
        print("   ", b)
    example = next((r.split(" ", 199)[199] for r in out if r.split()[198] != "-"), None)
    if example:
        print(f"  line     {example}")

    ok = enc_err < 1e-6 and p_err < 1e-6 and cls_bad == 0 and rep_bad == 0 and gaps == 0
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1]))
