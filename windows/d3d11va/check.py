"""Correlate one uninterrupted Windows verify.cmd run with its iHD service log."""
import json
from pathlib import Path
import re
import sys

CASES = ("tiny", "avc", "fhd", "base", "crop", "scale", "many", "long")


def verify(reference, guest, host):
    refs = [row.split() for row in reference.splitlines() if row.strip()]
    if tuple(row[0] for row in refs) != CASES:
        raise ValueError("Expected the eight samples in generation order")
    runs = re.split(r"(?m)^\*\*\* (\w+)\s*$", guest.replace("\r", ""))
    if tuple(runs[1::2]) != CASES or not guest.rstrip().endswith("DONE"):
        raise ValueError("Incomplete guest run")
    counters = re.findall(r"DXVA-AVC close (\d+)x(\d+) frames=(\d+) drm-engine-video=(\d+) ns", host)
    if len(counters) != len(refs):
        raise ValueError("Use only the host journal interval for this run")
    rows = []
    for (name, size, n, digest), log, counter in zip(refs, runs[2::2], counters):
        w, h = map(int, size.split("x"))
        surface = ((w+15)//16*16, (h+15)//16*16)
        nw, nh, frames, ticks = map(int, counter)
        if (nw, nh) != surface or frames != int(n) or frames <= 0 or ticks <= 0:
            raise ValueError(f"{name}: host counts")
        if re.findall(r"SHA256=([a-f0-9]{64})", log) != [digest]:
            raise ValueError(f"{name}: NV12 hash mismatch")
        if re.findall(r"destroy frames=(\d+)", log) != [n]:
            raise ValueError(f"{name}: missing decoder completion")
        if re.findall(r"rx (\d+) ok=1", log) != [str(nw*nh*3//2)]*frames:
            raise ValueError(f"{name}: missing texture data")
        if f"{n} frames decoded; 0 decode errors" not in log:
            raise ValueError(f"{name}: FFmpeg count or error")
        rows.append(dict(clip=name, size=size, frames=frames, sha256=digest, video_ns=ticks))
    return rows


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: check.py reference.txt avc-check.log host.log")
    data = [Path(p).read_text(encoding="utf-8", errors="replace") for p in sys.argv[1:]]
    print(json.dumps(verify(*data), indent=2))
