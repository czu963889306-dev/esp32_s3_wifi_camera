"""HTTP MJPEG lifecycle and pacing tests using a fake clock and HTTP server."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MjpegTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        p = Path(tmp.name)
        (p / "freertos").mkdir()
        for name in ("esp_err.h", "esp_log.h", "esp_http_server.h", "esp_timer.h",
                     "esp_camera.h", "freertos/FreeRTOS.h", "freertos/task.h"):
            (p / name).touch()
        cls.host = p / "mjpeg"
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", f"-I{p}", f"-I{ROOT / 'main'}",
                        ROOT / "tests/mjpeg_host.c", "-o", cls.host], check=True)

    def simulate(self, scenario):
        return subprocess.check_output([self.host, scenario], text=True, timeout=3).splitlines()

    def test_header_and_payload_disconnect_release_frame_once(self):
        for case, chunks in (("header", 1), ("payload", 2)):
            with self.subTest(case=case):
                self.assertIn(f"returned=1 chunks={chunks}", self.simulate(case)[-1])

    def test_recovery_restarts_inactivity_deadline(self):
        self.assertIn("returned=3 chunks=6 misses=160", self.simulate("recover")[-1])

    def test_inactive_client_released_after_15_seconds(self):
        self.assertEqual(self.simulate("timeout"), ["returned=0 chunks=0 misses=150 now=15000000"])

    def test_slow_network_does_not_cause_catch_up_burst(self):
        self.assertEqual(self.simulate("slow")[:-1],
                         ["start_us=0", "start_us=125000", "start_us=165000", "start_us=205000"])

    def test_registration_failure_stops_server(self):
        self.simulate("registration")
