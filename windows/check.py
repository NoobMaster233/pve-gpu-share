"""Check the Windows Media Foundation log using the independently decoded NV12 reference."""
from pathlib import Path
import re
import json
import sys


def hashes(text):
    return re.findall(r"^(?:SHA256=)?([a-f0-9]{64})\s*$", text, re.M)


def validate(guest, refs):
    encoders = re.findall(r"MFT name: '([^']+)'", guest)
    if encoders != ["N6000 VA-API H.264 Encoder", "N6000 VA-API HEVC Encoder"]:
        raise ValueError("unexpected FFmpeg MFT")
    if guest.count("96 frames encoded; 96 packets muxed") != 2:
        raise ValueError("incomplete MP4")
    results = hashes(guest)
    if len(results) != 9 or results[:2]*3 != results[:6]:
        raise ValueError("720p x64/x86 reference mismatch")
    if results[6:] != [line.split()[0] for line in refs.splitlines()]:
        raise ValueError("independent 1080p or 4K reference mismatch")
    if guest.count("SourceReader 1280x720 frames=96 nonmonotonic=0 ") != 4:
        raise ValueError("720p presentation order")
    for sample in ["1920x1080 frames=72", "1920x1088 frames=72", "3840x2160 frames=24"]:
        if f"SourceReader {sample} nonmonotonic=0 " not in guest:
            raise ValueError("frame count or order for "+sample)
    if (guest.count("SourceReader decoder: N6000 VA-API H.264 Decoder") != 3 or
            guest.count("SourceReader decoder: N6000 VA-API HEVC Decoder") != 4):
        raise ValueError("unexpected decoder")
    textures = guest.count("1280x720 compressed=96 verified D3D11 textures=96 packets=96")
    if textures != 4 or "dx1=0" not in guest or "dx2=0" not in guest:
        raise ValueError("texture test")
    psnr = [float(x) for x in re.findall(r"PSNR .*?average:([\d.]+)", guest)]
    if len(psnr) != 2 or min(psnr) < 30:
        raise ValueError("texture image quality")
    return dict(ffmpeg=encoders, reference_nv12_sha256=dict(zip(
        ["h264","hevc","avcb","hevcb","uhd"], results[:2]+results[6:])),
        texture_runs=textures, psnr_720p_db=psnr)


if __name__ == '__main__':
    def read(name):
        return Path(name).read_text(encoding='ascii',errors='ignore')
    print(json.dumps(validate(read(sys.argv[1]), read(sys.argv[2])), indent=2))
