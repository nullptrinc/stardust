# SPDX-License-Identifier: MIT
"""Run under a Wayland compositor with the Lunar fonts installed."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import zlib


def chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))


def fixture(path):
    # A horizontal strip with opaque red, translucent green and opaque blue.
    rgba = bytes([255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 255])
    header = struct.pack(">IIBBBBB", 3, 1, 8, 6, 0, 0, 0)
    path.write_bytes(bytes.fromhex("89504e470d0a1a0a") + chunk(b"IHDR", header)
                     + chunk(b"IDAT", zlib.compress(bytes([0]) + rgba)) + chunk(b"IEND", b""))


def check(frame):
    with frame.open("rb") as f:
        assert f.readline().strip() == b"P6"
        width, height = map(int, f.readline().split())
        assert f.readline().strip() == b"255"
        data = f.read()
    assert len(data) == width * height * 3
    scale = width // 360
    assert scale >= 1 and width == 360 * scale, "use a compositor with default client sizing"

    def pixel(x, y, expected, tolerance=12):
        start = 3 * ((y * scale) * width + x * scale)
        actual = tuple(data[start:start+3])
        assert all(abs(a-b) <= tolerance for a, b in zip(actual, expected)), (x, y, actual, expected)

    pixel(5, 5, (0, 0, 0))        # fit: letterbox
    pixel(5, 50, (255, 0, 0))
    pixel(50, 50, (0, 128, 0))    # premultiplied once
    pixel(95, 50, (0, 0, 255))
    pixel(50, 105, (0, 128, 0))   # crop: center column fills height
    pixel(5, 105, (115, 70, 0))
    pixel(1, 201, (0, 0, 0))      # stretch: rounded corner
    pixel(5, 250, (255, 0, 0))
    pixel(50, 350, (0, 0, 0))     # invalid replacement cleared old pixels
    pixel(5, 450, (255, 0, 0))
    pixel(30, 540, (30, 35, 60))
    pixel(275, 520, (255, 223, 162), 40)


with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    fixture(folder / "strip.png")
    scene = folder / "test.qml"
    frame = folder / "frame.ppm"
    scene.write_text('''import Stardust 1.0
Window {
    background: "#000000"
    component Sample: Image {
        horizontalAlignment: "start"
        preferredWidth: 100
        preferredHeight: 100
        source: "strip.png"
    }
    Sample { }
    Sample { fillMode: "crop" }
    Sample { fillMode: "stretch"; radius: 20 }
    Sample { id: changing }
    Sample { id: loading; source: ""; preferredHeight: 0 }
    Container { material: "lunar"; preferredHeight: 94; radius: 19 }
    property Timer change: Timer {
        running: true
        interval: 2200
        onTriggered: {
            changing.source = "missing.png"
            loading.source = "strip.png"
            loading.preferredHeight = 100
        }
    }
}''')
    env = dict(os.environ, STARDUST_CAPTURE=str(frame))
    with subprocess.Popen([sys.argv[1], str(scene)], env=env) as app:
        try:
            for _ in range(100):
                if app.poll() is not None:
                    raise RuntimeError("Stardust exited before capture")
                if frame.exists() and frame.stat().st_size:
                    time.sleep(0.25)
                    check(frame)
                    print("Stardust artwork checks passed")
                    break
                time.sleep(0.1)
            else:
                raise TimeoutError("no frame captured")
        finally:
            app.terminate()
