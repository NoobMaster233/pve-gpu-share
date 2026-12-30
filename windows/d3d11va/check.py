"""Correlate one uninterrupted Windows verify.cmd or extended.cmd run with its iHD service log."""
import json
from pathlib import Path
import re
import sys

CASES = ("tiny", "avc", "fhd", "base", "crop", "scale", "many", "long")


EXTENDED = ("he", "ten", "hdb", "hds", "full", "avc4", "uhd", "movie", "medium", "movie8")
MODES = ("main", "main10", "main", "main10", "main10", "avc", "main10", "main10", "main10", "main")
WIRE = {"avc": "AVC", "main": "HEVC8", "main10": "HEVC10"}


def verify(reference, guest, host, shared=False):
    refs = [row.split() for row in reference.splitlines() if row.strip()]
    names = tuple(row[0] for row in refs)
    if names not in (CASES, EXTENDED):
        raise ValueError("Expected a complete suite in generation order")
    if names == EXTENDED:
        if any(len(r) != 5 for r in refs) or tuple(r[3] for r in refs) != MODES:
            raise ValueError("Wrong profile or malformed reference")
    else:
        if any(len(r) != 4 for r in refs):
            raise ValueError("Malformed reference")
        refs = [r[:3] + ["avc", r[3]] for r in refs]
    runs = re.split(r"(?m)^\*\*\* (\w+)\s*$", guest.replace("\r", ""))
    if tuple(runs[1::2]) != names or not guest.rstrip().endswith("DONE"):
        raise ValueError("Incomplete guest run")
    counters = re.findall(r"DXVA-(AVC|HEVC8|HEVC10) close (\d+)x(\d+) frames=(\d+) drm-engine-video=(\d+) ns", host)
    if "rejected at " in host or "VA error line " in host:
        raise ValueError("Host error during run")
    if len(counters) != len(refs):
        raise ValueError("Use only the host journal interval for this run")
    if shared:
        slots = re.findall(r"DXVA transport=ivshmem slot=([0-3])\b", host)
        raw = re.findall(r"DXVA raw_tcp_bytes=(\d+) shared_bytes=(\d+)", host)
        vpp = re.findall(r"DXVA vpp_frames=(\d+)", host)
        if not (len(slots) == len(refs) == len(raw) == len(vpp)):
            raise ValueError("Incomplete IVSHMEM agreement or transport counters")
    rows = []
    for (name, size, n, mode, digest), log, counter in zip(refs, runs[2::2], counters):
        w, h = map(int, size.split("x"))
        alignment = 16 if mode == "avc" else 128
        surface = tuple((v + alignment - 1) // alignment * alignment for v in (w, h))
        if counter[0] != WIRE[mode]:
            raise ValueError(f"{name}: unexpected hardware profile")
        nw, nh, frames, ticks = map(int, counter[1:])
        if (nw, nh) != surface or frames != int(n) or frames <= 0 or ticks <= 0:
            raise ValueError(f"{name}: host counts")
        if re.findall(r"SHA256=([a-f0-9]{64})", log) != [digest]:
            raise ValueError(f"{name}: decoded pixel hash mismatch")
        if re.findall(r"destroy frames=(\d+)", log) != [n]:
            raise ValueError(f"{name}: missing decoder completion")
        bytelen = nw * nh * 3 // (1 if mode == "main10" else 2)
        if re.findall(r"rx (\d+) ok=(\d+)", log) != [(str(bytelen), "1")] * frames:
            raise ValueError(f"{name}: missing texture data")
        if not re.search(rf"\b{n} frames decoded; 0 decode errors\b", log):
            raise ValueError(f"{name}: FFmpeg count or error")
        rows.append(dict(clip=name, size=size, frames=frames, sha256=digest, video_ns=ticks))
        if shared:
            idx = len(rows) - 1
            if (re.findall(r"ivshmem mapped=(\d+)", log) != ["1"] or
                    re.findall(r"ivshmem slot=(\d+) accepted=(\d+)", log) != [(slots[idx], "1")]):
                raise ValueError(f"{name}: guest did not accept host slot")
            if raw[idx] != ("0", str(frames * bytelen)) or int(vpp[idx]) not in (0, frames):
                raise ValueError(f"{name}: unexpected transport or VideoProc count")
            rows[-1].update(raw_tcp_bytes=0, shared_bytes=frames * bytelen,
                            vpp_frames=int(vpp[idx]))
        if names == EXTENDED:
            rows[-1].update(codec=WIRE[mode], format="p010le" if mode == "main10" else "nv12")
    return rows


if __name__ == "__main__":
    args = sys.argv[1:]
    shared = args[:1] == ["--shared"]
    if shared:
        args = args[1:]
    if len(args) != 3:
        sys.exit("usage: check.py [--shared] reference.txt guest.log host.log")
    data = [Path(p).read_text(encoding="utf-8", errors="replace") for p in args]
    print(json.dumps(verify(*data, shared=shared), indent=2))
