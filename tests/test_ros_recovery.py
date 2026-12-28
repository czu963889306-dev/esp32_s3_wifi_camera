"""Fault injection into the firmware task. No ROS installation or camera required."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CameraRecoveryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        p = Path(tmp.name)
        for header in ("esp_err.h", "esp_heap_caps.h", "esp_netif_ip_addr.h", "esp_camera.h", "esp_log.h", "esp_mac.h",
                       "esp_timer.h", "esp_wifi.h", "freertos/FreeRTOS.h", "freertos/task.h",
                       "rcl/rcl.h", "rcl/error_handling.h", "rmw_microros/continous_serialization.h",
                       "rmw_microros/rmw_microros.h", "rosidl_runtime_c/string_functions.h",
                       "sensor_msgs/msg/compressed_image.h", "uxr/client/config.h"):
            dest = p / header
            dest.parent.mkdir(exist_ok=True, parents=True)
            dest.touch()
        cls.host = p / "ros_camera"
        subprocess.run(["cc", "-Wall", "-Werror", f"-I{p}", f"-I{ROOT / 'main'}",
                        ROOT / "tests/ros_camera_host.c", "-o", cls.host], check=True)

    def simulate(self, scenario):
        return subprocess.check_output([self.host, scenario], text=True, timeout=5)

    def test_frame_rate_and_saved_override(self):
        output = self.simulate("normal")
        self.assertIn("fps=25.0 jpeg_avg_B=32768", output)
        self.assertIn("XRCE mtu=1400 history_in=4 history_out=32", output)
        self.assertIn("internal_B=49152 min_internal_B=32768 largest_internal_B=24576", output)
        self.assertIn("probes=1 published=250 returned=250", output)
        self.assertIn("probes=1 published=200 returned=200", self.simulate("saved_fps"))

    def test_transient_failures_recover_without_reconnecting(self):
        output = self.simulate("jitter")
        self.assertIn("probes=1 published=250 returned=250", output)
        self.assertIn("publish_fail=3 incomplete=0 ping_fail=2", output)

    def test_over_budget_publish_skips_extra_sleep_and_reports_cost(self):
        output = self.simulate("slow")
        self.assertIn("probes=1 published=125 returned=125", output)
        self.assertIn("publish_p95_ms=75 get_avg_ms=5 age_avg_ms=5 "
                      "publish_avg_ms=75 tail_avg_ms=45 over_budget=63", output)

    def test_acquisition_gap_keeps_session_and_agent_checks_running(self):
        output = self.simulate("camera_gap")
        self.assertIn("probes=1 published=175 returned=175", output)
        self.assertIn("dropped=30 oversized=0", output)
        self.assertIn("pings=4 syncs=1", output)

    def test_lost_sync_during_capture_releases_frame_and_resyncs(self):
        output = self.simulate("lost_sync")
        self.assertIn("probes=1 published=225 returned=226", output)
        self.assertIn("pings=4 syncs=3", output)
        self.assertIn("sync_fail=1", output)

    def test_reconnect_thresholds_and_interrupted_fragments(self):
        for case, retry_ms in (("ping", 7000), ("acks", 1080), ("partial", 1040),
                               ("prepare", 1040), ("missing_hook", 1040), ("sync", 3000),
                               ("wifi", 3000), ("wifi_get", 3000)):
            with self.subTest(case=case):
                output = self.simulate(case)
                self.assertIn(f"probe_ms={retry_ms}\n", output)
                self.assertIn("probes=2", output)
                if retry_ms < 5000:
                    self.assertIn("reconnect=1", output)

    def test_offline_backoff(self):
        output = self.simulate("offline")
        self.assertEqual([line for line in output.splitlines() if line.startswith("probe_ms=")],
                         ["probe_ms=0", "probe_ms=1000", "probe_ms=3000", "probe_ms=7000"])
        self.assertIn("Retrying Agent in 8000 ms", output)
        self.assertIn("published=0 returned=0", output)

    def test_oversized_frame_is_released(self):
        output = self.simulate("oversize")
        self.assertIn("dropped=1 oversized=1", output)
        self.assertIn("probes=1 published=249 returned=250", output)
