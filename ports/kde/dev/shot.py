#!/usr/bin/env python3
"""Capture the workspace of a nested KWin through org.kde.KWin.ScreenShot2.

KWin returns raw pixels over a pipe. The result is written as PNG so it can be
inspected without a screen-capture protocol in the nested compositor.
"""
import os
import sys

import dbus
from PIL import Image

if len(sys.argv) != 2:
    raise SystemExit("usage: shot.py OUT.png")

bus = dbus.SessionBus()
obj = bus.get_object("org.kde.KWin", "/org/kde/KWin/ScreenShot2")
iface = dbus.Interface(obj, "org.kde.KWin.ScreenShot2")

read_fd, write_fd = os.pipe()
try:
    result = iface.CaptureWorkspace(
        {"include-cursor": dbus.Boolean(False), "native-resolution": dbus.Boolean(True)},
        dbus.types.UnixFd(write_fd),
    )
finally:
    # The compositor holds its own copy of the write end. Drop ours whether the
    # call succeeded or not, or the reader below would block forever.
    os.close(write_fd)

data = bytearray()
try:
    while True:
        chunk = os.read(read_fd, 1 << 20)
        if not chunk:
            break
        data += chunk
finally:
    os.close(read_fd)

width = int(result["width"])
height = int(result["height"])
stride = int(result["stride"])
fmt = int(result["format"])

# QImage::Format values used by KWin's screenshot path.
# 4 RGB32, 5 ARGB32, 6 ARGB32_Premultiplied, 16 RGBX8888,
# 17 RGBA8888, 18 RGBA8888_Premultiplied.
if fmt == 16:
    raw_mode = "RGBX"
elif fmt in (17, 18):
    raw_mode = "RGBA"
elif fmt in (5, 6):
    raw_mode = "BGRA"
else:
    raw_mode = "BGRX"

# frombuffer() normally decodes straight to RGB, but a delayed raw decoder
# (e.g. RGBX) can leave another mode. Normalise before saving.
image = Image.frombuffer("RGB", (width, height), bytes(data), "raw", raw_mode, stride, 1)
if image.mode != "RGB":
    image = image.convert("RGB")
image.save(sys.argv[1])
