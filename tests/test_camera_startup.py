"""Exercise boot, frame ownership and runtime recovery with a scripted scheduler."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CameraStartupTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        p = Path(tmp.name)
        for name in ("esp_err.h", "esp_log.h", "esp_timer.h", "esp_netif_ip_addr.h", "esp_http_server.h",
                     "esp_camera.h", "nvs_flash.h", "driver/gpio.h", "freertos/FreeRTOS.h",
                     "freertos/task.h", "freertos/queue.h", "freertos/semphr.h"):
            header = p / name
            header.parent.mkdir(exist_ok=True)
            header.touch()
        cls.host = p / "camera_startup"
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", f"-I{p}", f"-I{ROOT / 'main'}",
                        ROOT / "tests/camera_startup_host.c", "-o", cls.host], check=True)

    def simulate(self, fault, mode="microros"):
        output = subprocess.check_output([self.host, fault, mode], text=True, timeout=3)
        return output.splitlines()[-1]

    def test_normal_and_noncritical_settings(self):
        for case in ("normal", "saved", "optional"):
            with self.subTest(case=case):
                self.assertEqual(self.simulate(case),
                                 "attempts=1 released=0 returned=1 reads=0 quick=0 slow=0")

    def test_cleanup_only_after_successful_driver_init(self):
        for case, released, reads in (("probe", 0, 0), ("sensor", 1, 0), ("flip", 1, 3)):
            with self.subTest(case=case):
                self.assertEqual(self.simulate(case),
                                 f"attempts=2 released={released} returned=1 reads={reads} quick=1 slow=0")

    def test_invalid_frames_returned_before_cleanup(self):
        for case in ("soi", "short", "truncated"):
            with self.subTest(case=case):
                self.assertEqual(self.simulate(case),
                                 "attempts=2 released=1 returned=2 reads=3 quick=1 slow=0")

    def test_delayed_recovery_for_every_transport(self):
        for mode in ("microros", "http", "rtsp"):
            with self.subTest(mode=mode):
                self.assertEqual(self.simulate("timeout", mode),
                                 "attempts=5 released=4 returned=1 reads=12 quick=2 slow=2")

    def test_sensor_reapply_failure_is_retried(self):
        for case in ("format", "quality"):
            with self.subTest(case=case):
                self.assertEqual(self.simulate(case),
                                 "attempts=3 released=2 returned=1 reads=6 quick=2 slow=0")

    def test_stream_retry_does_not_restart_camera(self):
        for mode in ("microros", "http", "rtsp"):
            with self.subTest(mode=mode):
                self.assertEqual(self.simulate("stream", mode),
                                 "attempts=1 released=0 returned=1 reads=0 quick=0 slow=0")

    def test_four_buffers_with_a_slow_sender(self):
        output = subprocess.check_output([self.host, "soak", "microros"], text=True, timeout=3)
        self.assertEqual(output.count("capture_fps=25.0 captured=250 replaced=125 recoveries=0"), 40)
        self.assertIn("attempts=1 released=0 returned=10001", output)

    def test_latest_frame_and_transient_failures(self):
        self.assertEqual(self.simulate("latest"),
                         "attempts=1 released=0 returned=5 reads=0 quick=0 slow=0")

    def test_pending_frame_discarded_between_peek_and_receive(self):
        self.assertEqual(self.simulate("peek"),
                         "attempts=1 released=0 returned=3 reads=0 quick=0 slow=0")

    def test_runtime_recovery_waits_for_sender(self):
        for mode in ("microros", "http", "rtsp"):
            with self.subTest(mode=mode):
                self.assertEqual(self.simulate("runtime", mode),
                                 "attempts=2 released=1 returned=7 reads=3 quick=0 slow=0")
