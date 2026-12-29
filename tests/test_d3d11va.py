import json
import unittest
from pathlib import Path

from windows.d3d11va.check import verify


class D3D11VATests(unittest.TestCase):
    def setUp(self):
        self.rows = json.loads((Path(__file__).resolve().parents[1] /
                                "results/d3d11va-avc.json").read_text())
        self.ref = self.guest = self.host = ""
        for row in self.rows:
            clip, size, n = row["clip"], row["size"], row["frames"]
            w, h = ((int(x)+15)//16*16 for x in size.split("x"))
            self.ref += f'{clip} {size} {n} {row["sha256"]}\n'
            self.guest += f"*** {clip}\n" + f"rx {w*h*3//2} ok=1\n"*n
            self.guest += f"destroy frames={n}\n{n} frames decoded; 0 decode errors\n"
            self.guest += f'SHA256={row["sha256"]}\n'
            self.host += f'DXVA-AVC close {w}x{h} frames={n} drm-engine-video={row["video_ns"]} ns\n'
        self.guest += "DONE\n"

    def test_complete(self):
        self.assertEqual(self.rows, verify(self.ref, self.guest, self.host))
        self.assertEqual(sum(row["frames"] for row in self.rows), 621)

    def test_bad_frame_or_missing_trace(self):
        for field in ["ok=1", "SHA256=", "0 decode errors", "destroy frames=", "DONE"]:
            with self.assertRaises(ValueError):
                verify(self.ref, self.guest.replace(field, "bad", 1), self.host)

    def test_host_evidence(self):
        for wrong in (self.host + self.host, self.host.replace("320x192", "320x208"),
                      self.host.replace(str(self.rows[0]["video_ns"]), "0", 1)):
            with self.assertRaises(ValueError):
                verify(self.ref, self.guest, wrong)
