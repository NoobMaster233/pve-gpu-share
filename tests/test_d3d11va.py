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


class ExtendedDecodeTests(unittest.TestCase):
    def setUp(self):
        self.rows = json.loads((Path(__file__).resolve().parents[1] /
                                "results/d3d11va-extended.json").read_text())
        profiles = {"HEVC10": "main10", "HEVC8": "main", "AVC": "avc"}
        self.ref = self.guest = self.host = ""
        for row in self.rows:
            name, size, n = row["clip"], row["size"], row["frames"]
            mode = row["codec"]
            align = 16 if mode == "AVC" else 128
            w, h = (((int(v)-1)//align+1)*align for v in size.split("x"))
            self.ref += f'{name} {size} {n} {profiles[mode]} {row["sha256"]}\n'
            self.guest += f"*** {name}\n"
            pitch = w * (2 if row["format"] == "p010le" else 1)
            self.guest += f"rx {pitch*(h+h//2)} ok=1\n" * n
            self.guest += f"destroy frames={n}\n{n} frames decoded; 0 decode errors\n"
            self.guest += f'SHA256={row["sha256"]}\n'
            self.host += (f'DXVA-{mode} close {w}x{h} frames={n} '
                          f'drm-engine-video={row["video_ns"]} ns\n')
        self.guest += "DONE\n"

    def test_extended(self):
        self.assertEqual(self.rows, verify(self.ref, self.guest, self.host))
        self.assertEqual(sum(r["frames"] for r in self.rows), 988)

    def test_wrong_depth_or_profile(self):
        for wrong in [self.ref.replace("main10", "main", 1), self.ref.replace(" avc ", " main ")]:
            with self.assertRaises(ValueError):
                verify(wrong, self.guest, self.host)
        with self.assertRaises(ValueError):
            verify(self.ref, self.guest, self.host.replace("HEVC10", "HEVC8", 1))
        with self.assertRaises(ValueError):
            verify(self.ref, self.guest.replace("rx 737280 ", "rx 368640 ", 1), self.host)

    def test_error_even_if_final_hash_matches(self):
        with self.assertRaises(ValueError):
            verify(self.ref, self.guest.replace("rx ", "rx 0 ok=0\nrx ", 1), self.host)
        with self.assertRaises(ValueError):
            verify(self.ref, self.guest, self.host+"VA error line 17\n")

    def test_shared_delivery(self):
        parts = self.guest.split("*** ")
        entries = self.host.splitlines()
        for i, row in enumerate(self.rows):
            slot = i % 4
            frames = row["frames"]
            width, height = map(int, entries[i].split()[2].split("x"))
            size = width * height * 3 // (1 if row["format"] == "p010le" else 2)
            parts[i+1] = parts[i+1].replace(
                "\n", f"\nivshmem mapped=1\nivshmem slot={slot} accepted=1\n", 1)
            vpp = 0 if row["clip"] in ("hdb", "medium") else frames
            entries[i] = (f"DXVA transport=ivshmem slot={slot}\n{entries[i]}\n"
                          f"DXVA raw_tcp_bytes=0 shared_bytes={size*frames}\n"
                          f"DXVA vpp_frames={vpp}")
        guest = "*** ".join(parts)
        host = "\n".join(entries)
        shared = verify(self.ref, guest, host, shared=True)
        self.assertEqual(sum(r["vpp_frames"] for r in shared), 988 - 96 - 240)
        for wrong in ["raw_tcp_bytes=0", "shared_bytes=", "vpp_frames=", "transport=ivshmem"]:
            with self.assertRaises(ValueError):
                verify(self.ref, guest, host.replace(wrong, "bad", 1), shared=True)
        for wrong in ["accepted=1", "slot=1", "mapped=1"]:
            with self.assertRaises(ValueError):
                verify(self.ref, guest.replace(wrong, "bad", 1), host, shared=True)


class SharedResultsTests(unittest.TestCase):
    def test_shared_totals(self):
        data = json.loads((Path(__file__).resolve().parents[1] /
                           "results/d3d11va-shared.json").read_text())
        rows = data["correctness"]
        self.assertEqual(len(rows), 18)
        self.assertEqual(sum(r["frames"] for r in rows), 1609)
        self.assertEqual(sum(r["shared_bytes"] for r in rows), 5410229760)
        self.assertEqual(sum(r["raw_tcp_bytes"] for r in rows), 0)
        for clip in ("hdb", "medium"):
            row, = (r for r in rows if r["clip"] == clip)
            self.assertEqual(row["vpp_frames"], row["frames"])
        for key in ("play", "decode"):
            self.assertEqual(len(data[key]), 8)
            for row in data[key]:
                shared = row["transport"] == "ivshmem-vpp"
                self.assertEqual(row["frames"], 240)
                self.assertEqual(row["vpp_frames"], 240 if shared else 0)
                self.assertEqual(row["raw_tcp_bytes"] == 0, shared)
                self.assertEqual(row["shared_bytes"] > 0, shared)
        for row in data["triple"]:
            self.assertGreater(row["overlap_s"], 0)
            self.assertEqual(row["all_advanced"], row["intervals"])
            self.assertEqual(row["windows_decode_frames"], 480)
            self.assertEqual(row["fnos_transcode_frames"], 480)
            self.assertGreater(min(row["engine_ns"].values()), 0)
