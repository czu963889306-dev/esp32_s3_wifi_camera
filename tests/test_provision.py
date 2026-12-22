"""Exercise the camera's provisioning forms and POST handler with host HTTP/NVS fixtures."""
import os
from html.parser import HTMLParser
from pathlib import Path
import subprocess
import tempfile
import unittest
from urllib.parse import urlencode

ROOT = Path(__file__).resolve().parents[1]
CAMERA_PATH = "/web/cgi-bin/his3510/param.cgi"
MODES = ("microros", "http", "rtsp")
WIFI = {"-wf_ssid": '相机 & "Lab"', "-wf_key": "example+secret"}
ROS = {"agent_ip": "192.168.20.10", "agent_port": "9999", "topic": "/front/image"}


class Page(HTMLParser):
    def __init__(self, html):
        super().__init__()
        self.forms = []
        self.fields = {}
        self.modes = {}
        self.ros = {}
        self.feed(html)

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "form":
            self.forms.append((attrs, {}))
        if tag in ("input", "select"):
            name = attrs["name"]
            self.forms[-1][1][name] = attrs
            self.fields[name] = attrs
        if tag == "option":
            self.modes[attrs["value"]] = "selected" in attrs
        if tag == "fieldset" and attrs.get("id") == "ros":
            self.ros = attrs


class ProvisionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        p = Path(tmp.name)
        for header in ("esp_err.h", "esp_http_server.h", "esp_netif_ip_addr.h", "esp_log.h",
                       "esp_system.h", "freertos/FreeRTOS.h", "freertos/task.h",
                       "sdkconfig.h", "lwip/sockets.h", "nvs.h"):
            dest = p / header
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.touch()
        cls.host = p / "provision"
        subprocess.run(["cc", "-D_GNU_SOURCE", "-Wall", "-Werror", f"-I{p}", f"-I{ROOT / 'main'}",
                        str(ROOT / "tests/provision_host.c"), "-o", cls.host], check=True)

    def request(self, *bodies, network="AP", mode="", fault="", wifi=WIFI):
        env = dict(os.environ, EXPECTED_SSID=wifi["-wf_ssid"], EXPECTED_KEY=wifi["-wf_key"])
        out = subprocess.check_output([self.host, network, mode, fault, *bodies], env=env).decode()
        result = []
        for reply in out.rstrip("\0").split("\0"):
            html, state = reply.rsplit("\n", 1)
            status, video, wireless, boots, *saved = state.split()
            result.append((html, tuple(map(int, [status, video, wireless, boots])), saved))
        return result

    def test_first_boot_selects_microros_udp(self):
        html, state, _ = self.request("GET")[0]
        page = Page(html)
        self.assertEqual(state, (200, 0, 0, 0))
        self.assertTrue(page.modes["microros"])
        self.assertNotIn("disabled", page.ros)
        self.assertNotIn("hidden", page.ros)
        self.assertEqual(page.fields["agent_port"]["value"], "8888")
        self.assertNotIn(":81/", html)

    def test_ap_and_sta_forms(self):
        for mode in MODES:
            with self.subTest(mode=mode):
                html, state, _ = self.request("GET", mode=mode)[0]
                page = Page(html)
                self.assertEqual(state, (200, 0, 0, 0))
                self.assertEqual(len(page.forms), 1)
                attrs, fields = page.forms[0]
                self.assertEqual((attrs["method"], attrs["action"]), ("post", CAMERA_PATH))
                self.assertEqual(fields["cmd"]["value"], "setprovision")
                self.assertEqual(set(fields), {"cmd", "mode", *WIFI, *ROS})
                self.assertEqual(page.modes, {value: value == mode for value in MODES})
                self.assertEqual("disabled" in page.ros, mode != "microros")
        page = Page(self.request("GET", network="STA")[0][0])
        self.assertEqual([f["cmd"]["value"] for _, f in page.forms], ["setvideomode", "setwirelessattr"])
        self.assertNotIn("-wf_ssid", page.forms[0][1])
        self.assertNotIn("mode", page.forms[1][1])

    def test_http_stream_link_uses_active_mode_and_current_ip(self):
        for network, ip in (("AP", "192.168.1.88"), ("STA", "192.168.1.42")):
            with self.subTest(network=network):
                html, state, _ = self.request("GET", network=network, mode="http")[0]
                self.assertIn(f'<p id="http-info"><a href="http://{ip}:81/">观看 HTTP 视频流</a>', html)
                self.assertEqual(state, (200, 0, 0, 0))

        html, _, _ = self.request("GET", mode="rtsp")[0]
        self.assertIn('<p id="http-info" hidden>', html)
        self.assertNotIn(':81/', html)
        # A validation error redisplays HTTP as selected while RTSP is still running.
        html, state, _ = self.request("cmd=setprovision&mode=http", mode="rtsp")[0]
        self.assertIn('<p id="http-info">保存视频设置并重启后', html)
        self.assertNotIn(':81/', html)
        self.assertEqual(state, (400, 0, 0, 0))

    def test_combined_modes_and_receipts(self):
        for mode in MODES:
            with self.subTest(mode=mode):
                params = dict(cmd="setprovision", mode=mode, **WIFI)
                if mode == "microros":
                    params.update(ROS)
                html, state, saved = self.request(urlencode(params))[0]
                self.assertEqual(state, (200, 1, 1, 1))
                self.assertEqual(saved[0], mode)
                for value in (mode, "相机 &amp; &quot;Lab&quot;", "即将重启", "同一网络", "路由器",
                              "设备发现", "wifi get", "Maturo_CAM_Test", 'href="http://192.168.1.88/"'):
                    self.assertIn(value, html)
                self.assertNotIn(WIFI["-wf_key"], html)
                if mode == "microros":
                    self.assertEqual(saved[1:], list(ROS.values()))
                    for value in ROS.values():
                        self.assertIn(value, html)

    def test_invalid_parameters_leave_both_groups_untouched(self):
        params = dict(cmd="setprovision", mode="microros", **WIFI, **ROS)
        for name, value in (("mode", "other"), ("-wf_ssid", ""), ("-wf_ssid", "名" * 11),
                            ("-wf_key", "short"), ("-wf_key", "x" * 65), ("agent_ip", "224.0.0.1"),
                            ("agent_port", "65536"), ("agent_port", "5.5"), ("topic", "/-bad"),
                            ("topic", "a" * 96), ("agent_ip", None), ("agent_port", None),
                            ("topic", None), ("-wf_key", None)):
            with self.subTest(name=name, value=value):
                bad = dict(params)
                if value is None:
                    del bad[name]
                else:
                    bad[name] = value
                html, state, _ = self.request(urlencode(bad))[0]
                self.assertEqual(state, (400, 0, 0, 0))
                page = Page(html)
                self.assertEqual(page.fields[name]["aria-invalid"], "true")
                self.assertNotIn("value", page.fields["-wf_key"])
                self.assertNotIn(WIFI["-wf_key"], html)
                self.assertEqual(page.fields["cmd"]["value"], "setprovision")
                if name != "-wf_ssid":
                    self.assertEqual(page.fields["-wf_ssid"]["value"], WIFI["-wf_ssid"])

    def test_maximum_encoded_combined_fields(self):
        wifi = {"-wf_ssid": "&" * 32, "-wf_key": "ab" * 32}
        full = dict(cmd="setprovision", mode="microros", agent_ip="192.168.110.123",
                    agent_port="65535", topic="a" * 95, **wifi)
        body = "&".join(k + "=" + "".join(f"%{b:02X}" for b in v.encode()) for k, v in full.items())
        self.assertGreater(len(body), 512)
        _, state, saved = self.request(body, wifi=wifi)[0]
        self.assertEqual(state, (200, 1, 1, 1))
        self.assertEqual(saved, [full[k] for k in ("mode", "agent_ip", "agent_port", "topic")])
        self.assertEqual(self.request(body + "&pad=" + "x" * 1024)[0][1], (400, 0, 0, 0))

    def test_storage_failure_and_retry(self):
        body = urlencode(dict(cmd="setprovision", mode="rtsp", **WIFI))
        for fault in ("video", "wifi"):
            with self.subTest(fault=fault):
                (html, first, saved), (_, retry, _) = self.request(body, body, fault=fault)
                self.assertEqual(first, (500, 1, int(fault == "wifi"), 0))
                self.assertEqual(saved[0], "rtsp" if fault == "wifi" else "microros")
                self.assertIn("视频设置已保存" if fault == "wifi" else "视频设置写入失败", html)
                page = Page(html)
                self.assertEqual(page.fields["cmd"]["value"], "setprovision")
                self.assertIn("required", page.fields["-wf_key"])
                self.assertNotIn(WIFI["-wf_key"], html)
                self.assertEqual(retry, (200, 2, first[2] + 1, 1))

    def test_legacy_commands(self):
        wifi_body = dict(cmd="setwirelessattr", **WIFI)
        for body, initial, counts, expected in [
            (dict(cmd="setvideomode", mode="rtsp"), "http", (1, 0), ["rtsp", "192.168.31.69", "8888", "/camera/image"]),
            (dict(cmd="setvideomode", mode="microros"), "http", (1, 0), ["microros", "192.168.31.69", "8888", "/camera/image"]),
            (dict(wifi_body, mode="rtsp"), "http", (0, 1), ["http", "192.168.31.69", "8888", "/camera/image"]),
            (dict(wifi_body, **ROS), "microros", (1, 1), ["microros", ROS["agent_ip"], ROS["agent_port"], "/camera/image"]),
        ]:
            with self.subTest(body=body):
                html, state, saved = self.request(urlencode(body), network="STA", mode=initial)[0]
                self.assertEqual(state, (200, *counts, 1))
                self.assertEqual(saved, expected)
                if counts[1] == 0:
                    self.assertIn("沿用已保存的 Wi-Fi", html)
        bad = urlencode(dict(wifi_body, agent_port="8888"))
        self.assertEqual(self.request(bad, mode="microros")[0][1], (400, 0, 0, 0))
