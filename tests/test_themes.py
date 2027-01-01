#!/usr/bin/env python3
"""Host tests for /api/themes, /api/themes/repo, /api/themes/active, and DELETE /api/themes/<id>."""
import http.server
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, "slop-elf-updater-host")
THEMES_JSON_PATH = os.path.join(ROOT, "themes.json")


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def req(base, method, path, body=None):
    data = json.dumps(body).encode("utf-8") if isinstance(body, (dict, list)) else (
        body.encode("utf-8") if isinstance(body, str) else body
    )
    headers = {"Content-Type": "application/json"} if data is not None else {}
    r = urllib.request.Request(base + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(r, timeout=10) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"raw": raw}


class RepoThemesHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        if self.path.startswith("/themes.json"):
            with open(THEMES_JSON_PATH, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        else:
            self.send_response(404)
            self.end_headers()


def main():
    assert os.path.isfile(THEMES_JSON_PATH), "Missing themes.json at repo root"
    with open(THEMES_JSON_PATH, "r", encoding="utf-8") as f:
        repo_doc = json.load(f)
    assert isinstance(repo_doc.get("themes"), list) and len(repo_doc["themes"]) >= 5

    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), RepoThemesHandler)
    mock_port = mock.server_address[1]
    threading.Thread(target=mock.serve_forever, daemon=True).start()

    tmp = tempfile.mkdtemp(prefix="ps5_themes_test_")
    data_dir = os.path.join(tmp, "data")
    payload_dir = os.path.join(tmp, "payloads")
    os.makedirs(data_dir, exist_ok=True)
    os.makedirs(payload_dir, exist_ok=True)
    port = free_port()
    base = f"http://127.0.0.1:{port}"

    env = os.environ.copy()
    env["PAYLOAD_UPDATER_THEMES_URL"] = f"http://127.0.0.1:{mock_port}/themes.json"

    proc = subprocess.Popen(
        [BIN, "--port", str(port), "--data-dir", data_dir, "--payload-dir", payload_dir],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        # Wait for server
        for _ in range(80):
            try:
                st, d = req(base, "GET", "/api/status")
                if st == 200 and d.get("ok"):
                    break
            except Exception:
                time.sleep(0.05)
        else:
            raise RuntimeError("Server did not start")

        # 1. Initial GET /api/themes
        st, d = req(base, "GET", "/api/themes")
        assert st == 200 and d["ok"] is True
        assert d["active_theme"] == "crimson"
        assert d["themes"] == []

        # 2. Fetch repo themes via GET /api/themes/repo
        st, d = req(base, "GET", "/api/themes/repo")
        assert st == 200 and d["ok"] is True
        ids = [t["id"] for t in d["themes"]]
        assert "tokyo-synth" in ids and "ps-heritage" in ids and len(ids) >= 5, ids
        print(f"[PASS] GET /api/themes/repo loaded {len(ids)} repo themes")

        # 3. Save a valid custom theme and activate it
        custom = {
            "theme": {
                "id": "neon-vapor",
                "name": "Neon Vapor",
                "author": "Tester",
                "description": "Custom synth test theme",
                "mode": "dark",
                "font": "mono",
                "vars": {
                    "--bg": "#0a0a14",
                    "--surface": "#151526",
                    "--border": "#30305a",
                    "--text": "#f0f4ff",
                    "--muted": "#9aa4c4",
                    "--accent": "#00e5ff",
                    "--accent-glow": "rgba(0, 229, 255, 0.25)",
                    "--radius": "8px",
                },
            },
            "activate": True,
        }
        st, d = req(base, "POST", "/api/themes", custom)
        assert st == 200 and d["ok"] is True and d["theme"]["id"] == "neon-vapor", (st, d)
        assert os.path.isfile(os.path.join(data_dir, "themes", "neon-vapor.json"))

        st, d = req(base, "GET", "/api/themes")
        assert st == 200 and d["active_theme"] == "neon-vapor"
        assert len(d["themes"]) == 1 and d["themes"][0]["name"] == "Neon Vapor"

        st, d = req(base, "GET", "/api/status")
        assert st == 200 and d["settings"]["active_theme"] == "neon-vapor"
        print("[PASS] POST /api/themes saves canonical JSON and persists active_theme")

        # 4. Reject invalid IDs, built-in overwrite, disallowed vars, CSS/XSS injection, oversize
        bad_cases = [
            ("path traversal ..", {"id": "../evil", "name": "Bad", "vars": {"--bg": "#000"}}),
            ("path slash", {"id": "a/b", "name": "Bad", "vars": {"--bg": "#000"}}),
            ("built-in overwrite", {"id": "crimson", "name": "Hijack", "vars": {"--bg": "#000"}}),
            ("disallowed var", {"id": "bad-var", "name": "Bad", "vars": {"--evil": "#000"}}),
            ("CSS injection ;", {"id": "bad-css", "name": "Bad", "vars": {"--bg": "#000; background:url(x)"}}),
            ("XSS tag", {"id": "bad-xss", "name": "Bad", "vars": {"--bg": "<script>alert(1)</script>"}}),
            ("expression()", {"id": "bad-expr", "name": "Bad", "vars": {"--bg": "expression(alert(1))"}}),
            ("bad radius", {"id": "bad-rad", "name": "Bad", "vars": {"--radius": "999px"}}),
            ("bad mode", {"id": "bad-mode", "name": "Bad", "mode": "neon", "vars": {"--bg": "#000"}}),
        ]
        for label, payload in bad_cases:
            st, d = req(base, "POST", "/api/themes", payload)
            assert st == 400 and d.get("ok") is False, f"{label}: expected 400, got {st} {d}"

        # Oversize (> 16 KB)
        big = '{"id":"too-big","name":"Big","description":"' + ("a" * 17000) + '","vars":{"--bg":"#000"}}'
        st, d = req(base, "POST", "/api/themes", big)
        assert st == 413, (st, d)
        print("[PASS] POST /api/themes strictly rejects traversal, built-in overwrite, CSS/XSS injection, and oversize")

        # 5. Switch active theme and reject unknown
        st, d = req(base, "POST", "/api/themes/active", {"id": "ceramic"})
        assert st == 200 and d["active_theme"] == "ceramic"
        st, d = req(base, "POST", "/api/themes/active", {"id": "does-not-exist"})
        assert st == 404
        st, d = req(base, "POST", "/api/themes/active", {"id": "neon-vapor"})
        assert st == 200 and d["active_theme"] == "neon-vapor"

        # 6. Delete custom theme (resets active_theme to crimson) & reject built-in/traversal delete
        st, d = req(base, "DELETE", "/api/themes/crimson")
        assert st == 400
        st, d = req(base, "DELETE", "/api/themes/..%2Fstate")
        assert st == 400
        st, d = req(base, "DELETE", "/api/themes/neon-vapor")
        assert st == 200 and d["deleted"] == "neon-vapor" and d["active_theme"] == "crimson"
        assert not os.path.exists(os.path.join(data_dir, "themes", "neon-vapor.json"))

        st, d = req(base, "GET", "/api/themes")
        assert st == 200 and d["themes"] == [] and d["active_theme"] == "crimson"
        print("[PASS] DELETE /api/themes/<id> deletes custom theme, resets active_theme, blocks built-in/traversal")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
