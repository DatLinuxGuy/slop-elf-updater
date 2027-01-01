#!/usr/bin/env python3
"""Embed community.json into src/community_json.h as the offline fallback list."""
import json
import sys

src, out = sys.argv[1], sys.argv[2]
data = open(src, "rb").read()
json.loads(data.decode("utf-8"))
lines = ["/* Generated from community.json by tools/gen_community.py. Do not edit. */",
         "#ifndef COMMUNITY_JSON_H", "#define COMMUNITY_JSON_H",
         "static const unsigned char EMBEDDED_COMMUNITY_JSON[] = {"]
for i in range(0, len(data), 16):
    lines.append("    " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
lines += ["    0x00", "};",
          "#define EMBEDDED_COMMUNITY_JSON_LEN %d" % len(data),
          "#endif", ""]
text = chr(10).join(lines) #
try:
    if open(out).read() == text:
        sys.exit(0)
except OSError:
    pass
open(out, "w").write(text)
