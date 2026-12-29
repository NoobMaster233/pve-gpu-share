#!/usr/bin/env python3
"""Validate complete runs before computing throughput. Only use on verify.cmd logs."""
import json
import re
import sys
from pathlib import Path

CASES = {"h264": (96,"1280x720"), "hevc": (96,"1280x720"),
         "avcb": (72,"1920x1080"), "hevcb": (72,"1920x1088"), "uhd": (24,"3840x2160")}

def seconds(t):
    h, m, s = t.strip().replace(",", ".").split(":")
    return int(h)*3600 + int(m)*60 + float(s)

def speed(log):
    stats = {}
    for title, (frames, dims) in CASES.items():
        codec = "H.264" if title in ("h264", "avcb") else "HEVC"
        section = re.search(rf"(?ms)^BEGIN {title} ([^\n]+)\n(.*?)^END {title} ([^\n]+)", log)
        if not section:
            raise ValueError("Missing timing for " + title)
        start, runs, end = section.groups()
        elapsed = round((seconds(end)-seconds(start))%86400, 2)
        if (not elapsed or runs.count(f"SourceReader decoder: N6000 VA-API {codec} Decoder") != 3
                or runs.count(f"SourceReader {dims} frames={frames} nonmonotonic=0 ") != 3):
            raise ValueError("Missing decoder or incorrect frame count / timestamp for " + title)
        stats[title] = dict(frames=frames*3, seconds=elapsed, fps=round(frames*3/elapsed,2))
    return stats

if __name__ == "__main__":
    for path in sys.argv[1:]:
        print(json.dumps(speed(Path(path).read_text(encoding="ascii",errors="ignore")),indent=2))
