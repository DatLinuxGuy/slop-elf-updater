#!/usr/bin/env python3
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
import urllib.parse
import urllib.request

BIN = sys.argv[1] if len(sys.argv) > 1 else "./slop-elf-updater-host"

def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]

def req(base, method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    headers = {"Content-Type": "application/json"} if data is not None else {}
    r = urllib.request.Request(base + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(r, timeout=60) as resp:
            raw = resp.read()
            return resp.status, raw
    except urllib.error.HTTPError as e:
        return e.code, e.read()

def main():
    tmp = tempfile.mkdtemp(prefix="ps5_updater_test_")
    data_dir = os.path.join(tmp, "data")
    payload_dir = os.path.join(tmp, "payloads")
    port = free_port()
    base = f"http://127.0.0.1:{port}"

    proc = subprocess.Popen(
        [BIN, "--port", str(port), "--data-dir", data_dir, "--payload-dir", payload_dir],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )

    try:
        # Wait for server to come up
        for _ in range(40):
            try:
                st, _ = req(base, "GET", "/api/status")
                if st == 200:
                    break
            except Exception:
                time.sleep(0.1)
        else:
            raise RuntimeError("Server did not start in time")

        # 1. GET /
        st, html = req(base, "GET", "/")
        assert st == 200 and b"Slop ELF Updater" in html, f"GET / failed: {st}"
        with open(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "web", "index.html"), "rb") as f:
            assert html == f.read(), "Served web UI differs from web/index.html"
        assert b" onclick=" not in html, "Unexpected inline onclick handler"
        print("[PASS] GET / serves embedded mobile web UI")

        # 2. GET /api/status
        st, raw = req(base, "GET", "/api/status")
        assert st == 200
        status = json.loads(raw)
        assert status["ok"] is True and status["port"] == port
        assert status["version"] == "1.1.0", f"Unexpected version: {status['version']}"
        print(f"[PASS] GET /api/status (ip={status['ip']}, port={status['port']})")

        # 3. Default preset repo FG NG
        st, raw = req(base, "GET", "/api/repos")
        assert st == 200
        repos = json.loads(raw)["repos"]
        assert any(r["full_name"].lower() == "swordpdf/ps5-fgng" for r in repos), f"Missing FG NG preset: {repos}"
        print("[PASS] Default FG NG preset (Swordpdf/ps5-fgng) pre-loaded")

        # 4. Invalid URL rejected
        st, raw = req(base, "GET", "/api/github/release?url=not-a-valid-url")
        assert st == 400
        print("[PASS] Invalid GitHub URL returns HTTP 400")

        # 5. Live fetch of Swordpdf/ps5-fgng (full URL + shorthand + .git)
        for u in [
            "https://github.com/Swordpdf/ps5-fgng",
            "Swordpdf/ps5-fgng",
            "https://github.com/Swordpdf/ps5-fgng.git",
        ]:
            st, raw = req(base, "GET", "/api/github/release?url=" + urllib.parse.quote(u))
            assert st == 200, f"Release fetch failed for {u}: {st} {raw}"
            rel = json.loads(raw)
            assert rel["ok"] is True
            assert rel["tag_name"], "Empty tag_name"
            assert len(rel["elves"]) >= 1, f"Expected .elf assets, got {rel}"
        print(f"[PASS] Live GitHub fetch for Swordpdf/ps5-fgng: tag={rel['tag_name']}, elves={[e['name'] for e in rel['elves']]}, fallback={rel['from_html_fallback']}")

        # 6. Live download of FG NG ELF + ELF magic verification + custom name + smart replace
        elf0 = rel["elves"][0]
        st, raw = req(base, "POST", "/api/install", {
            "repo": rel["full_name"],
            "asset_url": elf0["download_url"],
            "asset_name": elf0["name"],
            "target_name": "fg-old-version.elf",
            "tag": "v1.0.0",
            "replace_old": True,
            "save_repo": True,
        })
        assert st == 200, f"Install 1 failed: {st} {raw}"
        ins1 = json.loads(raw)
        p1 = os.path.join(payload_dir, "fg-old-version.elf")
        assert os.path.isfile(p1) and os.path.getsize(p1) == ins1["bytes"]
        with open(p1, "rb") as f:
            assert f.read(4) == b"\x7fELF"
        print(f"[PASS] Live download & ELF verification: fg-old-version.elf ({ins1['bytes']} bytes)")

        # 7. Update detection (installed v1.0.0 vs live v1.0.1)
        st, raw = req(base, "POST", "/api/check-updates", {"force": True})
        assert st == 200
        upd = json.loads(raw)
        assert upd["updates_available"] == 1, f"Expected 1 update available, got {upd}"
        print(f"[PASS] Update detection flagged newer release ({rel['tag_name']} > v1.0.0)")

        # 8. Smart replace: install actual filename with replace_old=True -> removes fg-old-version.elf
        st, raw = req(base, "POST", "/api/install", {
            "repo": rel["full_name"],
            "asset_url": elf0["download_url"],
            "asset_name": elf0["name"],
            "target_name": elf0["name"],
            "tag": rel["tag_name"],
            "replace_old": True,
            "save_repo": True,
        })
        assert st == 200, f"Install 2 failed: {st} {raw}"
        ins2 = json.loads(raw)
        assert ins2["removed_old"] == "fg-old-version.elf", f"Expected removed_old, got {ins2}"
        assert not os.path.exists(p1), "Old version file was not removed"
        p2 = os.path.join(payload_dir, elf0["name"])
        assert os.path.isfile(p2)
        # Verify no .tmp files left behind
        assert not any(fn.endswith(".tmp") for fn in os.listdir(payload_dir))
        print(f"[PASS] Smart overwrite replaced fg-old-version.elf -> {elf0['name']} cleanly")

        # 9. Reject non-ELF binary
        bad_port = free_port()
        class BadHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"THIS IS NOT AN ELF BINARY AT ALL " * 10)
            def log_message(self, *args): pass
        bad_srv = http.server.HTTPServer(("127.0.0.1", bad_port), BadHandler)
        threading.Thread(target=bad_srv.serve_forever, daemon=True).start()
        st, raw = req(base, "POST", "/api/install", {
            "repo": "test/bad",
            "asset_url": f"http://127.0.0.1:{bad_port}/fake.elf",
            "asset_name": "fake.elf",
            "target_name": "fake.elf",
            "tag": "v0.1",
        })
        bad_srv.shutdown()
        assert st == 502 and b"valid ELF" in raw, f"Expected bad ELF rejection, got {st} {raw}"
        assert not os.path.exists(os.path.join(payload_dir, "fake.elf"))
        print("[PASS] Non-ELF file rejected cleanly with no leftover files")

        # 10. Installed list
        st, raw = req(base, "GET", "/api/installed")
        assert st == 200
        files = json.loads(raw)["files"]
        assert len(files) == 1 and files[0]["name"] == elf0["name"] and files[0]["installed_tag"] == rel["tag_name"]
        print("[PASS] GET /api/installed lists payload with repo/tag metadata")

        # 11. Run Now (mock elfldr TCP receiver)
        elfldr_port = free_port()
        received = bytearray()
        def mock_elfldr():
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                s.bind(("127.0.0.1", elfldr_port))
                s.listen(1)
                conn, _ = s.accept()
                with conn:
                    while True:
                        chunk = conn.recv(65536)
                        if not chunk:
                            break
                        received.extend(chunk)
        t = threading.Thread(target=mock_elfldr, daemon=True)
        t.start()
        st, _ = req(base, "POST", "/api/settings", {"elfldr_port": elfldr_port})
        assert st == 200
        st, raw = req(base, "POST", "/api/run", {"name": elf0["name"]})
        assert st == 200, f"Run Now failed: {st} {raw}"
        t.join(timeout=5)
        assert len(received) == os.path.getsize(p2) and received[:4] == b"\x7fELF"
        print(f"[PASS] POST /api/run streamed exact ELF ({len(received)} bytes) to mock elfldr")

        # 12. Delete installed ELF
        st, _ = req(base, "DELETE", "/api/installed?name=" + urllib.parse.quote(elf0["name"]))
        assert st == 200 and not os.path.exists(p2)
        print("[PASS] DELETE /api/installed removed payload")

        # 13. Logs
        st, log_txt = req(base, "GET", "/api/logs")
        assert st == 200 and b"Slop ELF Updater" in log_txt
        print("[PASS] GET /api/logs returns activity log")

        # 14. Clean shutdown
        st, _ = req(base, "POST", "/api/shutdown")
        assert st == 200
        rc = proc.wait(timeout=5)
        assert rc == 0, f"Expected exit code 0, got {rc}"
        print("[PASS] POST /api/shutdown exited cleanly (code 0)")

        print("\nALL 14 TESTS PASSED!")
    finally:
        if proc.poll() is None:
            proc.terminate()
            try: proc.wait(timeout=3)
            except Exception: proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
