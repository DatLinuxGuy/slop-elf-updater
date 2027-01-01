#!/usr/bin/env python3
"""Check the web UI JavaScript with Node.js before building or running tests."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from html.parser import HTMLParser

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PATH = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "web", "index.html")


class InlineHandlers(HTMLParser):
    def __init__(self):
        super().__init__()
        self.handlers = []

    def handle_starttag(self, tag, attrs):
        for name, value in attrs:
            if name.startswith("on") and value is not None:
                self.handlers.append((self.getpos()[0], value))


def main():
    node = shutil.which("node")
    if not node:
        print("[FAIL] Node.js is required to check the web UI JavaScript. Install Node.js and rerun make test.", file=sys.stderr)
        return 1
    with open(PATH, "r", encoding="utf-8") as f:
        html = f.read()

    scripts = list(re.finditer(r"<script\b[^>]*>(.*?)</script\s*>", html, re.I | re.S))
    if not scripts:
        print(f"[FAIL] No <script> blocks found in {PATH}", file=sys.stderr)
        return 1

    blocks = []
    for i, m in enumerate(scripts, 1):
        line = html.count("\n", 0, m.start(1))
        # Preserve the line numbers of the original HTML file in Node.js errors.
        blocks.append((f"{PATH} script {i}", "\n" * line + m.group(1)))
    parser = InlineHandlers()
    parser.feed(html)
    for line, code in parser.handlers:
        blocks.append((f"{PATH}:{line} inline handler", code))

    with tempfile.TemporaryDirectory(prefix="ps5_updater_js_") as tmp:
        for i, (label, code) in enumerate(blocks):
            js_path = os.path.join(tmp, f"script-{i}.js")
            with open(js_path, "w", encoding="utf-8") as f:
                f.write(code)
            result = subprocess.run([node, "--check", js_path], capture_output=True, text=True)
            if result.returncode != 0:
                print(f"[FAIL] JavaScript syntax error in {label}", file=sys.stderr)
                print(result.stderr.replace(js_path, PATH), file=sys.stderr)
                return 1

    print(f"[PASS] node --check: {len(scripts)} script block(s) in {PATH}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
