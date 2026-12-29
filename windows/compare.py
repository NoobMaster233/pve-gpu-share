"""Check every transcode before timing the balanced NV12 vs BGRA trials."""
import json
from pathlib import Path
import sys

if __package__:
    from .speed import seconds
else:
    from speed import seconds


def compare(text):
    rows = iter(text.splitlines())

    def take(expected):
        line = next(rows, None)
        if line != expected:
            raise ValueError(f"Expected {expected!r}, got {line!r}")

    def mark(expected):
        row = next(rows, "").split()
        if row[:-1] != expected.split():
            raise ValueError(f"Missing {expected}")
        return seconds(row[-1])

    def pair(mode):
        start = mark("start " + mode)
        for step, src, dst in (("first", "HEVC", "H.264"), ("second", "H.264", "HEVC")):
            take("DXGI format requested=" + ("NV12" if mode == "nv" else "BGRA"))
            take(f"selected N6000 VA-API {src} Decoder")
            take(f"selected N6000 VA-API {dst} Encoder")
            take("1280x720 compressed=48 verified D3D11 textures=48 packets=48")
            end = mark(f"{step} {mode} 0")
            elapsed = round((end - start) % 86400, 2)
            if step == "first":
                first = elapsed
        if not 0 < first < elapsed:
            raise ValueError("Empty transcode")
        return elapsed

    if text.startswith("WARMUP"):
        take("WARMUP")
        pair("nv")
        pair("bg")
    take("BEGIN")
    times = {"nv": [], "bg": []}
    for mode in "nv bg bg nv nv bg bg nv".split():
        times[mode].append(pair(mode))
    take("END")
    if next(rows, None) is not None:
        raise ValueError("Extra trial data")
    result = {}
    for mode, samples in times.items():
        duration = round(sum(samples), 2)
        result[mode] = dict(frames=384, trials=samples, seconds=duration, fps=round(384/duration, 2))
    result["gain_percent"] = round((result["bg"]["seconds"]/result["nv"]["seconds"] - 1)*100, 2)
    return result


if __name__ == "__main__":
    for path in sys.argv[1:]:
        print(json.dumps(compare(Path(path).read_text(encoding="ascii")), indent=2))
