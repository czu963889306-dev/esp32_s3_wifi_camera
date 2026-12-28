"""Virtual-time recovery tests of the firmware Wi-Fi task and event handler."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WifiRecoveryTests(unittest.TestCase):
    def test_reconnect_dhcp_timeout_and_transition_races(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            for name in ("esp_err.h", "esp_netif_ip_addr.h", "esp_event.h", "esp_check.h",
                         "esp_log.h", "esp_netif.h", "esp_mac.h", "esp_wifi.h", "nvs.h",
                         "freertos/FreeRTOS.h", "freertos/task.h", "freertos/event_groups.h"):
                header = p / name
                header.parent.mkdir(exist_ok=True)
                header.touch()
            host = p / "wifi_recovery"
            subprocess.run(["cc", "-Wall", "-Werror", "-ffunction-sections", "-Wl,--gc-sections",
                            f"-I{p}", f"-I{ROOT / 'main'}", ROOT / "tests/wifi_recovery_host.c",
                            "-o", host], check=True)
            subprocess.run([host], stdout=subprocess.DEVNULL, check=True, timeout=3)
