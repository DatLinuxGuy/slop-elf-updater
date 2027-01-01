#!/usr/bin/env python3
"""v2.0.0: cache-busting Community refresh, README endpoint, self-update, community list."""
import http.server
import json
import os
import shutil
import socket
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

ROOT = t.ROOT

class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        self.server.hits.append({
            "path": self.path,
            "cache": self.headers.get("Cache-Control"),
            "pragma": self.headers.get("Pragma"),
            "accept": self.headers.get("Accept"),
        })
        base = "http://127.0.0.1:%d" % self.server.server_port
        if path == "/community.json":
            data = json.dumps({"repos": [{"repo": "Swordpdf/ps5-fgng", "name": "FG NG"}]}).encode()
            ctype = "application/json"
        elif path == "/repos/DatLinuxGuy/slop-elf-updater/releases/latest":
            data = json.dumps({
                "tag_name": self.server.self_tag,
                "name": self.server.self_tag,
                "body": "Self update notes",
                "html_url": "https://github.com/DatLinuxGuy/slop-elf-updater/releases/tag/" + self.server.self_tag,
                "assets": [{
                    "name": "slop-elf-updater.elf",
                    "size": len(t.ELF),
                    "browser_download_url": base + "/download/slop-elf-updater.elf",
                }],
            }).encode()
            ctype = "application/json"
        elif path.startswith("/repos/") and path.endswith("/readme"):
            parts = path.split("/")
            repo = parts[3]
            if repo == "missing-readme":
                self.send_error(404)
                return
            if repo == "limited":
                self.send_response(403)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            accept = self.headers.get("Accept") or ""
            if "html" in accept:
                data = (b'<div align="center"><p align="center"><img src="docs/readme/banner.png" alt="banner"></p></div>'
                        b'<h1>Title</h1><p>Hello <strong>world</strong> <script>alert(1)</script>'
                        b'<img src=x onerror="window.__xss=2"></p><ul><li>one</li><li>two</li></ul>'
                        b'<p><a href="docs/REFERENCE.md">Reference</a></p>')
                ctype = "text/html"
            else:
                data = b"# Title\n\nHello **world** <script>alert(1)</script>\n\n- one\n- two\n"
                ctype = "text/plain"
        elif path.startswith("/raw/"):
            if "/limited/" in path and path.endswith("README.md"):
                data = b"# Fallback README\n"
                ctype = "text/plain"
            else:
                self.send_error(404)
                return
        elif path.startswith("/download/"):
            data = t.ELF
            ctype = "application/octet-stream"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

def start_elfldr():
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(2)
    received = []
    def run():
        srv.settimeout(8)
        while True:
            try:
                conn, _ = srv.accept()
            except Exception:
                return
            chunks = []
            conn.settimeout(3)
            try:
                while True:
                    b = conn.recv(65536)
                    if not b:
                        break
                    chunks.append(b)
            except Exception:
                pass
            if chunks:
                received.append(b"".join(chunks))
            conn.close()
    threading.Thread(target=run, daemon=True).start()
    return srv, received

def raw_get(base, path):
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(base + path, timeout=20) as r:
        return r.status, dict(r.headers), r.read()

