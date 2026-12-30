"""Check both transports and export timings without system or guest logs."""
import json
import re
import sys
from pathlib import Path


def compare(mode, guest, host):
    if mode not in ("decode", "play"):
        raise ValueError("Expected decode or play")
    clips = ("movie", "uhdlong") if mode == "play" else ("uhdlong", "movie")
    sections = re.split(r"(?m)^\*\*\* (0|1) (\w+)\s*$", guest.replace("\r", "\n"))
    cases = [(str(m), c) for m in (0, 1, 1, 0) for c in clips]
    if list(zip(sections[1::3], sections[2::3])) != cases:
        raise ValueError("Incomplete or unexpected guest test order")
    if "rejected at " in host or "VA error line " in host:
        raise ValueError("Worker failure")
    counters = re.findall(r"DXVA-HEVC10 close (\d+x\d+) frames=240 drm-engine-video=(\d+) ns", host)
    timings = re.findall(r"mean_us prepare_decode=(\d+) download=(\d+) send=(\d+)", host)
    transfers = re.findall(r"raw_tcp_bytes=(\d+) shared_bytes=(\d+)", host)
    vpp = re.findall(r"vpp_frames=(\d+)", host)
    if not (len(counters) == len(timings) == len(transfers) == len(vpp) == len(cases)):
        raise ValueError("Use the matching host journal interval")
    rows = []
    for i, ((flag, clip), log) in enumerate(zip(cases, sections[3::3])):
        w, h = (3840, 2176) if clip == "uhdlong" else (1920, 1152)
        n = w * h * 3 * 240
        shared = flag == "1"
        if (counters[i][0] != f"{w}x{h}" or not int(counters[i][1]) or
                tuple(map(int, transfers[i])) != ((0, n) if shared else (n, 0)) or
                int(vpp[i]) != (240 if shared else 0)):
            raise ValueError(f"{clip}: unexpected hardware or delivery path")
        row = dict(clip=clip, transport="ivshmem-vpp" if shared else "tcp", frames=240,
                   video_ns=int(counters[i][1]), raw_tcp_bytes=int(transfers[i][0]),
                   shared_bytes=int(transfers[i][1]), vpp_frames=int(vpp[i]))
        if mode == "decode":
            times = re.findall(r"\brtime=([0-9.]+)s", log)
            driver = re.findall(r"mean_us roundtrip=([0-9.]+) upload=([0-9.]+)", log)
            if (len(times) != 1 or len(driver) != 1 or "240 frames decoded; 0 decode errors" not in log
                    or "destroy frames=240" not in log or log.count(" ok=1") != 240
                    or ("accepted=1" in log) != shared):
                raise ValueError(f"{clip}: missing FFmpeg or driver completion")
            row.update(seconds=float(times[0]), fps=round(240 / float(times[0]), 2),
                       host_decode_us=int(timings[i][0]), host_output_us=int(timings[i][1]),
                       host_send_us=int(timings[i][2]), roundtrip_us=float(driver[0][0]),
                       upload_us=float(driver[0][1]))
        else:
            counts = re.findall(r"drops=(\d+) decoder=(\d+) frames=(\d+)", log)
            if (not counts or "Using hardware decoding (d3d11va)" not in log or
                    "d3d11[p010]" not in log or "Exiting... (End of file)" not in log):
                raise ValueError(f"{clip}: missing playback evidence")
            row.update(display_drops=int(counts[-1][0]), decoder_drops=int(counts[-1][1]))
        rows.append(row)
    return rows


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: compare.py decode|play compare.log host.log")
    logs = [Path(p).read_text(errors="replace") for p in sys.argv[2:]]
    print(json.dumps(compare(sys.argv[1], *logs), indent=2))
