"""Offline wire-format check using the dependencies left by an ESP-IDF build."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
UROS = ROOT / "components/micro_ros_espidf_component/micro_ros_src"


class XrceFragmentsTests(unittest.TestCase):
    def test_compressed_image_round_trip_and_ack_batches(self):
        inc = UROS / "install/include"
        xrce = UROS / "src/Micro-XRCE-DDS-Client/src/c"
        cdr = UROS / "src/micro-CDR/src/c"
        generated, headers = [], []
        for pkg, msg in (("sensor_msgs", "compressed_image"), ("std_msgs", "header"),
                         ("builtin_interfaces", "time")):
            build = UROS / "build" / pkg
            codec = build / "rosidl_typesupport_microxrcedds_c"
            generated.extend(codec.rglob(f"{msg}__type_support_c.c"))
            headers.extend((codec, build / "rosidl_generator_c"))
        if (not (inc / "uxr/client/config.h").exists() or not (inc / "rmw_microxrcedds_c/config.h").exists()
                or not xrce.exists() or not cdr.exists()
                or not all(p.is_dir() for p in headers) or len(generated) != 3):
            self.skipTest("Build micro-ROS locally first to generate the XRCE client and ROS codecs")

        session = xrce / "core/session"
        sources = [*generated, *session.glob("stream/*.c"), *xrce.glob("core/serialization/*.c"),
                   xrce / "util/time.c", cdr / "common.c", *cdr.glob("types/*.c"),
                   UROS / "src/rosidl/rosidl_runtime_c/src/message_type_support.c"]
        sources.extend(session / f"{name}.c" for name in
                       ("session", "session_info", "submessage", "object_id", "write_access", "read_access"))
        includes = [f"-I{p}" for p in (xrce, cdr, *headers, inc, *inc.iterdir()) if p.is_dir()]
        with tempfile.TemporaryDirectory() as tmp:
            host = Path(tmp) / "xrce_fragments"
            subprocess.run(["cc", "-O1", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                            *includes, ROOT / "tests/xrce_fragments_host.c", *sources, "-o", host],
                           check=True)
            output = subprocess.check_output([host], text=True, timeout=5)

        # 1400-byte MTU minus four bytes each for slot size, session and fragment.
        # Default CompressedImage metadata adds 52 bytes and WRITE_DATA adds 8.
        self.assertEqual(len(output.splitlines()), 26)
        for line in output.splitlines():
            history, size, packets, batches = map(int, line.split())
            with self.subTest(history=history, jpeg_bytes=size):
                self.assertEqual(packets, (size + 60 + 1387) // 1388)
                self.assertEqual(batches, (packets + history - 1) // history)
        self.assertIn("16 24645 18 2", output.splitlines())
        self.assertIn("32 24645 18 1", output.splitlines())
