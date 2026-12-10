#!/usr/bin/env python3
"""Regenerate the embedded icon headers from the committed art (needs Pillow).

  src/tray_icons.h    <- gui/res/tray/tray-{green,yellow,red,unknown}-{16,20,24,32,48}.png
                         (unpremultiplied RGBA, one bitmap per status and size)
  gui/app_icon_png.h  <- the 48x48 frame of gui/res/hdmon.ico, as PNG bytes (Linux/macOS window icon)

Run from anywhere: python3 tools/gen_icon_headers.py
"""
import io
from pathlib import Path

from PIL import IcoImagePlugin, Image

root = Path(__file__).resolve().parents[1]
STATUSES = [("ok", "green"), ("warning", "yellow"), ("critical", "red"), ("unknown", "unknown")]
SIZES = [16, 20, 24, 32, 48]


def hex_rows(data: bytes, indent: str = "    ") -> list[str]:
    rows = []
    for i in range(0, len(data), 16):
        rows.append(indent + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    return rows


def gen_tray() -> None:
    lines = [
        "// Tray icon bitmaps: the app icon with the status disc in the top-left corner (generated).",
        "// Source art: gui/res/tray/tray-<colour>-<size>.png.  Regenerate: python3 tools/gen_icon_headers.py",
        "#pragma once",
        "",
        "namespace hdmon::tray {",
        "",
        "inline constexpr int TRAY_SIZE_COUNT = %d;" % len(SIZES),
        "inline constexpr int TRAY_SIZES[TRAY_SIZE_COUNT] = {%s};" % ", ".join(map(str, SIZES)),
        "",
    ]
    for status, colour in STATUSES:
        for size in SIZES:
            img = Image.open(root / f"gui/res/tray/tray-{colour}-{size}.png").convert("RGBA")
            assert img.size == (size, size), (colour, size, img.size)
            lines.append(f"inline constexpr unsigned char TRAY_{status.upper()}_{size}[] = {{")
            lines += hex_rows(img.tobytes())
            lines.append("};")
            lines.append("")
    lines.append("// [status][size index], status order: OK, WARNING, CRITICAL, UNKNOWN.")
    lines.append("inline constexpr const unsigned char* TRAY_BITMAPS[4][TRAY_SIZE_COUNT] = {")
    for status, _ in STATUSES:
        lines.append("    {" + ", ".join(f"TRAY_{status.upper()}_{s}" for s in SIZES) + "},")
    lines += ["};", "", "}  // namespace hdmon::tray", ""]
    out = root / "src/tray_icons.h"
    out.write_text("\n".join(lines))
    print(f"wrote {out}")


def gen_app_png() -> None:
    ico = IcoImagePlugin.IcoImageFile(root / "gui/res/hdmon.ico")
    frame = ico.ico.getimage((48, 48)).convert("RGBA")
    buf = io.BytesIO()
    frame.save(buf, "PNG", optimize=True)
    data = buf.getvalue()
    lines = [
        "// 48x48 PNG of gui/res/hdmon.ico (generated; window icon on Linux/macOS).",
        "// Regenerate: python3 tools/gen_icon_headers.py",
        "#pragma once",
        "static const unsigned char APP_ICON_PNG[] = {",
    ]
    lines += hex_rows(data, "  ")
    lines += ["};", ""]
    out = root / "gui/app_icon_png.h"
    out.write_text("\n".join(lines))
    print(f"wrote {out} ({len(data)} bytes)")


gen_tray()
gen_app_png()