def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])

    community = json.load(open(os.path.join(ROOT, "community.json")))
    names = [r["repo"] for r in community["repos"]]
    expected = {
        "Swordpdf/ps5-fgng", "MiladRTX/Breeze", "EchoStretch/kstuff-ng", "EchoStretch/kstuff",
        "Pharaoh2k/ps5debug-NG", "ps5-payload-dev/ftpsrv", "ps5-payload-dev/websrv",
        "ps5-payload-dev/elfldr", "ps5-payload-dev/klogsrv", "barisyild/airpsx",
        "ps5-payload-dev/shsrv", "ps5-payload-dev/gdbsrv", "SHARKSIT/RunGames-NG",
        "MasterShivnath007/ytps5-sponsorblock",
        "Pharaoh2k/kstuff-ng-p2k",
        "Epinorr/ps5-account-activator",
        "brunocdasilva79-dev/AnyPad-PS5",
        "eymenhuda/elnino-autoloader",
        "etaHEN/etaHEN",
        "X-F1REBALL-X/HearBridge-PS5",
        "re4re43/map",
        "knutwurst/ps5-patchdl",
        "newHeath/pbz-fg",
        "itsPLK/ps5-webkit-autoloader",
        "Clippy95/VI.QSSR",
        "princ3-ali/VI.QSSR",
        "KG-GK18/ViceL",
        "v0idwalker-ai855/v0idFPS",
        "itsRealZhi/ZhiThemes",
        "Dang3rZone/Haul",
        "lowbit/leonida-enhanced-edition",
        "EchoStretch/ps5-app-dumper",
        "zefie/ps5-app-dumper",
        "jpemendonca/PS5-Download-Manager",
        "juma-sayeh/PS5-Game-Compressor",
        "drakmor/ShadowMountPlus",
    }
    assert set(names) == expected and len(names) == len(expected), names
    display_names = [r["name"] for r in community["repos"]]
    assert display_names == sorted(display_names, key=lambda x: x.lower()), display_names
    embedded = open(os.path.join(ROOT, "src", "community_json.h")).read()
    raw = open(os.path.join(ROOT, "community.json"), "rb").read()
    # Regenerated header must contain every byte of community.json.
    import re
    nums = [int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", embedded)]
    assert bytes(nums).startswith(raw), "embedded community.json is stale"
    t.passed("community.json lists all 36 repositories and matches the embedded copy")

    tmp = tempfile.mkdtemp(prefix="ps5_v107_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock)
    mock.hits = []
    mock.self_tag = "v2.0.1"
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = t.Env(tmp, mock)
    original = t.subprocess.Popen
    def popen(args, env=None, **kw):
        env = dict(env or {})
        env["PAYLOAD_UPDATER_TEST_COMMUNITY"] = "http://127.0.0.1:%d/community.json" % mock.server_port
        return original(args, env=env, **kw)
    t.subprocess.Popen = popen
    try:
        env.start()
        st, headers, body = raw_get(env.base, "/api/community?refresh=1")
        assert st == 200
        assert "no-store" in headers.get("Cache-Control", ""), headers
        hits = [h for h in mock.hits if h["path"].startswith("/community.json")]
        assert hits, mock.hits
        assert "t=" in hits[-1]["path"], hits[-1]
        assert hits[-1]["cache"] == "no-cache" and hits[-1]["pragma"] == "no-cache", hits[-1]
        t.passed("Community refresh bypasses caches with a timestamp and no-cache headers, and the browser response is no-store")

        readme = env.call("GET", "/api/github/readme?url=owner/demo")
        assert readme["found"] and readme["format"] == "html" and '<p align="center">' in readme["html"], readme
        assert readme["base_raw_url"] == "https://raw.githubusercontent.com/owner/demo/HEAD/", readme
        assert readme["base_blob_url"] == "https://github.com/owner/demo/blob/HEAD/", readme
        api_hits = [h for h in mock.hits if h["path"].endswith("/readme")]
        assert api_hits and "html" in (api_hits[-1]["accept"] or ""), api_hits
        missing = env.call("GET", "/api/github/readme?url=owner/missing-readme")
        assert missing["ok"] and missing["found"] is False, missing
        fallback = env.call("GET", "/api/github/readme?url=owner/limited")
        assert fallback["found"] and fallback["format"] == "markdown" and "Fallback README" in fallback["markdown"], fallback
        bad = env.call("GET", "/api/github/readme?url=not-a-repo", expect=400)
        t.passed("README endpoint returns markdown, falls back when the API is limited, and rejects invalid repos")

        check = env.call("GET", "/api/self-update/check")
        assert check["current_version"] == "2.0.0", check
        assert check["latest_version"] == "v2.0.1" and check["update_available"] is True, check
        assert check["asset_name"] == "slop-elf-updater.elf", check
        assert check["notes"] == "Self update notes", check
        applied = env.call("POST", "/api/self-update/apply", {"restart": False})
        assert applied["ok"] and applied["file"].endswith("slop-elf-updater.elf"), applied
        saved = os.path.join(env.pm, applied["file"])
        assert open(saved, "rb").read().startswith(b"\x7fELF"), saved
        assert applied["file"] == "local/slop-elf-updater/slop-elf-updater.elf", applied
        meta = json.load(open(os.path.join(os.path.dirname(saved), "meta.json")))
        assert meta["filename"] == "slop-elf-updater.elf", meta
        t.passed("Self-update check reports a newer release and Download Only saves slop-elf-updater.elf with meta.json")

        mock.self_tag = "v2.0.0"
        check = env.call("GET", "/api/self-update/check")
        assert check["update_available"] is False, check
        env.call("POST", "/api/self-update/apply", {"restart": False}, expect=409)
        t.passed("Self-update does not offer or apply the current version")

        mock.self_tag = "v2.0.1"
        elfldr, received = start_elfldr()
        env.call("POST", "/api/settings", {"elfldr_port": elfldr.getsockname()[1]})
        applied = env.call("POST", "/api/self-update/apply", {"restart": True})
        assert applied["restart"] is True, applied
        deadline = time.time() + 8
        while time.time() < deadline and env.proc.poll() is None:
            time.sleep(0.1)
        assert env.proc.poll() == 0, "server did not exit after restart"
        assert received and received[0].startswith(b"\x7fELF"), received
        env.proc = None
        t.passed("Self-update restart sends the new ELF to elfldr and exits cleanly")
    finally:
        t.subprocess.Popen = original
        try:
            if env.proc:
                env.stop()
        except Exception:
            pass
        mock.shutdown()
        pass
    print("\nALL v2.0.0 TESTS PASSED")

if __name__ == "__main__":
    main()
