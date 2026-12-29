from pathlib import Path
import unittest

from windows.compare import compare
from windows.server import check_interfaces
from windows.speed import speed, CASES


class WindowsTests(unittest.TestCase):
    def test_namespace(self):
        base = "header\nheader\n lo: 0 0\n"
        check_interfaces(base)
        with self.assertRaises(SystemExit):
            check_interfaces(base, ready=True)
        private = base + " n6media: 0 0\n"
        check_interfaces(private, ready=True)
        for line in [" eth0: 0 0\n", " vmbr0: 0 0\n"]:
            with self.assertRaises(SystemExit):
                check_interfaces(private + line, ready=True)

    def test_measurements(self):
        results = Path(__file__).resolve().parents[1] / "results"
        for path, gain in (("lab", 36.51), ("public", 48.98)):
            text = (results / f"windows-{path}.txt").read_text()
            self.assertEqual(compare(text)["gain_percent"], gain)
            for field in ("verified D3D11 textures=48", "NV12", "HEVC Decoder",
                          "second nv 0", "END"):
                with self.assertRaises(ValueError):
                    compare(text.replace(field, "invalid", 1))

    def test_reader_crossing_midnight(self):
        text = ""
        for name, (frames, size) in CASES.items():
            codec = "H.264" if name in ("avcb", "h264") else "HEVC"
            text += f"BEGIN {name} 23:59:59.75\n"
            text += (f"SourceReader decoder: N6000 VA-API {codec} Decoder\n"
                     f"SourceReader {size} frames={frames} nonmonotonic=0 last=100\n")*3
            text += f"END {name}  0:00:02.75\n"
        self.assertEqual(speed(text)["h264"]["fps"], 96)
        with self.assertRaises(ValueError):
            speed(text.replace("frames=96", "frames=95", 1))
