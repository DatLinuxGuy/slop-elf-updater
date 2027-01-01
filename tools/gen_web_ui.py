#!/usr/bin/env python3
"""Embed web/index.html into src/web_ui.h as a byte array."""
import sys

IN_PATH = sys.argv[1] if len(sys.argv) > 1 else "web/index.html"
OUT_PATH = sys.argv[2] if len(sys.argv) > 2 else "src/web_ui.h"

with open(IN_PATH, "rb") as f:
    data = f.read()

with open(OUT_PATH, "w", encoding="utf-8") as out:
    out.write("/* Auto-generated from web/index.html */\n")
    out.write("#ifndef WEB_UI_H\n#define WEB_UI_H\n\n")
    out.write("#include <stddef.h>\n\n")
    out.write("static const unsigned char WEB_UI_HTML[] = {\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        out.write("  " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
    out.write("  0x00\n};\n")
    out.write(f"static const size_t WEB_UI_HTML_LEN = {len(data)};\n\n")
    out.write("#endif /* WEB_UI_H */\n")

print(f"Generated {OUT_PATH}: {len(data)} bytes")
